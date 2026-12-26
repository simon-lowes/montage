#include "SpeechCleanup.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdio>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <numeric>
#include <thread>

extern "C" {
#include <libavutil/mem.h>
#include <libavutil/tx.h>
}

#ifdef MONTAGE_WITH_RNNOISE
#include <rnnoise.h>
#endif

#include "AraHost.h"
#include "AudioRepair.h"
#include "DialogueAlign.h"
#include "ElasticAudio.h"
#include "SpectralRepair.h"
#include "TapeRepair.h"
#include "media/MediaPool.h"
#include "media/SpeechEnhance.h"

namespace montage {

bool isSourceAudioEffect(const std::string& type) {
    return type == "denoise" || type == "voice_isolate" || type == "enhance_speech" || type == "bandwidth_extension" || type == "declick" || type == "pitch_shift" ||
           type == "dereverb" || type == "spectral_repair" || type == "dialogue_align" || type == "declip" || type == "deplosive" ||
           type == "wow_flutter" || type == "azimuth" ||
           type == "dewind" || type == "ara" || type == "elastic_audio" || type == "pitch_contour";
}


bool hasVoiceIsolation() {
#ifdef MONTAGE_WITH_RNNOISE
    return true;
#else
    return false;
#endif
}

// ---- Spectral noise reduction -------------------------------------------------

namespace {

// av_tx needs SIMD-aligned buffers.
template <typename T>
struct AlignedBuf {
    T* p;
    explicit AlignedBuf(size_t n) : p(static_cast<T*>(av_calloc(n, sizeof(T)))) {}
    ~AlignedBuf() { av_free(p); }
    AlignedBuf(const AlignedBuf&) = delete;
    AlignedBuf& operator=(const AlignedBuf&) = delete;
    T& operator[](size_t i) { return p[i]; }
    T* data() { return p; }
};

struct Tx {
    AVTXContext* ctx = nullptr;
    av_tx_fn fn = nullptr;
    Tx(int n, bool inverse) {
        const float scale = inverse ? 1.0f / float(n) : 1.0f;
        av_tx_init(&ctx, &fn, AV_TX_FLOAT_RDFT, inverse ? 1 : 0, n, &scale, 0);
    }
    ~Tx() { av_tx_uninit(&ctx); }
    Tx(const Tx&) = delete;
    Tx& operator=(const Tx&) = delete;
};

}  // namespace

void reduceNoise(const AudioBuffer& in, AudioBuffer& out, double reductionDb, double sensitivity,
                 const std::atomic<bool>* cancel) {
    out.sampleRate = in.sampleRate;
    out.samples.assign(in.samples.size(), 0.0f);
    const int64_t frames = in.frames();
    // About 43 ms windows, 75 % overlap.
    int N = 2048;
    while (N > 256 && double(N) / std::max(8000, in.sampleRate) > 0.06) N /= 2;
    while (double(N) / std::max(8000, in.sampleRate) < 0.03) N *= 2;
    const int hop = N / 4, bins = N / 2 + 1;
    if (frames < N) {
        out.samples = in.samples;
        return;
    }
    Tx fwd(N, false), inv(N, true);
    if (!fwd.ctx || !inv.ctx) {
        out.samples = in.samples;
        return;
    }
    std::vector<float> window(static_cast<size_t>(N));
    for (int i = 0; i < N; ++i) window[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * M_PI * (i + 0.5) / N));
    const int64_t nFrames = (frames + N) / hop + 1;
    const float floorGain = float(std::pow(10.0, -std::clamp(reductionDb, 0.0, 80.0) / 20.0));
    const double beta = 1.0 + 3.0 * std::clamp(sensitivity, 0.0, 100.0) / 100.0;  // over-subtraction
    AlignedBuf<float> frame(static_cast<size_t>(N)), timeOut(static_cast<size_t>(N));
    AlignedBuf<AVComplexFloat> spec(static_cast<size_t>(bins) + 1);
    std::vector<float> norm(size_t(frames) + size_t(N), 0.0f);
    for (int64_t f = 0; f < nFrames; ++f)
        for (int i = 0; i < N; ++i) {
            const int64_t s = f * hop - N + i;  // frames start before 0 so the edges are covered
            if (s >= 0 && s < frames) norm[size_t(s)] += window[size_t(i)] * window[size_t(i)];
        }

    for (int ch = 0; ch < 2; ++ch) {
        auto sampleAt = [&](int64_t s) { return s >= 0 && s < frames ? in.samples[size_t(s) * 2 + size_t(ch)] : 0.0f; };
        // Pass 1: the power spectrum of every frame.
        std::vector<float> power(size_t(nFrames) * size_t(bins));
        std::vector<double> energy(static_cast<size_t>(nFrames));
        for (int64_t f = 0; f < nFrames; ++f) {
            if (cancel && cancel->load()) return;
            for (int i = 0; i < N; ++i) frame[size_t(i)] = sampleAt(f * hop - N + i) * window[size_t(i)];
            fwd.fn(fwd.ctx, spec.data(), frame.data(), sizeof(float));
            double e = 0;
            for (int k = 0; k < bins; ++k) {
                const float p = spec[size_t(k)].re * spec[size_t(k)].re + spec[size_t(k)].im * spec[size_t(k)].im;
                power[size_t(f) * size_t(bins) + size_t(k)] = p;
                e += p;
            }
            energy[size_t(f)] = e;
        }
        // The noise print: the mean spectrum of the quietest 10 % of frames
        // that are not digital silence.
        std::vector<int64_t> order;
        for (int64_t f = 0; f < nFrames; ++f)
            if (energy[size_t(f)] > 1e-12) order.push_back(f);
        if (order.empty()) {
            for (int64_t s = 0; s < frames; ++s) out.samples[size_t(s) * 2 + size_t(ch)] = in.samples[size_t(s) * 2 + size_t(ch)];
            continue;
        }
        const size_t quiet = std::max<size_t>(std::min<size_t>(5, order.size()), order.size() / 10);
        std::nth_element(order.begin(), order.begin() + long(quiet) - 1, order.end(),
                         [&](int64_t a, int64_t b) { return energy[size_t(a)] < energy[size_t(b)]; });
        std::vector<double> noise(static_cast<size_t>(bins), 0.0);
        for (size_t q = 0; q < quiet; ++q)
            for (int k = 0; k < bins; ++k) noise[size_t(k)] += power[size_t(order[q]) * size_t(bins) + size_t(k)];
        for (auto& v : noise) v /= double(quiet);

        // Pass 2: gains (smoothed across frequency and, falling, across time), resynthesis.
        std::vector<float> gain(static_cast<size_t>(bins), 1.0f), prev(static_cast<size_t>(bins), 1.0f), smooth(static_cast<size_t>(bins));
        std::vector<float> acc(size_t(frames) + size_t(N), 0.0f);
        for (int64_t f = 0; f < nFrames; ++f) {
            if (cancel && cancel->load()) return;
            const float* p = &power[size_t(f) * size_t(bins)];
            for (int k = 0; k < bins; ++k) {
                const double sub = 1.0 - beta * noise[size_t(k)] / std::max(1e-20, double(p[k]));
                gain[size_t(k)] = std::max(floorGain, float(std::sqrt(std::max(0.0, sub))));
            }
            for (int k = 0; k < bins; ++k) {
                float sum = 0;
                int n = 0;
                for (int d = -2; d <= 2; ++d)
                    if (k + d >= 0 && k + d < bins) sum += gain[size_t(k + d)], ++n;
                // Gains fall gradually (no "musical noise" from bins flickering on and off).
                smooth[size_t(k)] = std::max(sum / float(n), prev[size_t(k)] * 0.6f);
                smooth[size_t(k)] = std::max(smooth[size_t(k)], floorGain);
            }
            prev = smooth;
            for (int i = 0; i < N; ++i) frame[size_t(i)] = sampleAt(f * hop - N + i) * window[size_t(i)];
            fwd.fn(fwd.ctx, spec.data(), frame.data(), sizeof(float));
            for (int k = 0; k < bins; ++k) {
                spec[size_t(k)].re *= smooth[size_t(k)];
                spec[size_t(k)].im *= smooth[size_t(k)];
            }
            inv.fn(inv.ctx, timeOut.data(), spec.data(), sizeof(AVComplexFloat));
            for (int i = 0; i < N; ++i) {
                const int64_t s = f * hop - N + i;
                if (s >= 0 && s < frames) acc[size_t(s)] += timeOut[size_t(i)] * window[size_t(i)];
            }
        }
        for (int64_t s = 0; s < frames; ++s)
            out.samples[size_t(s) * 2 + size_t(ch)] = norm[size_t(s)] > 1e-6f ? acc[size_t(s)] / norm[size_t(s)] : 0.0f;
    }
}

// ---- De-reverb ------------------------------------------------------------------

double estimateReverbTime(const AudioBuffer& in) {
    // The level in 10 ms steps (500 Hz to 4 kHz, smoothed over 50 ms). After each loud moment that stops, the
    // level falls at the room's rate once the direct sound has gone; the time to fall from 5 to 25 dB below the
    // peak, times three, is that fall's RT60 (as T20 is measured on an impulse response). Sound that fades by itself
    // falls more slowly than the room allows, so the faster falls measure the room.
    const int sr = std::max(8000, in.sampleRate);
    const int64_t frames = in.frames();
    const int step = sr / 100;
    if (frames < step * 100) return 0;
    const double ah = std::exp(-2 * M_PI * 500.0 / sr), al = std::exp(-2 * M_PI * std::min(4000.0, 0.45 * sr) / sr);
    double hpPrevIn = 0, hp = 0, lp = 0, acc = 0;
    std::vector<double> level;
    for (int64_t s = 0; s < frames; ++s) {
        const double x = 0.5 * (double(in.samples[size_t(s) * 2]) + in.samples[size_t(s) * 2 + 1]);
        hp = ah * (hp + x - hpPrevIn);
        hpPrevIn = x;
        lp = (1 - al) * hp + al * lp;
        acc += lp * lp;
        if ((s + 1) % step == 0) {
            level.push_back(10 * std::log10(acc / step + 1e-20));
            acc = 0;
        }
    }
    return reverbTimeFromLevels(level);
}

double reverbTimeFromLevels(const std::vector<double>& level) {
    const size_t n = level.size();
    if (n < 100) return 0;
    std::vector<double> sm(n);
    for (size_t i = 0; i < n; ++i) {
        double sum = 0;
        int c = 0;
        for (int d = -2; d <= 2; ++d)
            if (i + size_t(d) < n) sum += level[i + size_t(d)], ++c;
        sm[i] = sum / c;
    }
    const double loudest = *std::max_element(sm.begin(), sm.end());
    std::vector<double> times;
    for (size_t p = 5; p + 5 < n; ++p) {
        if (sm[p] < loudest - 30) continue;
        bool peak = true;
        for (size_t k = 1; k <= 5 && peak; ++k) peak = sm[p] >= sm[p - k] && sm[p] >= sm[p + k];
        if (!peak) continue;
        // Follow the fall until the sound starts again (3 dB above the lowest so far) or two seconds pass.
        double lowest = sm[p];
        size_t t5 = 0, t25 = 0;
        for (size_t j = p + 1; j < n && j < p + 200; ++j) {
            if (sm[j] > lowest + 3) break;
            lowest = std::min(lowest, sm[j]);
            if (!t5 && sm[j] <= sm[p] - 5) t5 = j;
            if (!t25 && sm[j] <= sm[p] - 25) {
                t25 = j;
                break;
            }
        }
        if (t5 && t25 && t25 > t5 + 2) times.push_back(3.0 * double(t25 - t5) * 0.01);
    }
    if (times.size() < 3) return 0;
    std::sort(times.begin(), times.end());
    return std::clamp(times[size_t(double(times.size() - 1) * 0.25)], 0.1, 5.0);
}

void dereverb(const AudioBuffer& in, AudioBuffer& out, double amount, double reverbTime, double maxReductionDb,
              const std::atomic<bool>* cancel) {
    out.sampleRate = in.sampleRate;
    out.samples.assign(in.samples.size(), 0.0f);
    const int64_t frames = in.frames();
    const int sr = std::max(8000, in.sampleRate);
    int N = 2048;
    while (N > 256 && double(N) / sr > 0.04) N /= 2;
    while (double(N) / sr < 0.02) N *= 2;
    const int hop = N / 4, bins = N / 2 + 1;
    amount = std::clamp(amount, 0.0, 100.0) / 100.0;
    if (reverbTime <= 0) reverbTime = estimateReverbTime(in);
    if (reverbTime <= 0) reverbTime = 0.5;
    Tx fwd(N, false), inv(N, true);
    if (frames < N || amount <= 0 || !fwd.ctx || !inv.ctx) {
        out.samples = in.samples;
        return;
    }
    std::vector<float> window(static_cast<size_t>(N));
    for (int i = 0; i < N; ++i) window[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * M_PI * (i + 0.5) / N));
    const int64_t nFrames = (frames + N) / hop + 1;
    // Late reverberation starts about 50 ms after the direct sound; by then the room has decayed by this much.
    const double frameSec = double(hop) / sr;
    const int delayFrames = std::max(1, int(std::lround(0.05 / frameSec)));
    const double decay = std::exp(-2 * 3 * std::log(10.0) / reverbTime * delayFrames * frameSec);
    const double minGain = std::pow(10.0, -std::clamp(maxReductionDb, 0.0, 60.0) / 20.0);
    AlignedBuf<float> frame(static_cast<size_t>(N)), timeOut(static_cast<size_t>(N));
    AlignedBuf<AVComplexFloat> spec(static_cast<size_t>(bins) + 1);
    std::vector<float> norm(size_t(frames) + size_t(N), 0.0f);
    for (int64_t f = 0; f < nFrames; ++f)
        for (int i = 0; i < N; ++i) {
            const int64_t s = f * hop - N + i;
            if (s >= 0 && s < frames) norm[size_t(s)] += window[size_t(i)] * window[size_t(i)];
        }
    for (int ch = 0; ch < 2; ++ch) {
        auto sampleAt = [&](int64_t s) { return s >= 0 && s < frames ? in.samples[size_t(s) * 2 + size_t(ch)] : 0.0f; };
        // The power spectrum of every frame, smoothed over about 50 ms, kept for the delay.
        std::vector<float> smooth(size_t(nFrames) * size_t(bins), 0.0f);
        std::vector<float> acc(size_t(frames) + size_t(N), 0.0f), prevGain(size_t(bins), 1.0f);
        for (int64_t f = 0; f < nFrames; ++f) {
            if (cancel && cancel->load()) return;
            for (int i = 0; i < N; ++i) frame[size_t(i)] = sampleAt(f * hop - N + i) * window[size_t(i)];
            fwd.fn(fwd.ctx, spec.data(), frame.data(), sizeof(float));
            float* sp = &smooth[size_t(f) * size_t(bins)];
            const float* before = f > 0 ? &smooth[size_t(f - 1) * size_t(bins)] : nullptr;
            const float* late = f >= delayFrames ? &smooth[size_t(f - delayFrames) * size_t(bins)] : nullptr;
            for (int k = 0; k < bins; ++k) {
                const double p = double(spec[size_t(k)].re) * spec[size_t(k)].re + double(spec[size_t(k)].im) * spec[size_t(k)].im;
                sp[k] = float(before ? 0.85 * before[k] + 0.15 * p : p);
                // Over-subtracting a little (1.3) takes more of the tail for little cost to the voice.
                double g = 1;
                if (late) g = std::sqrt(std::max(minGain * minGain, 1.0 - 1.3 * decay * late[k] / std::max(1e-20, p)));
                // Gains recover gradually, so the tail does not flicker ("musical noise").
                g = std::max(g, double(prevGain[size_t(k)]) * 0.5);
                prevGain[size_t(k)] = float(g);
                const float gg = float(1.0 - amount * (1.0 - g));
                spec[size_t(k)].re *= gg;
                spec[size_t(k)].im *= gg;
            }
            inv.fn(inv.ctx, timeOut.data(), spec.data(), sizeof(AVComplexFloat));
            for (int i = 0; i < N; ++i) {
                const int64_t s = f * hop - N + i;
                if (s >= 0 && s < frames) acc[size_t(s)] += timeOut[size_t(i)] * window[size_t(i)];
            }
        }
        for (int64_t s = 0; s < frames; ++s)
            out.samples[size_t(s) * 2 + size_t(ch)] = norm[size_t(s)] > 1e-6f ? acc[size_t(s)] / norm[size_t(s)] : 0.0f;
    }
}

// ---- Voice isolation (RNNoise) -------------------------------------------------

namespace {
std::vector<float> resample(const std::vector<float>& in, double from, double to) {
    if (from == to || in.empty()) return in;
    const size_t n = size_t(std::llround(double(in.size()) * to / from));
    std::vector<float> out(n);
    const double step = from / to;
    for (size_t i = 0; i < n; ++i) {
        const double pos = double(i) * step;
        const size_t j = std::min(size_t(pos), in.size() - 1);
        const size_t j1 = std::min(j + 1, in.size() - 1);
        const float f = float(pos - double(j));
        out[i] = in[j] + (in[j1] - in[j]) * f;
    }
    return out;
}
}  // namespace

#ifdef MONTAGE_WITH_RNNOISE
namespace {
// RNNoise's output lags its input by this many samples at 48 kHz:
constexpr int kRnnoiseDelay = 960;  // two 10 ms frames (measured by the voice isolation test)
}  // namespace
#endif

bool isolateVoice(const AudioBuffer& in, AudioBuffer& out, double amount, const std::atomic<bool>* cancel) {
#ifdef MONTAGE_WITH_RNNOISE
    out.sampleRate = in.sampleRate;
    out.samples.assign(in.samples.size(), 0.0f);
    const int64_t frames = in.frames();
    const float mix = float(std::clamp(amount, 0.0, 100.0) / 100.0);
    const int fs = rnnoise_get_frame_size();
    for (int ch = 0; ch < 2; ++ch) {
        std::vector<float> mono(static_cast<size_t>(frames));
        for (int64_t s = 0; s < frames; ++s) mono[size_t(s)] = in.samples[size_t(s) * 2 + size_t(ch)] * 32768.0f;
        std::vector<float> x = resample(mono, in.sampleRate, 48000);
        const size_t n = x.size();
        x.resize(n + size_t(kRnnoiseDelay) + size_t(fs), 0.0f);  // flush the delay
        std::vector<float> y(x.size(), 0.0f);
        DenoiseState* st = rnnoise_create(nullptr);
        for (size_t i = 0; i + size_t(fs) <= x.size(); i += size_t(fs)) {
            if (cancel && cancel->load()) {
                rnnoise_destroy(st);
                return false;
            }
            rnnoise_process_frame(st, &y[i], &x[i]);
        }
        rnnoise_destroy(st);
        y.erase(y.begin(), y.begin() + std::min<size_t>(kRnnoiseDelay, y.size()));
        y.resize(n);
        std::vector<float> back = resample(y, 48000, in.sampleRate);
        back.resize(size_t(frames), 0.0f);
        for (int64_t s = 0; s < frames; ++s) {
            const float dry = in.samples[size_t(s) * 2 + size_t(ch)];
            out.samples[size_t(s) * 2 + size_t(ch)] = dry + (back[size_t(s)] / 32768.0f - dry) * mix;
        }
    }
    return true;
#else
    (void)in;
    (void)out;
    (void)amount;
    (void)cancel;
    return false;
#endif
}

bool enhanceSpeech(const AudioBuffer& in, AudioBuffer& out, double amount, double maxReductionDb, bool background,
                   const std::atomic<bool>* cancel, std::string* error) {
    if (!speechEnhancerAvailable()) {
        if (error) *error = "This build of Montage cannot enhance speech (it was built without ONNX Runtime)";
        return false;
    }
    const int64_t frames = in.frames();
    const float mix = float(std::clamp(amount, 0.0, 100.0) / 100.0);
    // Never further down than the limit: the original, that much quieter, stays under the result.
    const float floor = maxReductionDb >= 100 ? 0.0f : float(std::pow(10.0, -std::max(0.0, maxReductionDb) / 20.0));
    std::vector<float> ch[2];
    for (int c = 0; c < 2; ++c) {
        ch[c].resize(size_t(frames));
        for (int64_t s = 0; s < frames; ++s) ch[c][size_t(s)] = in.samples[size_t(s) * 2 + size_t(c)];
    }
    // A mono recording (both sides the same) is enhanced once.
    const bool mono = ch[0] == ch[1];
    std::vector<float> wet[2];
    bool ok[2] = {true, true};
    std::string err[2];
    auto run = [&](int c) {
        std::vector<float> y;
        ok[c] = enhanceSpeech48k(resample(ch[c], in.sampleRate, 48000), y, cancel, &err[c]);
        if (!ok[c]) return;
        wet[c] = resample(y, 48000, in.sampleRate);
        wet[c].resize(size_t(frames), 0.0f);
    };
    if (mono) {
        run(0);
    } else {
        std::thread other(run, 1);
        run(0);
        other.join();
    }
    if (!ok[0] || !ok[1]) {
        if (error) *error = !ok[0] ? err[0] : err[1];
        return false;
    }
    out.sampleRate = in.sampleRate;
    out.samples.assign(in.samples.size(), 0.0f);
    for (int c = 0; c < 2; ++c) {
        const std::vector<float>& w = wet[mono ? 0 : c];
        for (int64_t s = 0; s < frames; ++s) {
            const float dry = ch[c][size_t(s)], speech = w[size_t(s)];
            // What is kept, with what is taken out let through at the floor.
            const float kept = background ? dry - speech * (1 - floor) : speech * (1 - floor) + dry * floor;
            out.samples[size_t(s) * 2 + size_t(c)] = dry + (kept - dry) * mix;
        }
    }
    return true;
}

namespace {
std::vector<float> channelOf(const AudioBuffer& in, int c) {
    const int64_t frames = in.frames();
    std::vector<float> x(static_cast<size_t>(frames));
    for (int64_t s = 0; s < frames; ++s) x[size_t(s)] = in.samples[size_t(s) * 2 + size_t(c)];
    return x;
}
}  // namespace

bool bandwidthExtensionApplies(const Effect& e, const Clip& c) {
    return e.type != "bandwidth_extension" || (c.role != "Music" && c.role != "Effects");
}

BweResult bandwidthPlanFor(const AudioBuffer& in, double cutoff) {
    BweResult r;
    if (cutoff > 0) {
        r.cutoff = std::min(cutoff, in.sampleRate / 2.0);
    } else {
        const int64_t frames = in.frames();
        std::vector<float> mid(static_cast<size_t>(frames));
        for (int64_t s = 0; s < frames; ++s) mid[size_t(s)] = 0.5f * (in.samples[size_t(s) * 2] + in.samples[size_t(s) * 2 + 1]);
        r.cutoff = speechCutoff(mid, in.sampleRate);
    }
    r.plan = bwePlan(r.cutoff, in.sampleRate);
    return r;
}

bool restoreBandwidth(const AudioBuffer& in, AudioBuffer& out, double amount, double cutoff, const std::atomic<bool>* cancel,
                      std::string* error, const BweNetwork& network, BweResult* result) {
    const BweResult plan = bandwidthPlanFor(in, cutoff);
    if (result) *result = plan;
    out = in;
    if (plan.plan.empty() || amount <= 0) return true;
    std::vector<float> ch[2] = {channelOf(in, 0), channelOf(in, 1)};
    const bool mono = ch[0] == ch[1];
    const int64_t frames = in.frames();
    for (int c = 0; c < (mono ? 1 : 2); ++c) {
        std::vector<float> y;
        if (!extendBandwidth(ch[c], in.sampleRate, y, amount, plan.cutoff, network, cancel, error)) return false;
        for (int64_t s = 0; s < frames; ++s) {
            out.samples[size_t(s) * 2 + size_t(c)] = y[size_t(s)];
            if (mono) out.samples[size_t(s) * 2 + 1] = y[size_t(s)];
        }
    }
    return true;
}

// ---- Cache --------------------------------------------------------------------

namespace {

struct Job {
    AudioBufferPtr result;
    bool done = false;
    bool needed = false;  // an export (or other blocking caller) is waiting for it: never cancelled
    bool modelMissing = false;  // an effect was left out for want of its model (dropped once one is downloaded)
    bool background = false;    // running on a thread of its own (cleanupProgress counts it)
    std::string unread;         // a file it needed that could not be read whole ("" none): made again from `again` on
    std::chrono::steady_clock::time_point again{};
    AudioBufferPtr before;      // the one it is made in place of, heard meanwhile
    std::atomic<bool> cancel{false};
    std::atomic<double> progress{0};  // 0..1
};

std::mutex gCacheMutex;
std::condition_variable gCacheDone;
std::list<std::pair<std::string, std::shared_ptr<Job>>> gCache;  // most recently used first
std::atomic<int> gRunning{0};
// Each cleaned copy is the whole recording, so the cache is bounded: a few versions of each file (the one heard and
// the last few settings, for undo), twelve in all, and no more than 2 GiB of sound.
constexpr size_t kMaxCached = 12, kMaxPerFile = 3;
constexpr size_t kMaxBytes = size_t(2) << 30;

std::string fileOfKey(const std::string& key) {
    const size_t bar = key.find('|');
    const size_t second = bar == std::string::npos ? bar : key.find('|', bar + 1);
    return key.substr(0, second);  // the path and the rate
}

// Drops the least recently used entries past the limits; a job still running for nobody in particular stops.
void trimCache() {
    std::map<std::string, size_t> perFile;
    size_t bytes = 0, count = 0;
    for (auto it = gCache.begin(); it != gCache.end();) {
        const AudioBufferPtr& held = it->second->done ? it->second->result : it->second->before;
        const size_t size = held ? held->samples.size() * sizeof(float) : 0;
        const bool keep = it == gCache.begin() ||
                          (count < kMaxCached && perFile[fileOfKey(it->first)] < kMaxPerFile && bytes + size <= kMaxBytes);
        if (!keep) {
            if (!it->second->done && !it->second->needed) it->second->cancel = true;
            it = gCache.erase(it);
            continue;
        }
        ++perFile[fileOfKey(it->first)];
        bytes += size;
        ++count;
        ++it;
    }
}

std::string keyFor(const std::string& path, int rate, const std::vector<const Effect*>& effects) {
    std::string key = path + "|" + std::to_string(rate);
    char buf[64];
    for (const Effect* e : effects) {
        key += "|" + e->type;
        for (const auto& [name, param] : e->params) {
            std::snprintf(buf, sizeof buf, ":%s=%.9g", name.c_str(), param.at(0));
            key += buf;
        }
        // Spectral Repair's regions; an ARA plug-in's state and archive (long ones by their length and hash, so the
        // key stays short: it is looked up every block).
        for (const auto& [name, text] : e->strings) {
            if (text.size() <= 256) {
                key += ":" + name + "=" + text;
                continue;
            }
            uint64_t h = 1469598103934665603ull;  // FNV-1a
            for (unsigned char ch : text) h = (h ^ ch) * 1099511628211ull;
            std::snprintf(buf, sizeof buf, "#%zu.%016llx", text.size(), static_cast<unsigned long long>(h));
            key += ":" + name + buf;
        }
    }
    return key;
}

AudioBufferPtr process(const AudioBufferPtr& source, const std::vector<Effect>& effects, const std::atomic<bool>* cancel,
                       bool* modelMissing = nullptr) {
    AudioBufferPtr cur = source;
    for (const Effect& e : effects) {
        if (cancel && cancel->load()) return source;
        auto out = std::make_shared<AudioBuffer>();
        bool ok = false;
        if (e.type == "denoise") {
            reduceNoise(*cur, *out, e.p("reduction_db", 0, 15), e.p("sensitivity", 0, 50), cancel);
            ok = true;
        } else if (e.type == "voice_isolate") {
            ok = isolateVoice(*cur, *out, e.p("amount", 0, 100), cancel);
        } else if (e.type == "enhance_speech") {
            ok = enhanceSpeech(*cur, *out, e.p("amount", 0, 100), e.p("max_reduction_db", 0, 100), e.p("keep", 0) > 0.5, cancel);
        } else if (e.type == "bandwidth_extension") {
            std::string err;
            ok = restoreBandwidth(*cur, *out, e.p("amount", 0, 100), e.p("cutoff_hz", 0, 0), cancel, &err);
            if (!ok && !err.empty() && !(cancel && cancel->load())) {
                std::fprintf(stderr, "Bandwidth Extension left out: %s\n", err.c_str());
                if (modelMissing && err.find("not downloaded") != std::string::npos) *modelMissing = true;
            }
        } else if (e.type == "declick") {
            declick(*cur, *out, e.p("sensitivity", 0, 50), e.p("max_ms", 0, 2), nullptr, cancel);
            ok = true;
        } else if (e.type == "declip") {
            ok = declip(*cur, *out, e.p("clip_level_db", 0, 0), nullptr, cancel);
        } else if (e.type == "deplosive") {
            deplosive(*cur, *out, e.p("sensitivity", 0, 50), e.p("reduction_db", 0, 24), nullptr, cancel);
            ok = true;
        } else if (e.type == "dewind") {
            dewind(*cur, *out, e.p("amount", 0, 100), e.p("max_reduction_db", 0, 24), cancel);
            ok = true;
        } else if (e.type == "dereverb") {
            dereverb(*cur, *out, e.p("amount", 0, 80), e.p("reverb_time", 0, 0), e.p("max_reduction_db", 0, 18), cancel);
            ok = true;
        } else if (e.type == "spectral_repair") {
            spectralRepair(*cur, *out, spectralRegionsFromString(e.s("regions")), cancel);
            ok = true;
        } else if (e.type == "azimuth") {
            ok = correctAzimuth(*cur, *out, e.p("adaptive", 0, 0) > 0.5, e.p("polarity", 0, 1) > 0.5, cancel, nullptr, e.p("all_channels", 0, 0) > 0.5);
        } else if (e.type == "pitch_shift") {
            pitchShift(*cur, *out, e.p("semitones", 0, 0) + e.p("cents", 0, 0) / 100, cancel);
            ok = true;
        }
        if (ok) cur = out;
    }
    return cancel && cancel->load() ? source : cur;
}

// In place, radix 2 (n a power of two); `inverse` unscaled.
void fieldFft(std::vector<std::complex<double>>& a, bool inverse) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const std::complex<double> step = std::polar(1.0, (inverse ? 2 : -2) * M_PI / double(len));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w = 1;
            for (size_t k = 0; k < len / 2; ++k, w *= step) {
                const auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
            }
        }
    }
}

// An ambisonic field (W, Y, Z, X and, to higher orders, on: any channel count) through the effects. Cleaning each
// channel on its own would treat each direction differently and smear the field, so W (the sound from all round) is
// processed as a sound of its own, and what that did to it, frequency by frequency over time, is done to the other
// channels too: every direction is turned down alike and the field keeps its shape. Pitch Shift moves frequencies
// rather than turning them down, so a chain with it works on the channels in pairs.
AudioBufferPtr processField(const AudioBufferPtr& source, const std::vector<Effect>& chain, const std::atomic<bool>* cancel) {
    // Bandwidth Extension makes a new band rather than turning one down, which W's change cannot carry to the other
    // channels: a field is left without it.
    std::vector<Effect> effects = chain;
    std::erase_if(effects, [](const Effect& e) { return e.type == "bandwidth_extension"; });
    if (effects.empty()) return source;
    const int64_t n = source->frames();
    const int nch = source->channels;
    const size_t stride = size_t(nch);
    const auto& in = source->samples;
    auto pair = [&](int a, int b) {
        auto buf = std::make_shared<AudioBuffer>();
        buf->sampleRate = source->sampleRate;
        buf->samples.resize(size_t(n) * 2);
        for (int64_t i = 0; i < n; ++i) {
            buf->samples[size_t(i) * 2] = in[size_t(i) * stride + size_t(a)];
            buf->samples[size_t(i) * 2 + 1] = in[size_t(i) * stride + size_t(b)];
        }
        return AudioBufferPtr(buf);
    };
    auto out = std::make_shared<AudioBuffer>();
    out->sampleRate = source->sampleRate;
    out->channels = nch;
    out->samples.assign(size_t(n) * stride, 0.0f);
    const bool shifts = std::any_of(effects.begin(), effects.end(), [](const Effect& e) { return e.type == "pitch_shift"; });
    if (shifts) {
        for (int a = 0; a < nch; a += 2) {
            const int b = std::min(a + 1, nch - 1);  // (an odd count's last channel paired with itself)
            const AudioBufferPtr two = process(pair(a, b), effects, cancel);
            if ((cancel && cancel->load()) || !two) return source;
            for (int64_t i = 0; i < n && i < two->frames(); ++i) {
                out->samples[size_t(i) * stride + size_t(a)] = two->samples[size_t(i) * 2];
                out->samples[size_t(i) * stride + size_t(b)] = two->samples[size_t(i) * 2 + 1];
            }
        }
        return out;
    }
    const AudioBufferPtr cleaned = process(pair(0, 0), effects, cancel);
    if ((cancel && cancel->load()) || cleaned == nullptr) return source;
    // W as cleaned (both sides of the pair were W), and the change it went through in short overlapping frames: the
    // ratio of the cleaned to the original magnitude per frequency, applied to the other three.
    constexpr size_t N = 2048, hop = N / 4;
    std::vector<double> window(N);
    for (size_t i = 0; i < N; ++i) window[i] = 0.5 - 0.5 * std::cos(2 * M_PI * double(i) / double(N));
    const double norm = 1.5;  // a Hann window applied twice at a quarter hop adds up to 1.5
    const size_t others = stride - 1;
    std::vector<double> acc(size_t(n + int64_t(N)) * others, 0.0);
    std::vector<std::complex<double>> w(N), wc(N), x(N);
    auto sample = [&](const AudioBuffer& b, int64_t i, int ch, int stride) {
        return i >= 0 && i < b.frames() ? double(b.samples[size_t(i) * size_t(stride) + size_t(ch)]) : 0.0;
    };
    for (int64_t f = -int64_t(N); f < n; f += int64_t(hop)) {
        if (cancel && cancel->load()) return source;
        for (size_t i = 0; i < N; ++i) {
            w[i] = sample(*source, f + int64_t(i), 0, nch) * window[i];
            wc[i] = sample(*cleaned, f + int64_t(i), 0, 2) * window[i];
        }
        fieldFft(w, false);
        fieldFft(wc, false);
        std::vector<double> gain(N);
        for (size_t k = 0; k < N; ++k) gain[k] = std::min(2.0, std::abs(wc[k]) / (std::abs(w[k]) + 1e-9));
        for (int ch = 1; ch < nch; ++ch) {
            for (size_t i = 0; i < N; ++i) x[i] = sample(*source, f + int64_t(i), ch, nch) * window[i];
            fieldFft(x, false);
            for (size_t k = 0; k < N; ++k) x[k] *= gain[k];
            fieldFft(x, true);
            for (size_t i = 0; i < N; ++i) {
                const int64_t o = f + int64_t(i);
                if (o >= 0 && o < n) acc[size_t(o) * others + size_t(ch - 1)] += x[i].real() / double(N) * window[i] / norm;
            }
        }
    }
    for (int64_t i = 0; i < n; ++i) {
        out->samples[size_t(i) * stride] = float(sample(*cleaned, i, 0, 2));
        for (int ch = 1; ch < nch; ++ch) out->samples[size_t(i) * stride + size_t(ch)] = float(acc[size_t(i) * others + size_t(ch - 1)]);
    }
    return out;
}

std::atomic<size_t> gAzimuthBudgetForTesting{0}, gAzimuthReadForTesting{0};

// Azimuth on every channel of a file of more than two (a four- or eight-track tape): the file's own tracks lined up
// (audio/TapeRepair.h correctAzimuth), then mixed as the clip plays them. The clip's mix (`mix`: the file's stereo
// mix, or the channels it picks) is found to be the tracks weighted (least squares over them, which holds to rounding
// for FFmpeg's downmix and for picked channels alike), and those weights mix the lined-up tracks; the tracks it does
// not hear are left out of the lining up. Null where there is nothing to do or the mix is not found so.
AudioBufferPtr alignedTracks(const std::string& key, const AudioBufferPtr& mix, const Effect& e, const std::atomic<bool>* cancel) {
    if (!mix || mix->channels != 2 || isAmbisonicAudioKey(key)) return nullptr;
    const std::string file = audioKeyFile(key);
    std::vector<std::vector<float>> tracks;
    int total = 0;
    // (every track of the file is held while it is lined up: past a budget, 2^29 samples (2 GB) in all, or where
    // memory runs out, the effect is left to work on the mix, as it does on a stereo file, rather than end Montage;
    // the file is read no further then)
    const size_t kBudget = gAzimuthBudgetForTesting.load() ? gAzimuthBudgetForTesting.load() : size_t(1) << 29;
    size_t held = 0;
    bool tooBig = false;
    bool read = false, unread = false;
    std::atomic<bool> stop{false};  // (too big, or the work cancelled)
    gAzimuthReadForTesting = 0;
    try {
        read = decodeSourceChannels(
            file, mix->sampleRate, 1e12,
            [&](int channel, int count, const float* samples, size_t frames) {
                gAzimuthReadForTesting += frames * size_t(std::max(0, count));
                if (stop) return;
                if (cancel && cancel->load()) {
                    stop = true;
                    return;
                }
                if ((held += frames * size_t(std::max(0, count))) > kBudget) {
                    tooBig = true;
                    stop = true;
                    return;
                }
                if (channel + count > int(tracks.size())) tracks.resize(size_t(channel + count));
                for (int c = 0; c < count; ++c) {
                    std::vector<float>& t = tracks[size_t(channel + c)];
                    for (size_t i = 0; i < frames; ++i) t.push_back(samples[i * size_t(count) + size_t(c)]);
                }
            },
            &total, nullptr, &stop, &unread);
    } catch (const std::bad_alloc&) {
        tooBig = true;
    }
    if (cancel && cancel->load()) return nullptr;
    if (tooBig) {
        std::fprintf(stderr, "Azimuth on every channel: %s is too large to hold its tracks; worked on the mix instead\n", file.c_str());
        return nullptr;
    }
    if (unread) UnreadFootage::note(file);
    if (!read || tracks.size() < 3 || (cancel && cancel->load())) return nullptr;
    const size_t n = size_t(mix->frames()), N = tracks.size();
    auto at = [&](size_t c, size_t i) { return i < tracks[c].size() ? double(tracks[c][i]) : 0.0; };
    // The weights: normal equations over the mix's frames (its first minute: they do not change).
    const size_t fit = std::min(n, size_t(mix->sampleRate) * 60);
    std::vector<double> xx(N * N, 0.0), xy(N * 2, 0.0);
    for (size_t i = 0; i < fit; ++i)
        for (size_t a = 0; a < N; ++a) {
            const double va = at(a, i);
            if (va == 0) continue;
            for (size_t b = a; b < N; ++b) xx[a * N + b] += va * at(b, i);
            xy[a * 2] += va * mix->samples[i * 2], xy[a * 2 + 1] += va * mix->samples[i * 2 + 1];
        }
    for (size_t a = 0; a < N; ++a)
        for (size_t b = 0; b < a; ++b) xx[a * N + b] = xx[b * N + a];
    // (a track silent throughout gets no weight: its row and column are left out of the solve)
    std::vector<size_t> live;
    for (size_t a = 0; a < N; ++a)
        if (xx[a * N + a] > 0) live.push_back(a);
    const size_t L = live.size();
    if (L < 2) return nullptr;
    std::vector<double> m(L * (L + 2), 0.0);  // [A | b0 b1], Gauss-Jordan
    for (size_t r = 0; r < L; ++r) {
        for (size_t c = 0; c < L; ++c) m[r * (L + 2) + c] = xx[live[r] * N + live[c]];
        m[r * (L + 2) + L] = xy[live[r] * 2], m[r * (L + 2) + L + 1] = xy[live[r] * 2 + 1];
    }
    for (size_t c = 0; c < L; ++c) {
        size_t piv = c;
        for (size_t r = c + 1; r < L; ++r)
            if (std::fabs(m[r * (L + 2) + c]) > std::fabs(m[piv * (L + 2) + c])) piv = r;
        if (std::fabs(m[piv * (L + 2) + c]) < 1e-12) return nullptr;  // (two tracks alike: no one way to weigh them)
        for (size_t k = 0; k < L + 2; ++k) std::swap(m[c * (L + 2) + k], m[piv * (L + 2) + k]);
        const double d = m[c * (L + 2) + c];
        for (size_t k = 0; k < L + 2; ++k) m[c * (L + 2) + k] /= d;
        for (size_t r = 0; r < L; ++r) {
            if (r == c) continue;
            const double f = m[r * (L + 2) + c];
            for (size_t k = 0; k < L + 2; ++k) m[r * (L + 2) + k] -= f * m[c * (L + 2) + k];
        }
    }
    std::vector<double> weight(N * 2, 0.0);
    for (size_t r = 0; r < L; ++r) weight[live[r] * 2] = m[r * (L + 2) + L], weight[live[r] * 2 + 1] = m[r * (L + 2) + L + 1];
    // The weights must make the mix (to within -60 dB of it), and the tracks heard be three or more.
    double err = 0, energy = 0;
    for (size_t i = 0; i < fit; ++i)
        for (int s = 0; s < 2; ++s) {
            double v = 0;
            for (size_t c : live) v += weight[c * 2 + size_t(s)] * at(c, i);
            const double want = mix->samples[i * 2 + size_t(s)];
            err += (v - want) * (v - want), energy += want * want;
        }
    if (!(energy > 0) || err > energy * 1e-6) return nullptr;
    std::vector<size_t> heard;
    for (size_t c : live)
        if (std::fabs(weight[c * 2]) + std::fabs(weight[c * 2 + 1]) > 1e-4) heard.push_back(c);
    if (heard.size() < 3) return nullptr;
    // The heard tracks lined up, then mixed with the weights.
    AudioBuffer in;
    in.sampleRate = mix->sampleRate;
    in.channels = int(heard.size());
    in.samples.resize(n * heard.size());
    for (size_t i = 0; i < n; ++i)
        for (size_t k = 0; k < heard.size(); ++k) in.samples[i * heard.size() + k] = float(at(heard[k], i));
    tracks.clear();
    AudioBuffer lined;
    if (!correctAzimuth(in, lined, e.p("adaptive", 0, 0) > 0.5, e.p("polarity", 0, 1) > 0.5, cancel, nullptr, true)) return nullptr;
    auto out = std::make_shared<AudioBuffer>();
    out->sampleRate = mix->sampleRate;
    out->channels = 2;
    out->samples.resize(n * 2);
    for (size_t i = 0; i < n; ++i)
        for (int s = 0; s < 2; ++s) {
            double v = 0;
            for (size_t k = 0; k < heard.size(); ++k) v += weight[heard[k] * 2 + size_t(s)] * lined.samples[i * heard.size() + k];
            out->samples[i * 2 + size_t(s)] = float(v);
        }
    return out;
}

}  // namespace

int cleanupsRunning() { return gRunning.load(); }

CleanupProgress cleanupProgress() {
    CleanupProgress p;
    double sum = 0;
    std::lock_guard lock(gCacheMutex);
    for (const auto& kv : gCache)
        if (kv.second->background && !kv.second->done) {
            ++p.running;
            sum += kv.second->progress.load();
        }
    if (p.running > 0) p.fraction = sum / p.running;
    return p;
}

void retryCleanupsMissingModels() {
    std::lock_guard lock(gCacheMutex);
    std::erase_if(gCache, [](const auto& kv) { return kv.second->done && kv.second->modelMissing; });
}

void retryUnreadCleanups() {
    std::lock_guard lock(gCacheMutex);
    for (const auto& kv : gCache)
        if (kv.second->done) kv.second->again = {};
}

void setAzimuthTrackBudgetForTesting(size_t samples) { gAzimuthBudgetForTesting = samples; }
size_t azimuthSamplesReadForTesting() { return gAzimuthReadForTesting.load(); }

AudioBufferPtr cleanedAudio(const std::string& path, const AudioBufferPtr& source, const std::vector<const Effect*>& effects,
                            bool blocking, bool keep) {
    if (!source || effects.empty()) return source;
    // (of a file that could not be read to its end: made again when it could)
    const std::string key = keyFor(path, source->sampleRate, effects) + (source->cutShort ? "|to " + std::to_string(source->frames()) : std::string());
    std::shared_ptr<Job> job;
    bool start = false;
    {
        std::unique_lock lock(gCacheMutex);
        AudioBufferPtr before;
        while (!start) {
            auto it = std::find_if(gCache.begin(), gCache.end(), [&](const auto& kv) { return kv.first == key; });
            if (it != gCache.end()) {
                job = it->second;
                gCache.splice(gCache.begin(), gCache, it);
            } else {
                job = std::make_shared<Job>();
                job->background = !blocking;
                job->before = before;
                gCache.emplace_front(key, job);
                start = true;
            }
            if (blocking || keep) job->needed = true;
            trimCache();
            if (start) break;
            if (!job->done) {
                if (!blocking) return job->before;
                gCacheDone.wait(lock, [&] { return job->done; });
            }
            if (job->unread.empty()) return job->result;
            // Not whole, for a file that could not be read: made again when that is due, and for a blocking caller also when
            // it was made in the background, where nobody was told.
            if (std::chrono::steady_clock::now() < job->again && !(blocking && job->background)) {
                UnreadFootage::note(job->unread);
                return job->result;
            }
            before = job->result;
            std::erase_if(gCache, [&](const auto& kv) { return kv.second == job; });
        }
    }
    std::vector<Effect> copies;
    for (const Effect* e : effects) copies.push_back(*e);
    auto run = [job, source, copies, path]() mutable {
        const UnreadFootage watch;  // (tells the caller's too, where it runs on the caller's thread)
        const auto began = std::chrono::steady_clock::now();
        // Dialogue Alignment and elastic audio re-time the sound (every channel cut at the same places, so a field keeps
        // its directions): the effects either side of them run as a chain of their own.
        AudioBufferPtr r = source;
        // Azimuth on every channel of a file of more than two lines its tracks up first, before they are mixed (and
        // then not again on the mix).
        for (auto it = copies.begin(); it != copies.end(); ++it)
            if (it->type == "azimuth" && it->p("all_channels", 0, 0) > 0.5) {
                AudioBufferPtr lined;
                try {
                    lined = alignedTracks(path, source, *it, &job->cancel);
                } catch (const std::bad_alloc&) {
                    lined = nullptr;  // (the mix lined up instead, as on a stereo file)
                }
                if (lined) {
                    r = lined;
                    copies.erase(it);
                }
                break;
            }
        std::vector<Effect> chain;
        bool missing = false;
        auto ownStage = [](const Effect& e) {
            return e.type == "dialogue_align" || e.type == "ara" || e.type == "elastic_audio" || e.type == "pitch_contour" || e.type == "wow_flutter";
        };
        // (how far it has come, for cleanupProgress: the chains and the effects run on their own, each a stage)
        int stages = 0, stage = 0;
        bool inChain = false;
        for (const Effect& e : copies) {
            if (ownStage(e)) ++stages, inChain = false;
            else if (!inChain) ++stages, inChain = true;
        }
        auto advance = [&] { job->progress = std::min(1.0, double(++stage) / std::max(1, stages)); };
        auto flush = [&] {
            if (!chain.empty()) {
                r = r->channels >= 4 ? processField(r, chain, &job->cancel) : process(r, chain, &job->cancel, &missing);
                advance();
            }
            chain.clear();
        };
        for (const Effect& e : copies) {
            if (!ownStage(e)) {
                chain.push_back(e);
                continue;
            }
            flush();
            if (job->cancel.load()) break;
            [&] {
                if (e.type == "ara") {
                    // An ARA plug-in renders the whole source itself (audio/AraHost.h); one that fails leaves it as it was.
                    auto out = std::make_shared<AudioBuffer>();
                    std::string err;
                    if (ara::renderEffect(e, r, *out, &job->cancel, &err)) r = out;
                    else if (!err.empty()) std::fprintf(stderr, "ARA plug-in effect left out: %s\n", err.c_str());
                    return;
                }
                if (e.type == "wow_flutter") {
                    // The transfer's speed put back on every channel alike (audio/TapeRepair.h), so a field keeps its directions.
                    // (a sound with nothing to correct kept as it is, not copied)
                    auto out = std::make_shared<AudioBuffer>();
                    bool corrected = false;
                    try {
                        const auto part = [&](double f) { job->progress = std::min(1.0, (stage + std::clamp(f, 0.0, 1.0)) / std::max(1, stages)); };
                        // (effects saved before speech was looked at do not look at it)
                        WowFlutterSettings ws;
                        ws.wow = e.p("wow", 0, 100) / 100, ws.flutter = e.p("flutter", 0, 100) / 100, ws.pilotHz = e.p("pilot_hz", 0, 0);
                        ws.speech = e.p("speech", 0, 0) > 0.5, ws.speechRateHz = e.p("speech_rate_hz", 0, 0);
                        if (removeWowFlutter(*r, *out, ws, &job->cancel, nullptr, &corrected, part) &&
                            corrected)
                            r = out;
                    } catch (const std::bad_alloc&) {
                        // (too long a sound for the memory there is: it plays as it was)
                    }
                    return;
                }
                if (e.type == "elastic_audio" || e.type == "pitch_contour") {
                    // Warp markers and pitch edits (audio/ElasticAudio.h), on the whole sound.
                    try {
                        auto out = std::make_shared<AudioBuffer>();
                        playElasticEffect(e, *r, *out, &job->cancel);
                        r = out;
                    } catch (const std::exception&) {
                    }
                    return;
                }
                try {
                    auto out = std::make_shared<AudioBuffer>();
                    applyDialogueWarp(*r, dialogueWarpFromString(e.s("warp")), e.p("invert", 0) > 0.5, *out, &job->cancel);
                    r = out;
                } catch (const std::exception&) {
                    // Out of memory (a warp edited by hand): the sound plays as it was.
                }
            }();
            advance();
        }
        flush();
        if (job->cancel.load()) r = source;
        // Made again and no different, its footage still away: the one there was stays, and with it what was made of it
        // (the sound stretched to a speed, its pitch kept).
        if (const AudioBufferPtr& was = job->before; was && r && was->channels == r->channels && was->sampleRate == r->sampleRate &&
                                                     was->cutShort == r->cutShort && was->samples == r->samples)
            r = was;
        {
            std::lock_guard lock(gCacheMutex);
            job->result = r;
            job->modelMissing = missing;
            job->unread = watch.file();
            const auto now = std::chrono::steady_clock::now();
            job->again = now + std::max<std::chrono::steady_clock::duration>(std::chrono::seconds(1), 4 * (now - began));
            job->before = nullptr;
            job->done = true;
        }
        gCacheDone.notify_all();
    };
    if (blocking) {
        run();
        return job->result;
    }
    ++gRunning;
    const AudioBufferPtr meanwhile = job->before;  // (this thread's: nobody else touches it before the work is done)
    std::thread([run]() mutable {
        run();
        --gRunning;
    }).detach();
    return meanwhile;
}

}  // namespace montage
