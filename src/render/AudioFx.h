// Montage — built-in audio effects past EQ3, compressor, limiter and delay:
// a parametric EQ of up to sixteen bands, a de-esser, a noise gate, a reverb (Freeverb's
// design), channel tools (fill left or right, mono, swap, polarity), a
// de-hummer, chorus and flanger, a phaser, tremolo and auto-pan, saturation
// and stereo width. All work in place on interleaved stereo and keep their
// state between blocks.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace montage {
struct Effect;
}

namespace montage::fx {

// While one lives, this thread's arithmetic takes subnormal numbers as zero (flush to zero and denormals are zero),
// where the processor has the switch (x86 with SSE, ARM with a floating-point unit): what audio wants, since a filter ringing down after a
// sound otherwise works on them for minutes, many times slower. What was set before is put back when it goes. (Each
// filter here also zeroes its own tiny state, for the processors without the switch: Biquad::flushTiny.)
class DenormalsOff {
public:
    DenormalsOff();
    ~DenormalsOff();
    DenormalsOff(const DenormalsOff&) = delete;
    DenormalsOff& operator=(const DenormalsOff&) = delete;

private:
    uint64_t was_ = 0;
};

struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    bool unity = true;  // (b0 1, b1 a1, b2 a2: passes the sound unchanged)
    double z1[2] = {0, 0}, z2[2] = {0, 0};
    void peaking(double fs, double f0, double q, double db);
    // Shelves: Q 0.707 rises without overshoot (the cookbook's slope S = 1); more makes a bump either side.
    void lowShelf(double fs, double f0, double db, double q = 0.70710678118654752);
    void highShelf(double fs, double f0, double db, double q = 0.70710678118654752);
    void highPass(double fs, double f0, double q = 0.70710678);
    void lowPass(double fs, double f0, double q = 0.70710678);
    void notch(double fs, double f0, double q);
    void bandPass(double fs, double f0, double q);  // 0 dB at f0
    // The filter's gain at `hz`, in dB.
    double responseDb(double fs, double hz) const;
    float process(int ch, float x) {
        if (unity) {
            // Numerator and denominator the same (a bell or shelf at 0 dB): the input as it is, and what is left of
            // the state of an earlier setting dies away by the poles alone. Worked out in full, b1 * x - a1 * y leaves
            // the rounding of b1 * x wherever a compiler fuses it into one multiply-add (Apple's arm64 does), so a band
            // at rest would not hand the sound back sample for sample.
            const double was = z1[ch];
            const double y = double(x) + was;
            z1[ch] = z2[ch] - a1 * was;
            z2[ch] = -a2 * was;
            return float(y);
        }
        const double y = b0 * x + z1[ch];
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return float(y);
    }
    void clear() { z1[0] = z1[1] = z2[0] = z2[1] = 0; }
    // Zeroes state below -400 dB. After a sound, a filter's state only tends towards zero, through subnormal numbers
    // that most processors work on many times slower; called after each block, silence leaves it at zero instead.
    void flushTiny() {
        for (double* z : {z1, z1 + 1, z2, z2 + 1})
            if (!(std::fabs(*z) >= 1e-20) || std::isinf(*z)) *z = 0;  // (tiny, or not a number: the filter starts afresh)
    }

private:
    void set(double nb0, double nb1, double nb2, double a0, double na1, double na2);
};

// A parametric EQ: up to sixteen bands in turn, then an output gain. Each band is one of the RBJ Audio EQ Cookbook's
// biquads (bell, shelves, notch, band-pass), a Butterworth high- or low-pass of 12 to 48 dB an octave (a cut), or a
// tilt: a low shelf and a high shelf about the same frequency, cutting one side by half the gain and lifting the other
// by half, so it is flat at the frequency. Frequency, gain and Q are independent: Q never follows the gain.
enum class EqShape { Bell, LowShelf, HighShelf, LowCut, HighCut, Notch, BandPass, Tilt };  // as core/Effects.h EqBandType
// A band whose gain moves with its level (a dynamic band: a bell, a shelf or a tilt): it listens to its own part of the
// sound (as Solo hears it: a band-pass at a bell's frequency and Q, below a low shelf's frequency, above a high
// shelf's; a tilt to the whole sound), or to the same part of a sidechain, as a sine's peak level. While that level is
// over the threshold (`dyn` 1) or under it (2), the band's gain goes from its own `db` towards `db` + `rangeDb` (a
// cut or a boost), by (1 - 1/ratio) dB for each dB past the threshold, up to the range; it moves by the whole range in
// `attackMs` and back in `releaseMs`. Not past the threshold, the band is as it would be without dynamics, sample for
// sample.
enum class EqDynamics { Off, Above, Below };
struct EqBand {
    double hz = 1000, db = 0, q = 1;
    EqShape shape = EqShape::Bell;
    int slope = 24;  // a cut's, dB an octave: 12, 24, 36 or 48
    bool on = true;
    int slot = -1;   // which band it is (core/Effects.h eqBandSlot), whatever others come and go; -1: known by its place
    EqDynamics dynamics = EqDynamics::Off;
    double thresholdDb = -24, rangeDb = -6, ratio = 4, attackMs = 10, releaseMs = 150;
    // Whether its gain moves (a type with gain, set to move by something).
    bool dynamic() const {
        return dynamics != EqDynamics::Off && rangeDb != 0 &&
               (shape == EqShape::Bell || shape == EqShape::LowShelf || shape == EqShape::HighShelf || shape == EqShape::Tilt);
    }
};
class ParametricEq {
public:
    static constexpr int kMaxBands = 16;
    // The five bands an EQ had before bands could be added: a low shelf, three bells and a high shelf (the shelves'
    // Q is the cookbook's 0.707 whatever they are given).
    void set(double sr, const EqBand& low, const EqBand& b1, const EqBand& b2, const EqBand& b3, const EqBand& high, double outputDb);
    // Up to kMaxBands bands (more are left out). `solo`, a band's index: only the part of the sound that band works on
    // is heard (soloFilter), the other bands and the output gain left out; -1 none.
    // As it plays, each band keeps its own filter's state (by its slot), so moving a band does not click, nor does
    // adding or removing another. A band switched on (or added) starts from rest and fades in over kFadeSeconds, one
    // switched off (or removed) fades out, and Solo pressed, let go or moved to another band crosses over as quickly:
    // the bands keep running while it is held, so none comes back on a state from before, and a filter section a band
    // stops using (a shallower cut, a tilt made a bell) is cleared, so none comes back on one either. Set before
    // anything is heard, it is all there at once. Nothing is allocated once it has been set (it may be every block).
    void set(double sr, const std::vector<EqBand>& bands, double outputDb, int solo = -1);
    static constexpr double kFadeSeconds = 0.01;
    static constexpr int kMaxStages = 2 * kMaxBands;  // (the bands, and as many removed still fading out)
    // Dynamic bands' gains are worked out every kDynamicStep samples (from the first of a block on).
    static constexpr int kDynamicStep = 16;
    // `key` (interleaved stereo, `frames` long): what the dynamic bands listen to in place of the EQ's own input (a
    // sidechain). `gains`: where to note the dynamic bands' gains, dynamicGainCount(frames) of them, or with `replay`
    // the gains to use instead of listening (so a part of a mix run alone is turned as it was in the whole).
    void process(float* buf, int frames, const float* key = nullptr, float* gains = nullptr, bool replay = false);
    int dynamicGainCount(int frames) const;
    // A dynamic band's gain change now, in dB (0 when it is not dynamic or not acting).
    double dynamicDb(int band) const;
    // The whole EQ's gain at `hz`, in dB, as it is heard (output gain included; the solo filter while soloing).
    double responseDb(double hz) const;
    // One band's own gain at `hz`, in dB (on or off).
    double bandResponseDb(int band, double hz) const;
    int bandCount() const;
    // Whether every filter is at rest (its state zero): where silence brings them, as process zeroes state too small to
    // hear rather than leave it ringing down through subnormal numbers.
    bool atRest() const;

private:
    struct Stage {
        std::array<Biquad, 4> sections;
        int count = 0;
        bool on = true;
        int id = -1;     // its band's slot (or place)
        float mix = 0;   // how much of it is heard, as it fades in (to 1) or out (to 0)
        bool gone = false;  // its band removed: fading out where it was, then dropped
        // A dynamic band: its settings (the gain as set), what it listens through, how loud that is (a mean square, a
        // sine's half peak squared) and how far its gain has moved (dB).
        EqBand band;
        bool dynamic = false;
        Biquad detector;
        bool detectorAll = false;  // (a tilt listens to the whole sound)
        double power = 0, dynDb = 0, designedDb = 0, detectorK = 0;
        void clear() {
            for (Biquad& b : sections) b.clear();
        }
        // The sections past `count` at rest, for when they are next used.
        void clearSpare() {
            for (size_t k = size_t(count); k < sections.size(); ++k) sections[k].clear();
        }
        // Runs the sections on one frame (both channels).
        void run(float v[2]) {
            for (int ch = 0; ch < 2; ++ch)
                for (int k = 0; k < count; ++k) v[ch] = sections[size_t(k)].process(ch, v[ch]);
        }
    };
    static void design(Stage& st, double sr, const EqBand& b);
    // A dynamic band's sections made again at its gain moved by `dynDb`, and its detector made.
    static void designDynamic(Stage& st, double sr);
    // A dynamic band's gain change for the level it hears (a mean square), before attack and release.
    static double dynamicTarget(const EqBand& b, double power);
    // The part of the sound a band works on: a band-pass at a bell's, notch's or band-pass's frequency and Q; below a
    // low shelf's or a low cut's frequency (low-pass), above a high shelf's or a high cut's (high-pass): for a cut, what
    // it takes away; a tilt as it is.
    static void soloFilter(Stage& st, double sr, const EqBand& b);
    static double stageDb(const Stage& st, double sr, double hz);
    std::vector<Stage> stages_, scratch_;  // (scratch_: where set makes the next stages_, kept for its room)
    // The solo filter, and those Solo was on before it moved to another band, fading out (each its `mix`): a few, so a
    // move made before the last one's fade is done lets none go at once.
    Stage solo_;
    std::array<Stage, 3> soloOut_;
    bool soloing_ = false;
    float soloMix_ = 0;  // how much of the solo filter is heard, as it fades in or out
    bool primed_ = false; // something has been heard since the rate was set
    double sr_ = 48000;
    float output_ = 1;
};

// The Parametric EQ effect's bands at frame `t` (core/Effects.h eqBands), and which is soloed: its "audition" string
// names the band only on the copy of the project playback hears while Solo is held (-1 when none).
std::vector<EqBand> eqBandsOf(const Effect& e, int64_t t, int* solo = nullptr);
// The same into `out`, which keeps its room: nothing is allocated once it has held as many (playback sets it each
// block a setting changes).
void eqBandsOf(const Effect& e, int64_t t, std::vector<EqBand>& out, int* solo = nullptr);

// Turns down the sibilant band (above `hz`) when it is louder than the
// threshold. The band is split off with a Linkwitz-Riley crossover, whose two
// halves add back up flat, so nothing changes until it acts.
class DeEsser {
public:
    // `gains` (a sample each): where to note the band's gain, or with `replay` the gains to use instead of listening.
    void process(float* buf, int frames, double sr, double hz, double thresholdDb, double maxReductionDb, float* gains = nullptr,
                 bool replay = false);

private:
    Biquad low_[2], high_[2];  // LR4: two Butterworth sections each
    double hz_ = -1, sr_ = 0;
    double env_ = 0;
};

// Opens above the threshold; closed, it turns the sound down by `rangeDb`.
class NoiseGate {
public:
    // `key` (interleaved stereo, `frames` long) opens and closes it in place of the signal itself (a sidechain).
    // `gains` (a sample each): where to note its gain, or with `replay` the gains to use instead of listening.
    void process(float* buf, int frames, double sr, double thresholdDb, double rangeDb, double attackMs, double holdMs,
                 double releaseMs, const float* key = nullptr, float* gains = nullptr, bool replay = false);

private:
    double env_ = 0, gain_ = 0;
    int hold_ = 0;
};

// Freeverb: eight damped combs and four all-passes per channel.
class Reverb {
public:
    void process(float* buf, int frames, double sr, double size, double damping, double width, double mix);

private:
    struct Comb {
        std::vector<float> buf;
        size_t pos = 0;
        float store = 0;
    };
    struct AllPass {
        std::vector<float> buf;
        size_t pos = 0;
    };
    void prepare(double sr);
    double sr_ = 0;
    std::array<std::array<Comb, 8>, 2> combs_;
    std::array<std::array<AllPass, 4>, 2> allpasses_;
};

// Takes out mains hum: a narrow notch at the mains frequency and at each of
// its first `harmonics` multiples, `widthHz` wide, `reductionDb` deep.
class DeHum {
public:
    void process(float* buf, int frames, double sr, double mainsHz, int harmonics, double reductionDb, double widthHz);

private:
    std::array<Biquad, 16> notches_;
    int count_ = 0;
    double sr_ = 0, hz_ = 0, db_ = 0, width_ = 0;
};

// Chorus and flanger: the sound mixed with a copy delayed by `delayMs`, the
// delay swept `depthMs` either way by a sine at `rateHz`. `feedback` (-0.95..0.95)
// feeds the delayed copy back in (a flanger's resonance); `spread` (0..1) puts
// the right channel's sweep up to a quarter turn after the left's.
class ModDelay {
public:
    void process(float* buf, int frames, double sr, double delayMs, double depthMs, double rateHz, double feedback, double spread,
                 double mix);

private:
    std::vector<float> line_;  // interleaved stereo
    size_t pos_ = 0;
    double phase_ = 0, sr_ = 0;
};

// Phaser: `stages` first-order all-passes whose corner sweeps from `lowHz` to
// `highHz` and back at `rateHz`, mixed with the dry sound so the notches move.
class Phaser {
public:
    void process(float* buf, int frames, double sr, int stages, double lowHz, double highHz, double rateHz, double feedback,
                 double spread, double mix);

private:
    float state_[2][12] = {};
    float last_[2] = {0, 0};
    double phase_ = 0;
};

// Tremolo (level) or auto-pan (position) moved by an LFO: shape 0 sine,
// 1 triangle, 2 square (with soft edges, so it does not click).
class Tremolo {
public:
    void process(float* buf, int frames, double sr, double rateHz, double depth, int shape, bool pan);

private:
    double phase_ = 0;
};

// Saturation: type 0 tape (tanh), 1 tube (asymmetric, so even harmonics too),
// 2 hard clip. Antiderivative anti-aliasing keeps the harmonics a waveshaper
// makes above Nyquist from folding back down. The level of a -12 dBFS sound is
// kept as the drive goes up; `tone` (-1..1) darkens or brightens what comes out.
class Saturator {
public:
    void process(float* buf, int frames, double sr, int type, double driveDb, double tone, double mix, double outputDb);

private:
    double prev_[2] = {0, 0}, prevDry_[2] = {0, 0};
    Biquad dc_, tone_;
    double sr_ = 0, toneSet_ = -9;
};

// Stereo width (mid/side): 0 mono, 1 as recorded, 2 twice as wide. With
// `bassMonoHz` > 0 the sides below it are taken out, as for vinyl or clubs.
class StereoWidth {
public:
    void process(float* buf, int frames, double sr, double width, double bassMonoHz);

private:
    Biquad low_[2], high_[2];  // LR4 crossover: mid on channel 0, side on 1
    double hz_ = -1, sr_ = 0;
};

// Three-band compressor: split at `lowHz` and `highHz` by Linkwitz-Riley
// crossovers (the low band also goes through the upper crossover's all-pass,
// so the bands add back up flat), each band compressed on its own with a soft
// knee, then given its own gain.
struct BandSettings {
    double thresholdDb = 0, ratio = 1, gainDb = 0;
};
class MultibandCompressor {
public:
    // `gains` (three a sample, the bands'): where to note them, or with `replay` the gains to use instead of listening.
    void process(float* buf, int frames, double sr, double lowHz, double highHz, const BandSettings bands[3], double attackMs,
                 double releaseMs, double outputDb, float* gains = nullptr, bool replay = false);

private:
    Biquad lo1_[2], hi1_[2], lo2_[2], hi2_[2], apLo_[2], apHi_[2];
    double sr_ = 0, lowHz_ = -1, highHz_ = -1;
    double env_[3] = {0, 0, 0};
};

// mode: 0 stereo, 1 mono (the average), 2 left to both, 3 right to both, 4 swap.
void channelTools(float* buf, int frames, int mode, bool invertLeft, bool invertRight);

}  // namespace montage::fx
