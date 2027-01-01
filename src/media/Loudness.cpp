#include "Loudness.h"

#include <algorithm>
#include <cmath>
#include <vector>

extern "C" {
#include <libavutil/mem.h>
#include <libavutil/tx.h>
}

namespace montage {

namespace {

// The most channels measured (a 22.2 bed; of a larger ambisonic field, the first 24, its W among them).
constexpr int kMeterChannels = 24;

}  // namespace

// ---------------------------------------------------------------------------
// LeqMMeter

double LeqMMeter::weightingDb(double f) {
    if (f <= 0) return -200;
    // ITU-R 468's network response (its formula in closed form), +18.2 dB at the top of the curve's reference, then
    // ISO 21727's 5.6 dB lower.
    const double h1 = -4.737338981378384e-24 * std::pow(f, 6) + 2.043828333606125e-15 * std::pow(f, 4) - 1.363894795463638e-7 * f * f + 1;
    const double h2 = 1.306612257412824e-19 * std::pow(f, 5) - 2.118150887518656e-11 * std::pow(f, 3) + 5.559488023498642e-4 * f;
    const double r = 1.246332637532143e-4 * f / std::sqrt(h1 * h1 + h2 * h2);
    return 18.2 + 20 * std::log10(r) - 5.6;
}

struct LeqMMeter::Impl {
    int fs = 48000, channels = 1, stride = 1;  // (the first kMeterChannels of `stride` measured)
    std::vector<double> gains;
    int n = 0, taps = 0, block = 0;  // FFT size, FIR length, input frames per block
    AVTXContext* fwd = nullptr;
    AVTXContext* inv = nullptr;
    av_tx_fn fwdFn = nullptr, invFn = nullptr;
    std::vector<AVComplexDouble> response;  // the FIR's spectrum, n/2 + 1
    std::vector<std::vector<double>> pending, tail;  // per channel: this block's input; the last block's overflow
    size_t filled = 0;
    double energy = 0;   // of the weighted channels, summed
    int64_t frames = 0;

    ~Impl() {
        av_tx_uninit(&fwd);
        av_tx_uninit(&inv);
    }
    // Weights `count` pending frames of each channel and adds what comes out (and, at the end, the filter's tail).
    void flush(size_t count, bool last, double& total, std::vector<std::vector<double>>& tails) const {
        double* buf = static_cast<double*>(av_malloc(sizeof(double) * size_t(n + 2)));
        auto* spec = static_cast<AVComplexDouble*>(av_malloc(sizeof(AVComplexDouble) * size_t(n / 2 + 1)));
        for (int ch = 0; ch < channels; ++ch) {
            std::fill(buf, buf + n + 2, 0.0);
            std::copy(pending[size_t(ch)].begin(), pending[size_t(ch)].begin() + std::ptrdiff_t(count), buf);
            fwdFn(fwd, spec, buf, sizeof(double));
            for (int k = 0; k <= n / 2; ++k) {
                const AVComplexDouble a = spec[k], b = response[size_t(k)];
                spec[k] = {a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re};
            }
            invFn(inv, buf, spec, sizeof(AVComplexDouble));
            std::vector<double>& t = tails[size_t(ch)];
            const size_t out = count + size_t(taps) - 1;
            for (size_t i = 0; i < out; ++i) {
                const double y = buf[i] + (i < t.size() ? t[i] : 0.0);
                if (i < count || last) total += y * y;
                else buf[i] = y;
            }
            // (what runs past this block waits for the next; a block shorter than the tail keeps the rest of it too)
            std::vector<double> next(size_t(taps) - 1, 0.0);
            if (!last) {
                for (size_t i = count; i < out; ++i) next[i - count] = buf[i];
                for (size_t i = out; i < t.size(); ++i) next[i - count] += t[i];
            }
            t = std::move(next);
        }
        av_free(buf);
        av_free(spec);
    }
};

LeqMMeter::LeqMMeter(int sampleRate, int channels, const double* gains) : d_(std::make_unique<Impl>()) {
    Impl& d = *d_;
    d.fs = std::max(1, sampleRate);
    d.stride = std::max(1, channels);
    d.channels = std::clamp(channels, 1, kMeterChannels);
    d.gains.assign(size_t(d.channels), 1.0);
    if (gains)
        for (int ch = 0; ch < d.channels; ++ch) d.gains[size_t(ch)] = gains[ch];
    // Fine enough in frequency to follow the curve's low end (a third of the rate: 16384 at 48 kHz).
    d.n = 1024;
    while (d.n < d.fs / 3) d.n *= 2;
    d.taps = d.n / 2 - 1;
    d.block = d.n - d.taps + 1;
    double scale = 1.0, invScale = 1.0 / d.n;
    av_tx_init(&d.fwd, &d.fwdFn, AV_TX_DOUBLE_RDFT, 0, d.n, &scale, 0);
    av_tx_init(&d.inv, &d.invFn, AV_TX_DOUBLE_RDFT, 1, d.n, &invScale, 0);
    if (!d.fwd || !d.inv) return;  // (measures nothing)
    // The FIR: the curve sampled at the FFT's bins as a zero-phase response, its impulse centred and windowed
    // (Blackman), then its own spectrum.
    const int bins = d.n / 2 + 1;
    double* h = static_cast<double*>(av_malloc(sizeof(double) * size_t(d.n + 2)));
    auto* spec = static_cast<AVComplexDouble*>(av_malloc(sizeof(AVComplexDouble) * size_t(bins)));
    for (int k = 0; k < bins; ++k) spec[k] = {k == 0 ? 0.0 : std::pow(10.0, weightingDb(double(k) * d.fs / d.n) / 20), 0.0};
    d.invFn(d.inv, h, spec, sizeof(AVComplexDouble));
    double* fir = static_cast<double*>(av_mallocz(sizeof(double) * size_t(d.n + 2)));
    const int half = (d.taps - 1) / 2;
    for (int i = 0; i < d.taps; ++i) {
        const double w = 0.42 - 0.5 * std::cos(2 * M_PI * i / (d.taps - 1)) + 0.08 * std::cos(4 * M_PI * i / (d.taps - 1));
        fir[i] = h[(i - half + d.n) % d.n] * w;
    }
    d.fwdFn(d.fwd, spec, fir, sizeof(double));
    d.response.assign(spec, spec + bins);
    av_free(fir);
    av_free(h);
    av_free(spec);
    d.pending.assign(size_t(d.channels), std::vector<double>(size_t(d.block), 0.0));
    d.tail.assign(size_t(d.channels), std::vector<double>(size_t(d.taps) - 1, 0.0));
}

LeqMMeter::~LeqMMeter() = default;

void LeqMMeter::add(const float* data, int64_t frames) {
    Impl& d = *d_;
    if (!d.fwd || !d.inv) return;
    for (int64_t i = 0; i < frames; ++i) {
        for (int ch = 0; ch < d.channels; ++ch) d.pending[size_t(ch)][d.filled] = double(data[i * d.stride + ch]) * d.gains[size_t(ch)];
        if (++d.filled == size_t(d.block)) {
            d.flush(d.filled, false, d.energy, d.tail);
            d.filled = 0;
        }
    }
    d.frames += frames;
}

double LeqMMeter::leqm() const {
    const Impl& d = *d_;
    if (d.frames <= 0 || !d.fwd || !d.inv) return 0;
    // (the frames still pending, and the weighting's ringing after the last of them)
    double total = d.energy;
    std::vector<std::vector<double>> tails = d.tail;
    d.flush(d.filled, true, total, tails);
    const double mean = total / double(d.frames);
    return mean > 0 ? std::max(0.0, 10 * std::log10(mean) + 108.010299957) : 0.0;
}

double LeqMMeter::seconds() const { return double(d_->frames) / d_->fs; }

// ---------------------------------------------------------------------------
// PeakLimiter

PeakLimiter::PeakLimiter(int sampleRate, double ceilingDb, double lookaheadMs, double releaseMs, int channels)
    : ceiling_(float(std::pow(10.0, ceilingDb / 20.0))),
      channels_(std::max(1, channels)),
      lookahead_(std::max(1, int(std::lround(sampleRate * lookaheadMs / 1000.0)))),
      release_(std::exp(-1.0 / std::max(1.0, sampleRate * releaseMs / 1000.0))),
      delay_(size_t(lookahead_) * size_t(channels_), 0.f),
      box_(size_t(lookahead_), 1.f),
      boxSum_(double(lookahead_)) {}

void PeakLimiter::process(const float* in, float* out, int frames) {
    const size_t nc = size_t(channels_);
    for (int i = 0; i < frames; ++i, ++n_) {
        const float* x = in + size_t(i) * nc;
        // The gain this sample needs, and the smallest over the look-ahead window.
        float peak = 0;
        for (size_t c = 0; c < nc; ++c) peak = std::max(peak, std::fabs(x[c]));
        const float need = peak > ceiling_ ? ceiling_ / peak : 1.f;
        while (!minQueue_.empty() && minQueue_.back().second >= need) minQueue_.pop_back();
        minQueue_.emplace_back(n_, need);
        while (minQueue_.front().first < n_ - lookahead_) minQueue_.pop_front();
        const float lowest = minQueue_.front().second;
        // Averaged over the look-ahead, the gain ramps down before a peak and never exceeds what it needs.
        boxSum_ += double(lowest) - double(box_[boxPos_]);
        box_[boxPos_] = lowest;
        boxPos_ = (boxPos_ + 1) % box_.size();
        const double ramp = boxSum_ / double(lookahead_);
        gain_ = std::min(ramp, 1.0 - (1.0 - gain_) * release_);
        // Out goes the sample from `lookahead_` frames ago (read before `out` may overwrite `in`).
        float* slot = delay_.data() + delayPos_ * nc;
        for (size_t c = 0; c < nc; ++c) {
            const float v = x[c];
            const float d = slot[c];
            slot[c] = v;
            out[size_t(i) * nc + c] = float(d * gain_);
        }
        delayPos_ = (delayPos_ + 1) % size_t(lookahead_);
    }
}

}  // namespace montage
