#include "VoiceMatch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numeric>
#include <tuple>

#include "AudioFx.h"
#include "AutoMix.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "media/Decoder.h"

namespace montage {

namespace {

constexpr int kFft = 4096;
constexpr int kHop = 2048;
constexpr int kRate = 48000;

void fft(std::vector<std::complex<double>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = -2 * M_PI / double(len);
        const std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1);
            for (size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

// How much a band counts in the fit: the voice's core most, the extremes less.
double weight(double hz) { return hz < 150 || hz > 8000 ? 0.5 : 1.0; }

fx::ParametricEq makeEq(const VoiceEq& g, double rate) {
    fx::ParametricEq eq;
    eq.set(rate, {120, g.lowDb, 1}, {300, g.b1Db, 0.9}, {1200, g.b2Db, 0.9}, {4000, g.b3Db, 0.9}, {8000, g.highDb, 1}, 0);
    return eq;
}

VoiceEq fromGains(const std::array<double, 5>& v) {
    VoiceEq g;
    g.lowDb = v[0], g.b1Db = v[1], g.b2Db = v[2], g.b3Db = v[3], g.highDb = v[4];
    return g;
}

// Weighted RMS of a difference after removing its weighted mean (shape only).
double shapeRms(const std::vector<double>& d) {
    const auto& bands = voiceBands();
    double wsum = 0, mean = 0;
    for (size_t i = 0; i < d.size(); ++i) wsum += weight(bands[i]), mean += weight(bands[i]) * d[i];
    mean /= wsum;
    double acc = 0;
    for (size_t i = 0; i < d.size(); ++i) acc += weight(bands[i]) * (d[i] - mean) * (d[i] - mean);
    return std::sqrt(acc / wsum);
}

// Solves the small symmetric system a x = b (Gaussian elimination with pivoting).
template <size_t N>
std::array<double, N> solve(std::array<std::array<double, N>, N> a, std::array<double, N> b) {
    for (size_t c = 0; c < N; ++c) {
        size_t piv = c;
        for (size_t r = c + 1; r < N; ++r)
            if (std::fabs(a[r][c]) > std::fabs(a[piv][c])) piv = r;
        std::swap(a[c], a[piv]);
        std::swap(b[c], b[piv]);
        if (std::fabs(a[c][c]) < 1e-12) continue;
        for (size_t r = 0; r < N; ++r) {
            if (r == c) continue;
            const double f = a[r][c] / a[c][c];
            for (size_t k = c; k < N; ++k) a[r][k] -= f * a[c][k];
            b[r] -= f * b[c];
        }
    }
    std::array<double, N> x{};
    for (size_t i = 0; i < N; ++i) x[i] = std::fabs(a[i][i]) > 1e-12 ? b[i] / a[i][i] : 0;
    return x;
}

}  // namespace

const std::vector<double>& voiceBands() {
    static const std::vector<double> bands = {100,  125,  160,  200,  250,  315,  400,  500,  630,  800, 1000,
                                              1250, 1600, 2000, 2500, 3150, 4000, 5000, 6300, 8000, 10000};
    return bands;
}

std::vector<double> speechSpectrum(const std::vector<float>& mono, int rate) {
    const auto& bands = voiceBands();
    std::vector<double> out(bands.size(), -120.0);
    if (mono.size() < size_t(kFft)) return out;
    std::vector<double> window(kFft);
    for (int i = 0; i < kFft; ++i) window[size_t(i)] = 0.5 - 0.5 * std::cos(2 * M_PI * i / kFft);
    std::vector<std::vector<double>> frames;
    std::vector<double> energy;
    std::vector<std::complex<double>> buf(kFft);
    for (size_t start = 0; start + kFft <= mono.size(); start += kHop) {
        for (int i = 0; i < kFft; ++i) buf[size_t(i)] = mono[start + size_t(i)] * window[size_t(i)];
        fft(buf);
        std::vector<double> bandPower(bands.size(), 0.0);
        double total = 0;
        for (size_t b = 0; b < bands.size(); ++b) {
            const double lo = bands[b] / std::pow(2.0, 1.0 / 6), hi = bands[b] * std::pow(2.0, 1.0 / 6);
            const int i0 = std::max(1, int(std::ceil(lo * kFft / rate))), i1 = std::min(kFft / 2, int(std::floor(hi * kFft / rate)));
            for (int i = i0; i <= i1; ++i) bandPower[b] += std::norm(buf[size_t(i)]);
            if (i1 < i0) bandPower[b] = std::norm(buf[size_t(std::clamp(int(std::lround(bands[b] * kFft / rate)), 1, kFft / 2))]);
            total += bandPower[b];
        }
        frames.push_back(std::move(bandPower));
        energy.push_back(total);
    }
    // The louder 40 % of the frames: speech rather than pauses and room tone.
    std::vector<double> sorted = energy;
    std::sort(sorted.begin(), sorted.end());
    const double threshold = sorted[size_t(double(sorted.size()) * 0.6)];
    std::vector<double> sum(bands.size(), 0.0);
    int used = 0;
    for (size_t f = 0; f < frames.size(); ++f) {
        if (energy[f] < threshold || energy[f] <= 0) continue;
        for (size_t b = 0; b < bands.size(); ++b) sum[b] += frames[f][b];
        ++used;
    }
    if (used == 0) return out;
    for (size_t b = 0; b < bands.size(); ++b) out[b] = 10 * std::log10(std::max(1e-20, sum[b] / used));
    return out;
}

std::vector<double> withVoiceEq(const std::vector<double>& spectrum, const VoiceEq& g, double rate) {
    const fx::ParametricEq eq = makeEq(g, rate);
    std::vector<double> out = spectrum;
    const auto& bands = voiceBands();
    for (size_t b = 0; b < out.size() && b < bands.size(); ++b) out[b] += eq.responseDb(bands[b]);
    return out;
}

VoiceEq fitVoiceEq(const std::vector<double>& target, const std::vector<double>& reference, double rate) {
    const auto& bands = voiceBands();
    const size_t n = bands.size();
    VoiceEq g;
    if (target.size() != n || reference.size() != n) return g;
    std::vector<double> d(n);
    for (size_t b = 0; b < n; ++b) d[b] = std::clamp(reference[b] - target[b], -30.0, 30.0);
    g.beforeDb = shapeRms(d);
    // Gauss-Newton on the five gains plus a level offset (the level is not matched, only the shape),
    // with a little damping so gains stay modest when the data do not need them.
    std::array<double, 5> x{};
    for (int iter = 0; iter < 6; ++iter) {
        const fx::ParametricEq eq = makeEq(fromGains(x), rate);
        std::vector<double> r(n);
        for (size_t b = 0; b < n; ++b) r[b] = d[b] - eq.responseDb(bands[b]);
        // Jacobian by finite differences (1 dB).
        std::array<std::vector<double>, 5> J;
        for (size_t k = 0; k < 5; ++k) {
            std::array<double, 5> xp = x;
            xp[k] += 1;
            const fx::ParametricEq e2 = makeEq(fromGains(xp), rate);
            J[k].resize(n);
            for (size_t b = 0; b < n; ++b) J[k][b] = e2.responseDb(bands[b]) - eq.responseDb(bands[b]);
        }
        // Unknowns: 5 gain steps and the offset.
        std::array<std::array<double, 6>, 6> A{};
        std::array<double, 6> rhs{};
        for (size_t b = 0; b < n; ++b) {
            const double w = weight(bands[b]);
            std::array<double, 6> row{J[0][b], J[1][b], J[2][b], J[3][b], J[4][b], 1.0};
            for (size_t i = 0; i < 6; ++i) {
                rhs[i] += w * row[i] * r[b];
                for (size_t j = 0; j < 6; ++j) A[i][j] += w * row[i] * row[j];
            }
        }
        for (size_t i = 0; i < 5; ++i) A[i][i] += 0.05;  // damping, so steps stay small where the data say little
        const auto step = solve<6>(A, rhs);
        double moved = 0;
        for (size_t k = 0; k < 5; ++k) {
            const double nx = std::clamp(x[k] + step[k], -12.0, 12.0);
            moved = std::max(moved, std::fabs(nx - x[k]));
            x[k] = nx;
        }
        if (moved < 0.01) break;
    }
    const VoiceEq fitted = fromGains(x);
    g.lowDb = fitted.lowDb, g.b1Db = fitted.b1Db, g.b2Db = fitted.b2Db, g.b3Db = fitted.b3Db, g.highDb = fitted.highDb;
    const std::vector<double> after = withVoiceEq(target, g, rate);
    std::vector<double> rest(n);
    for (size_t b = 0; b < n; ++b) rest[b] = reference[b] - after[b];
    g.afterDb = shapeRms(rest);
    return g;
}

Effect voiceEqEffect(Project& p, const VoiceEq& g) {
    Effect e = makeEffect(p, "parametric_eq");
    e.params["low_hz"] = Param(120.0);
    e.params["low_db"] = Param(g.lowDb);
    e.params["b1_hz"] = Param(300.0);
    e.params["b1_db"] = Param(g.b1Db);
    e.params["b1_q"] = Param(0.9);
    e.params["b2_hz"] = Param(1200.0);
    e.params["b2_db"] = Param(g.b2Db);
    e.params["b2_q"] = Param(0.9);
    e.params["b3_hz"] = Param(4000.0);
    e.params["b3_db"] = Param(g.b3Db);
    e.params["b3_q"] = Param(0.9);
    e.params["high_hz"] = Param(8000.0);
    e.params["high_db"] = Param(g.highDb);
    e.strings["match"] = "voice";
    return e;
}

void applyVoiceEqTo(std::vector<float>& mono, const VoiceEq& g, double rate) {
    fx::ParametricEq eq = makeEq(g, rate);
    std::vector<float> stereo(mono.size() * 2);
    for (size_t i = 0; i < mono.size(); ++i) stereo[i * 2] = stereo[i * 2 + 1] = mono[i];
    for (size_t at = 0; at < mono.size(); at += 4096) eq.process(stereo.data() + at * 2, int(std::min<size_t>(4096, mono.size() - at)));
    for (size_t i = 0; i < mono.size(); ++i) mono[i] = stereo[i * 2];
}

namespace {
// What a clip plays as two sides, or as their mean (`right` null).
bool clipAudio(const Project& p, const Sequence& s, const Clip& c, std::vector<float>& mono, std::vector<float>* right, std::string* error,
               int rate) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m || !m->hasAudio || m->path.empty()) {
        if (error) *error = "The clip has no sound";
        return false;
    }
    AudioBufferPtr buf = decodeAudio(m->path, rate, error, nullptr, c.channels);
    if (!buf) return false;
    const double fps = s.fpsValue();
    double a = c.sourceFrameAt(c.start) / fps, b = c.sourceFrameAt(c.end() - 1) / fps;
    if (a > b) std::swap(a, b);
    const int64_t first = std::clamp<int64_t>(int64_t(a * rate), 0, buf->frames());
    const int64_t last = std::clamp<int64_t>(int64_t((b + 1 / fps) * rate), first, buf->frames());
    if (last - first < rate) {
        if (error) *error = "The clip is too short to measure its voice";
        return false;
    }
    const size_t ch = size_t(std::max(1, buf->channels));
    mono.resize(size_t(last - first));
    if (right) {
        right->resize(size_t(last - first));
        for (int64_t i = first; i < last; ++i) {
            mono[size_t(i - first)] = buf->samples[size_t(i) * ch];
            (*right)[size_t(i - first)] = buf->samples[size_t(i) * ch + (ch > 1 ? 1 : 0)];
        }
        return true;
    }
    for (int64_t i = first; i < last; ++i)
        mono[size_t(i - first)] = 0.5f * (buf->samples[size_t(i) * ch] + buf->samples[size_t(i) * ch + (ch > 1 ? 1 : 0)]);
    return true;
}
}  // namespace

bool clipSpeechAudio(const Project& p, const Sequence& s, const Clip& c, std::vector<float>& mono, std::string* error, int rate) {
    return clipAudio(p, s, c, mono, nullptr, error, rate);
}

bool clipStereoAudio(const Project& p, const Sequence& s, const Clip& c, std::vector<float>& left, std::vector<float>& right,
                     std::string* error, int rate) {
    return clipAudio(p, s, c, left, &right, error, rate);
}

bool clipSpeechSpectrum(const Project& p, const Sequence& s, const Clip& c, std::vector<double>& out, std::string* error) {
    std::vector<float> mono;
    if (!clipSpeechAudio(p, s, c, mono, error, kRate)) return false;
    out = speechSpectrum(mono, kRate);
    return true;
}

void applyVoiceEq(Project& p, Clip& c, const VoiceEq& eq) {
    c.effects.erase(std::remove_if(c.effects.begin(), c.effects.end(),
                                   [](const Effect& e) { return e.type == "parametric_eq" && e.s("match") == "voice"; }),
                    c.effects.end());
    c.effects.insert(c.effects.begin(), voiceEqEffect(p, eq));
}

int matchVoices(Project& p, Sequence& s, const std::vector<Id>& clips, const std::vector<double>& reference, std::string* error) {
    int n = 0;
    for (Id id : clips) {
        auto loc = edit::locate(s, id);
        if (!loc || loc->track.kind != TrackKind::Audio) continue;
        Clip* c = edit::clipById(s, id);
        // Measured without an earlier match, so matching again does not stack.
        std::vector<double> spectrum;
        if (!c || !clipSpeechSpectrum(p, s, *c, spectrum, error)) continue;
        applyVoiceEq(p, *c, fitVoiceEq(spectrum, reference));
        ++n;
    }
    return n;
}

// ---- EQ and level matching ------------------------------------------------------

namespace {

constexpr int kLongFft = 16384;  // (2.9 Hz a bin at 48 kHz: the 25 Hz third octave has two)

double soundLufs(const std::vector<float>& mono, int rate) { return classifyAudio(mono, rate).loudness; }

// Where a band's edges are (a third of an octave about its centre), and whether the rate reaches its top.
bool bandHeard(double hz, double rate) { return hz * std::pow(2.0, 1.0 / 6) < rate / 2; }

// The bands a match may use: a low shelf, bells between, a high shelf, spread evenly (in octaves) over the spectrum.
std::vector<MatchEqBand> matchLayout(int count, double rate) {
    count = std::clamp(count, 2, kEqMaxBands);
    const double top = std::min(14000.0, rate * 0.3);
    std::vector<MatchEqBand> out;
    out.push_back({kEqLowShelf, 40, 0, M_SQRT1_2});
    const int bells = count - 2;
    const double lo = 60, hi = std::min(10000.0, top * 0.7);
    const double spacing = bells > 1 ? std::log2(hi / lo) / (bells - 1) : 1;
    // (each bell about as wide as the step to the next, so together they follow any smooth curve)
    const double q = std::clamp(std::sqrt(std::pow(2.0, spacing)) / (std::pow(2.0, spacing) - 1) * 0.8, 0.7, 4.0);
    for (int k = 0; k < bells; ++k) out.push_back({kEqBell, bells > 1 ? lo * std::pow(2.0, spacing * k) : std::sqrt(lo * hi), 0, q});
    out.push_back({kEqHighShelf, top, 0, M_SQRT1_2});
    return out;
}

fx::EqBand toEqBand(const MatchEqBand& b) {
    fx::EqBand e{b.hz, b.db, b.q, fx::EqShape(b.type)};
    return e;
}

std::vector<fx::EqBand> eqBandsFor(const MatchEq& eq) {
    std::vector<fx::EqBand> out;
    for (size_t k = 0; k < eq.bands.size(); ++k) {
        out.push_back(toEqBand(eq.bands[k]));
        out.back().slot = int(k) + 1;  // (b1, b2, ... as the effect has them)
    }
    return out;
}

// The bands' response, dB at each matchBands() band.
std::vector<double> layoutResponse(const std::vector<MatchEqBand>& bands, double rate) {
    const auto& at = matchBands();
    std::vector<double> out(at.size(), 0.0);
    for (const MatchEqBand& b : bands) {
        fx::ParametricEq one;
        one.set(rate, {toEqBand(b)}, 0);
        for (size_t i = 0; i < at.size(); ++i) out[i] += one.responseDb(at[i]);
    }
    return out;
}

// The RMS (and the largest) of a difference once its mean is taken out, over the bands the rate reaches.
std::pair<double, double> shapeOf(const std::vector<double>& d, double rate) {
    const auto& at = matchBands();
    double mean = 0;
    int n = 0;
    for (size_t i = 0; i < d.size(); ++i)
        if (bandHeard(at[i], rate)) mean += d[i], ++n;
    if (n == 0) return {0, 0};
    mean /= n;
    double acc = 0, worst = 0;
    for (size_t i = 0; i < d.size(); ++i)
        if (bandHeard(at[i], rate)) acc += (d[i] - mean) * (d[i] - mean), worst = std::max(worst, std::fabs(d[i] - mean));
    return {std::sqrt(acc / n), worst};
}

// Gauss-Newton on the bands' gains and a level offset (the level is the loudness's to set), damped a little so bands
// the difference does not need stay near 0.
void fitGains(std::vector<MatchEqBand>& bands, const std::vector<double>& d, double rate) {
    const auto& at = matchBands();
    const size_t n = bands.size(), m = at.size();
    for (int iter = 0; iter < 12; ++iter) {
        const std::vector<double> now = layoutResponse(bands, rate);
        std::vector<std::vector<double>> J(n, std::vector<double>(m));
        for (size_t k = 0; k < n; ++k) {
            fx::ParametricEq a, b;
            MatchEqBand up = bands[k];
            up.db += 1;
            a.set(rate, {toEqBand(bands[k])}, 0);
            b.set(rate, {toEqBand(up)}, 0);
            for (size_t i = 0; i < m; ++i) J[k][i] = b.responseDb(at[i]) - a.responseDb(at[i]);
        }
        const size_t u = n + 1;  // the gains and the offset
        std::vector<std::vector<double>> A(u, std::vector<double>(u, 0.0));
        std::vector<double> rhs(u, 0.0);
        for (size_t i = 0; i < m; ++i) {
            if (!bandHeard(at[i], rate)) continue;
            const double r = d[i] - now[i];
            for (size_t x = 0; x < u; ++x) {
                const double jx = x < n ? J[x][i] : 1.0;
                rhs[x] += jx * r;
                for (size_t y = 0; y < u; ++y) A[x][y] += jx * (y < n ? J[y][i] : 1.0);
            }
        }
        for (size_t k = 0; k < n; ++k) A[k][k] += 0.01;
        // (Gaussian elimination with pivoting)
        for (size_t c = 0; c < u; ++c) {
            size_t piv = c;
            for (size_t r = c + 1; r < u; ++r)
                if (std::fabs(A[r][c]) > std::fabs(A[piv][c])) piv = r;
            std::swap(A[c], A[piv]);
            std::swap(rhs[c], rhs[piv]);
            if (std::fabs(A[c][c]) < 1e-12) continue;
            for (size_t r = 0; r < u; ++r) {
                if (r == c) continue;
                const double f = A[r][c] / A[c][c];
                for (size_t k = c; k < u; ++k) A[r][k] -= f * A[c][k];
                rhs[r] -= f * rhs[c];
            }
        }
        double moved = 0;
        for (size_t k = 0; k < n; ++k) {
            const double step = std::fabs(A[k][k]) > 1e-12 ? rhs[k] / A[k][k] : 0;
            const double g = std::clamp(bands[k].db + step, -24.0, 24.0);
            moved = std::max(moved, std::fabs(g - bands[k].db));
            bands[k].db = g;
        }
        if (moved < 0.005) break;
    }
}

}  // namespace

const std::vector<double>& matchBands() {
    static const std::vector<double> bands = {25,   31.5, 40,   50,   63,   80,   100,  125,  160,  200,   250,   315,   400,   500,   630,
                                              800,  1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000, 6300, 8000, 10000, 12500, 16000, 20000};
    return bands;
}

std::vector<double> longTermSpectrum(const std::vector<float>& mono, int rate, bool speech) {
    const auto& bands = matchBands();
    std::vector<double> out(bands.size(), -120.0);
    if (mono.empty() || rate <= 0) return out;
    // A sound shorter than a frame is measured in one, padded with silence.
    const size_t frame = std::min<size_t>(kLongFft, std::max<size_t>(1024, size_t(1) << size_t(std::floor(std::log2(double(mono.size()))))));
    const size_t hop = frame / 2;
    std::vector<double> window(frame);
    for (size_t i = 0; i < frame; ++i) window[i] = 0.5 - 0.5 * std::cos(2 * M_PI * double(i) / double(frame));
    std::vector<std::pair<int, int>> bins(bands.size());
    for (size_t b = 0; b < bands.size(); ++b) {
        const double lo = bands[b] / std::pow(2.0, 1.0 / 6), hi = bands[b] * std::pow(2.0, 1.0 / 6);
        int i0 = std::max(1, int(std::ceil(lo * double(frame) / rate))), i1 = std::min(int(frame / 2), int(std::floor(hi * double(frame) / rate)));
        if (i1 < i0) i0 = i1 = std::clamp(int(std::lround(bands[b] * double(frame) / rate)), 1, int(frame / 2));  // (the nearest bin)
        bins[b] = {i0, i1};
    }
    std::vector<std::vector<double>> frames;
    std::vector<double> energy;
    std::vector<std::complex<double>> buf(frame);
    for (size_t start = 0; start < mono.size(); start += hop) {
        for (size_t i = 0; i < frame; ++i) buf[i] = start + i < mono.size() ? mono[start + i] * window[i] : 0.0;
        fft(buf);
        std::vector<double> power(bands.size(), 0.0);
        double total = 0;
        for (size_t b = 0; b < bands.size(); ++b) {
            for (int i = bins[b].first; i <= bins[b].second; ++i) power[b] += std::norm(buf[size_t(i)]);
            if (bandHeard(bands[b], rate)) total += power[b];
        }
        frames.push_back(std::move(power));
        energy.push_back(total);
        if (start + frame >= mono.size()) break;
    }
    // Which frames count: the louder 40 % (speech), or all within 50 dB of the loudest (the sound, not the silence
    // around it).
    const double loudest = *std::max_element(energy.begin(), energy.end());
    if (!(loudest > 0)) return out;
    double threshold = loudest * 1e-5;
    if (speech) {
        std::vector<double> sorted = energy;
        std::sort(sorted.begin(), sorted.end());
        threshold = std::max(threshold, sorted[size_t(double(sorted.size()) * 0.6)]);
    }
    std::vector<double> sum(bands.size(), 0.0);
    int used = 0;
    for (size_t f = 0; f < frames.size(); ++f) {
        if (energy[f] < threshold) continue;
        for (size_t b = 0; b < bands.size(); ++b) sum[b] += frames[f][b] / double(bins[b].second - bins[b].first + 1);
        ++used;
    }
    for (size_t b = 0; b < bands.size(); ++b)
        if (bandHeard(bands[b], rate) && used > 0) out[b] = 10 * std::log10(std::max(1e-20, sum[b] / used));
    return out;
}

MatchEq fitMatchEq(const std::vector<double>& target, const std::vector<double>& reference, double rate, int maxBands) {
    MatchEq eq;
    const auto& at = matchBands();
    if (target.size() != at.size() || reference.size() != at.size()) return eq;
    std::vector<double> d(at.size(), 0.0);
    for (size_t i = 0; i < at.size(); ++i) d[i] = bandHeard(at[i], rate) ? std::clamp(reference[i] - target[i], -40.0, 40.0) : 0.0;
    eq.beforeDb = shapeOf(d, rate).first;
    // The shelves' corners are tried at a few frequencies each (a shelf lifts or cuts all beyond its corner, so the corner
    // the difference turns at fits where bells would only wave about it); the closest fit is kept.
    auto residual = [&](const std::vector<MatchEqBand>& bands) {
        const std::vector<double> made = layoutResponse(bands, rate);
        std::vector<double> rest(at.size());
        for (size_t i = 0; i < at.size(); ++i) rest[i] = d[i] - made[i];
        return shapeOf(rest, rate).first;
    };
    std::vector<MatchEqBand> bands;
    double closest = 1e9;
    for (double lowHz : {40.0, 63.0, 100.0, 160.0, 250.0})
        for (double highShare : {1.0, 0.63, 0.4, 0.25}) {
            std::vector<MatchEqBand> tried = matchLayout(maxBands, rate);
            tried.front().hz = lowHz;
            tried.back().hz *= highShare;
            fitGains(tried, d, rate);
            if (const double r = residual(tried); r < closest) closest = r, bands = tried;
        }
    // Bands that would hardly move are left out (fewer to edit), and the rest fitted again without them, until none is.
    for (int round = 0; round < 4; ++round) {
        const size_t had = bands.size();
        std::erase_if(bands, [](const MatchEqBand& b) { return std::fabs(b.db) < 0.25; });
        if (bands.size() == had) break;
        fitGains(bands, d, rate);
    }
    eq.bands = bands;
    const std::vector<double> made = layoutResponse(bands, rate);
    std::vector<double> rest(at.size());
    for (size_t i = 0; i < at.size(); ++i) rest[i] = d[i] - made[i];
    std::tie(eq.afterDb, eq.worstDb) = shapeOf(rest, rate);
    return eq;
}

void applyMatchEqTo(std::vector<float>& mono, const MatchEq& eq, double rate) {
    fx::ParametricEq e;
    e.set(rate, eqBandsFor(eq), eq.outputDb);
    std::vector<float> stereo(mono.size() * 2);
    for (size_t i = 0; i < mono.size(); ++i) stereo[i * 2] = stereo[i * 2 + 1] = mono[i];
    for (size_t at = 0; at < mono.size(); at += 4096) e.process(stereo.data() + at * 2, int(std::min<size_t>(4096, mono.size() - at)));
    for (size_t i = 0; i < mono.size(); ++i) mono[i] = stereo[i * 2];
}

MatchEq planMatchEq(const std::vector<float>& reference, const std::vector<float>& target, int rate, const MatchEqOptions& o) {
    MatchEq eq;
    if (o.tone) eq = fitMatchEq(longTermSpectrum(target, rate, o.speech), longTermSpectrum(reference, rate, o.speech), rate, o.maxBands);
    eq.referenceLufs = soundLufs(reference, rate);
    eq.targetLufs = soundLufs(target, rate);
    std::vector<float> now = target;
    if (!eq.bands.empty()) applyMatchEqTo(now, eq, rate);
    const double before = eq.bands.empty() ? eq.targetLufs : soundLufs(now, rate);
    if (o.level && eq.referenceLufs > -60 && before > -60) {
        eq.outputDb = std::clamp(eq.referenceLufs - before, -24.0, 24.0);
        eq.levelSet = true;
    }
    eq.matchedLufs = before + eq.outputDb;
    return eq;
}

Effect matchEqEffect(Project& p, const MatchEq& eq) {
    Effect e = makeEffect(p, "parametric_eq");
    for (const MatchEqBand& b : eq.bands) addEqBand(e, b.type, b.hz, b.db, b.q);
    e.params["output_db"] = Param(eq.outputDb);
    e.strings["match"] = "eq";
    return e;
}

void applyMatchEq(Project& p, Clip& c, const MatchEq& eq) {
    std::erase_if(c.effects, [](const Effect& e) { return e.type == "parametric_eq" && e.s("match") == "eq"; });
    c.effects.insert(c.effects.begin(), matchEqEffect(p, eq));
}

int matchEqToReference(Project& p, Sequence& s, Id reference, const std::vector<Id>& clips, const MatchEqOptions& o,
                       std::vector<std::pair<Id, MatchEq>>* plans, std::string* error, const std::function<void(double)>& progress,
                       const std::atomic<bool>* cancel) {
    const Clip* ref = edit::clipById(s, reference);
    if (!ref) {
        if (error) *error = "No such reference clip";
        return 0;
    }
    std::vector<float> refAudio;
    if (!clipSpeechAudio(p, s, *ref, refAudio, error, kRate)) return 0;
    const double refGain = ref->audio.p("gain_db", ref->duration / 2, 0);
    int n = 0;
    for (size_t i = 0; i < clips.size(); ++i) {
        if (cancel && cancel->load()) break;
        if (progress) progress(double(i) / double(clips.size()));
        if (clips[i] == reference) continue;
        auto loc = edit::locate(s, clips[i]);
        Clip* c = edit::clipById(s, clips[i]);
        if (!loc || loc->track.kind != TrackKind::Audio || !c) continue;
        // (as its source sounds, so matching again does not stack; heard through its own clip volume as the reference is)
        std::vector<float> audio;
        if (!clipSpeechAudio(p, s, *c, audio, error, kRate)) continue;
        MatchEq eq = planMatchEq(refAudio, audio, kRate, o);
        const double own = c->audio.p("gain_db", c->duration / 2, 0);
        if (eq.levelSet) {
            const double was = eq.outputDb;
            eq.outputDb = std::clamp(was + refGain - own, -24.0, 24.0);
            eq.matchedLufs += eq.outputDb - was;
        }
        // (the loudnesses as heard)
        eq.referenceLufs += refGain, eq.targetLufs += own, eq.matchedLufs += own;
        applyMatchEq(p, *c, eq);
        if (plans) plans->push_back({clips[i], eq});
        ++n;
    }
    return n;
}

}  // namespace montage
