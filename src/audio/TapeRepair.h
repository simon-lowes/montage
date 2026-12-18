// Montage — tape and archive sound repair, on a clip's whole source audio (as audio/AudioRepair.h).
//
// Wow and flutter: the speed the tape passed the head at is read from the steady partials in the sound (a pilot or
// hum tone, sustained notes): each one's frequency followed hop by hop from the phase of its own DFT, against its usual
// frequency (the DFTs of every partial made together from blocks of samples the overlapping hops share, across the
// cores). The speed's slow drift (wow, under 4 Hz) and fast wobble (flutter, above) each take their own amount, and
// the sound is resampled along the inverse of that time map with a windowed sinc, so pitch and timing come back
// together (unlike a time stretch).
//
// Wow in speech (no steady partials): the periodic part of the voice's pitch (measureSpeechWow).
//
// Azimuth: a tape head out of square delays one channel against the other by a fraction of a sample to a few
// samples (and on a tape of more tracks, any one against the rest). The delay is found from the cross-spectrum
// (GCC-PHAT for the whole samples, then the slope of its phase for the fraction), for the clip or adaptively over
// time, and the right channel is read that much earlier with a fractional-delay filter; a channel wired the wrong way
// round is turned back over.
//
// Strip Silence: the stretches of a clip quieter than a threshold for long enough are found, padded before and after,
// so the clip can be cut to its sound (core/EditOps.h edit::stripSilence).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "core/Model.h"
#include "media/Decoder.h"

namespace montage {

// The transfer's speed over time: speed[i] at start + i * hop seconds (1 = as recorded; the mean is 1).
struct TransferSpeed {
    double start = 0, hop = 0;
    std::vector<double> speed;
    double at(double seconds) const;
};
// `pilotHz` names a tone the tape carries (within 3 %); 0 finds the steady partials. Empty when none is found.
// `progress` (0 to 1, only rising) may be called from any thread.
TransferSpeed measureTransferSpeed(const AudioBuffer& in, double pilotHz = 0, const std::atomic<bool>* cancel = nullptr,
                                   const std::function<void(double)>& progress = {});

// Wow and flutter taken out by `wow` and `flutter` (0..1 each). `deviation`, if given, is set to the largest speed
// error found (a fraction: 0.003 is 0.3 %). With nothing to correct (no steady partials, or nine readings in ten within
// 0.003 %), `out` is `in` exactly, or, with `corrected` given, left as it was and `corrected` false (no copy of a long
// sound). False when cancelled (checked every few milliseconds of work). `progress` as measureTransferSpeed's.
bool removeWowFlutter(const AudioBuffer& in, AudioBuffer& out, double wow, double flutter, double pilotHz = 0,
                      const std::atomic<bool>* cancel = nullptr, double* deviation = nullptr, bool* corrected = nullptr,
                      const std::function<void(double)>& progress = {});
// Wow in speech, which has no steady partials to follow: the voice's pitch is followed hop by hop through its voiced
// stretches (each stretch's own level taken out, as intonation moves it far more than wow does), and the speed's
// periodic part is found as the sine that stands out of it: the rotation of an off-centre disc, a capstan or a reel
// comes round at a steady rate, while intonation does not. `rateHz` 0 looks for the rate between 0.3 and 4 Hz; a rate
// given (a disc's turns a second, say 0.5556 for 33⅓ rpm) is looked for within 3 % of it, which tells it apart from
// the speech's own rhythm far more surely. Empty when no rate stands out well enough (`found`, if given, says what was
// seen). Intonation's own movement at the wow's rate is what limits it, however long the speech: on four minutes of
// calm read speech a 2 % wow at 0.5 Hz is found (at its rate given, surely; looked for anywhere, mostly) and its depth
// read to about a third, so correcting it leaves a quarter to a third of it; a wow under about 1 % is not found. Up to
// ten minutes of voice every rate is fitted over the whole sound; longer, the rate is found in two-minute parts first,
// so the time it takes grows as the length (an hour's interview takes seconds, not many minutes).
struct SpeechWow {
    double rate = 0;          // Hz
    double depth = 0;         // the speed's peak deviation, a fraction (0.01 is 1 %)
    double phase = 0;         // radians: the speed is 1 + depth sin(2 pi rate t + phase), t in seconds from the start
    double significance = 0;  // how far it stands out of the pitch's other slow movements (a ratio)
    double voiced = 0;        // seconds of voiced speech followed
    double scanned = 0;       // the work of finding it: sine fits made, one for each reading fitted at each rate tried
};
TransferSpeed measureSpeechWow(const AudioBuffer& in, double rateHz = 0, const std::atomic<bool>* cancel = nullptr, SpeechWow* found = nullptr,
                               const std::function<void(double)>& progress = {});

// What removeWowFlutter takes out: the wow and flutter amounts (0..1), a pilot tone (0: the steady partials found), and
// whether sound with no steady partials is looked at as speech (measureSpeechWow, at `speechRateHz`, 0 to find it).
struct WowFlutterSettings {
    double wow = 1, flutter = 1, pilotHz = 0;
    bool speech = false;
    double speechRateHz = 0;
};
bool removeWowFlutter(const AudioBuffer& in, AudioBuffer& out, const WowFlutterSettings& settings, const std::atomic<bool>* cancel = nullptr,
                      double* deviation = nullptr, bool* corrected = nullptr, const std::function<void(double)>& progress = {});

// For tests: wow and flutter taken out as Montage first did (each partial's DFT summed directly hop by hop, the sound
// resampled on one thread), and the azimuth measured and put right so (an FFT for each channel, on one thread), to
// check and time the quicker way against.
void tapeRepairAsBefore(bool before);

// How far the right channel (the second) lags the left, in samples (negative: it leads), over [from, to) (to < 0:
// the end), and whether it is inverted. `coherence` 0..1: how much of the two channels is the same sound.
struct Azimuth {
    double delay = 0;
    bool inverted = false;
    double coherence = 0;
};
Azimuth measureAzimuth(const AudioBuffer& in, int64_t from = 0, int64_t to = -1);
// The same for channel `b` against channel `a` (measureAzimuth is channels 1 against 0).
Azimuth measureAzimuthBetween(const AudioBuffer& in, int a, int b, int64_t from = 0, int64_t to = -1);

// The right channel brought into line with the left: by one delay for the clip, or (`adaptive`) one followed over time;
// turned over too when inverted and `polarity`. `delay`, if given, is set to the clip's delay. Two channels with little
// in common (coherence under 0.3) are left as they are.
//
// More than two channels (a four- or eight-track tape, a multitrack transfer), with `allChannels`: each is measured
// against the first, those sharing enough of its sound (coherence 0.3 or more) are brought to the delay most of them
// have (the median), so one track out of line is moved and the rest stay where they are, and a track inverted against
// most of the others is turned over (with `polarity`). Channels with little in common with the first are left as they
// are. `delay` is then the largest move made. Without `allChannels` (effects saved before it was offered), anything
// but two channels is left as it is, as before.
bool correctAzimuth(const AudioBuffer& in, AudioBuffer& out, bool adaptive, bool polarity, const std::atomic<bool>* cancel = nullptr,
                    double* delay = nullptr, bool allChannels = false);

// The stretches with sound, in samples [from, to): where any channel passes `thresholdDb` (dBFS), joined across
// quieter gaps shorter than `minSilence` seconds, then `padBefore` and `padAfter` seconds wider (joined where they meet).
std::vector<std::pair<int64_t, int64_t>> soundRegions(const AudioBuffer& in, double thresholdDb, double minSilence, double padBefore,
                                                      double padAfter);
// Those regions (of the clip's source sound at `rate`, sample 0 at media time 0) as the sequence frames of clip `c` they
// play at: in-points rounded down and out-points up, within the clip. Empty for a clip at another speed than 1.
std::vector<std::pair<FrameTime, FrameTime>> clipSoundFrames(const Sequence& s, const Clip& c, const std::vector<std::pair<int64_t, int64_t>>& regions,
                                                             int rate);

}  // namespace montage
