// Montage — pictures made into what a VMAF model that declares a conversion target was trained on (render/EncodeCompare.h,
// VmafTarget), as libvmaf's own conversion makes them from the model's `conversion_target`: the colour (for the HDR v1
// models PQ, BT.2020 primaries, ICtCp, limited range), the sampling (4:2:0) and bit depth (16), and the picture scaled
// so its shorter side is the model's display resolution (1080 or 2160). libvmaf converts through zimg, which libvmaf
// 3.2.1 (the release Montage builds) does not have; this is the same chain written here, from the published formulas:
//  - the source's chroma brought to every pixel by a bilinear filter at its siting (zimg's chroma filter as libvmaf
//    pins it);
//  - its code values to light (nitsOfSignal: PQ as coded, HLG on a 1000-nit display by BT.2100's OOTF, SDR by
//    BT.1886 with white at 100 cd/m², as zimg's display-referred defaults), in BT.2020 primaries;
//  - to the target colour: ICtCp by BT.2100 (LMS through PQ), or R′G′B′ in PQ (or BT.1886) and a Y′CbCr matrix;
//  - scaled to the display size by the filters libvmaf's policy picks: bicubic (B = C = 1/3, zimg's default) to
//    enlarge, Lanczos (three lobes) to reduce;
//  - the chroma made 4:2:0 by a bilinear filter, sited with the left luma sample (MPEG-2's, zimg's default);
//  - quantised to the target's range and bit depth.
// zimg's own rounding, its edge handling and the order it chooses for scaling and colour differ in small ways (scores
// within a few hundredths here; test_render's hdrQualityScore compares the two).
#include "EncodeCompare.h"

#include <algorithm>
#include <cmath>
#include <thread>

#include <QJsonDocument>
#include <QJsonObject>

#include "ColorSpace.h"

namespace montage {

namespace {

constexpr double kPi = 3.14159265358979323846;

double pqOf(double nits) {  // cd/m² -> PQ signal
    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32,
                 c3 = 2392.0 / 4096 * 32;
    const double y = std::pow(std::max(0.0, nits) / 10000, m1);
    return std::pow((c1 + c2 * y) / (1 + c3 * y), m2);
}

// A resampling filter, by the distance from the output sample (in input samples, before any widening).
enum class Filter { Bilinear, Bicubic, Lanczos };
double filterSupport(Filter f) { return f == Filter::Bilinear ? 1 : f == Filter::Bicubic ? 2 : 3; }
double filterWeight(Filter f, double t) {
    t = std::abs(t);
    switch (f) {
    case Filter::Bilinear: return std::max(0.0, 1 - t);
    case Filter::Bicubic: {
        // Mitchell–Netravali with B = C = 1/3.
        const double B = 1.0 / 3, C = 1.0 / 3;
        if (t < 1) return ((12 - 9 * B - 6 * C) * t * t * t + (-18 + 12 * B + 6 * C) * t * t + (6 - 2 * B)) / 6;
        if (t < 2) return ((-B - 6 * C) * t * t * t + (6 * B + 30 * C) * t * t + (-12 * B - 48 * C) * t + (8 * B + 24 * C)) / 6;
        return 0;
    }
    case Filter::Lanczos: {
        if (t < 1e-12) return 1;
        if (t >= 3) return 0;
        const double a = kPi * t;
        return 3 * std::sin(a) * std::sin(a / 3) / (a * a);
    }
    }
    return 0;
}

// The taps for each of `out` samples from `in`: output sample j at input position (j + 0.5) * in / out - 0.5 + shift,
// the filter widened by the ratio when reducing; positions past an edge taken from the edge sample.
struct Taps {
    std::vector<int> first;
    std::vector<int> count;
    std::vector<float> weights;  // count[j] each, from first[j]
    int widest = 0;
};
Taps makeTaps(int in, int out, double shift, Filter f) {
    Taps t;
    const double ratio = double(out) / in, widen = ratio < 1 ? 1 / ratio : 1;
    const double support = filterSupport(f) * widen;
    t.widest = int(std::ceil(support)) * 2 + 1;
    t.first.resize(size_t(out));
    t.count.resize(size_t(out));
    t.weights.assign(size_t(out) * size_t(t.widest), 0.f);
    for (int j = 0; j < out; ++j) {
        const double at = (j + 0.5) / ratio - 0.5 + shift;
        const int lo = int(std::floor(at - support)) + 1, hi = int(std::floor(at + support));
        std::vector<double> w;
        double sum = 0;
        for (int i = lo; i <= hi; ++i) {
            const double v = filterWeight(f, (i - at) / widen);
            w.push_back(v);
            sum += v;
        }
        t.first[size_t(j)] = lo;
        t.count[size_t(j)] = int(w.size());
        for (size_t k = 0; k < w.size() && int(k) < t.widest; ++k) t.weights[size_t(j) * size_t(t.widest) + k] = float(w[k] / (sum != 0 ? sum : 1));
    }
    return t;
}

// One plane (w x h floats) resampled to ow x oh, rows first.
std::vector<float> resamplePlane(const std::vector<float>& src, int w, int h, int ow, int oh, double shiftX, double shiftY, Filter f) {
    std::vector<float> mid(size_t(ow) * size_t(h));
    if (ow == w && shiftX == 0) mid = src;
    else {
        const Taps tx = makeTaps(w, ow, shiftX, f);
        for (int y = 0; y < h; ++y) {
            const float* row = &src[size_t(y) * size_t(w)];
            for (int x = 0; x < ow; ++x) {
                double v = 0;
                const float* wt = &tx.weights[size_t(x) * size_t(tx.widest)];
                for (int k = 0; k < tx.count[size_t(x)]; ++k) v += double(wt[k]) * row[std::clamp(tx.first[size_t(x)] + k, 0, w - 1)];
                mid[size_t(y) * size_t(ow) + size_t(x)] = float(v);
            }
        }
    }
    if (oh == h && shiftY == 0) return mid;
    std::vector<float> out(size_t(ow) * size_t(oh));
    const Taps ty = makeTaps(h, oh, shiftY, f);
    for (int y = 0; y < oh; ++y) {
        const float* wt = &ty.weights[size_t(y) * size_t(ty.widest)];
        float* dst = &out[size_t(y) * size_t(ow)];
        std::fill(dst, dst + ow, 0.f);
        for (int k = 0; k < ty.count[size_t(y)]; ++k) {
            const float* row = &mid[size_t(std::clamp(ty.first[size_t(y)] + k, 0, h - 1)) * size_t(ow)];
            const float weight = wt[k];
            for (int x = 0; x < ow; ++x) dst[x] += weight * row[x];
        }
    }
    return out;
}

// Rows [0, n) split across the computer's cores.
template <class Fn> void forRows(int n, Fn&& fn) {
    const int threads = std::clamp(int(std::thread::hardware_concurrency()), 1, 16);
    if (threads == 1 || n < 64) {
        fn(0, n);
        return;
    }
    std::vector<std::thread> pool;
    const int step = (n + threads - 1) / threads;
    for (int a = 0; a < n; a += step) pool.emplace_back([&, a] { fn(a, std::min(n, a + step)); });
    for (std::thread& t : pool) t.join();
}

}  // namespace

bool vmafTargetFromJson(const std::string& json, VmafTarget& t) {
    t = VmafTarget{};
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    const QJsonObject ct = doc.object().value(QStringLiteral("model_dict")).toObject().value(QStringLiteral("conversion_target")).toObject();
    if (ct.isEmpty()) return false;
    const QJsonObject cs = ct.value(QStringLiteral("colorspace")).toObject();
    t.enabled = true;
    t.fullRange = cs.value(QStringLiteral("range")).toString() == QLatin1String("full");
    t.primaries = cs.value(QStringLiteral("primaries")).toString(QStringLiteral("bt2020")).toStdString();
    const QString trc = cs.value(QStringLiteral("trc")).toString(QStringLiteral("smpte2084"));
    t.transfer = trc == QLatin1String("smpte2084") || trc == QLatin1String("pq") ? "pq" : "bt1886";
    t.matrix = cs.value(QStringLiteral("matrix")).toString(QStringLiteral("ictcp")).toStdString();
    const QString fmt = ct.value(QStringLiteral("pixel_format")).toString(QStringLiteral("420"));
    t.log2ChromaW = fmt == QLatin1String("444") ? 0 : 1;
    t.log2ChromaH = fmt == QLatin1String("420") ? 1 : 0;
    t.bits = std::clamp(ct.value(QStringLiteral("bit_depth")).toInt(16), 8, 16);
    t.display = std::max(0, ct.value(QStringLiteral("resolution")).toObject().value(QStringLiteral("display")).toInt(0));
    return true;
}

bool vmafDisplaySize(int w, int h, int display, int& ow, int& oh) {
    ow = w, oh = h;
    if (display <= 0 || w <= 0 || h <= 0) return true;
    const bool portrait = h > w;
    const int shortSide = portrait ? w : h, longSide = portrait ? h : w;
    if (shortSide == display) return true;
    // (the long side at the picture's proportions, rounded to the nearest even number, as libvmaf's policy has it;
    // wider than 4:1 is refused there too)
    const long long scaled = (static_cast<long long>(longSide) * display + shortSide) / (2LL * shortSide) * 2;
    if (scaled > 4LL * display) return false;
    ow = portrait ? display : int(scaled);
    oh = portrait ? int(scaled) : display;
    return true;
}

QualityPicture vmafConvertPicture(const QualityPicture& p, const VmafTarget& t, int outW, int outH) {
    const int w = p.width, h = p.height;
    // 1. Every pixel's R′G′B′, its chroma brought to the luma's sites by a bilinear filter.
    std::vector<float> cb, cr;
    if (!p.rgb) {
        const int cw = p.planeWidth(1), ch = p.planeHeight(1);
        std::vector<float> b(size_t(cw) * size_t(ch)), r(b.size());
        for (size_t i = 0; i < b.size(); ++i) b[i] = p.plane[1][i], r[i] = p.plane[2][i];
        // (chroma sited with the left luma sample sits a quarter of a chroma sample right of where centred chroma
        // would; vertically 4:2:0 chroma sits between its rows unless tagged top)
        const bool topSited = p.chromaLoc == 3 || p.chromaLoc == 4;
        // (luma x is at chroma (x + 0.5) / 2 - 0.5 + shift: left siting puts it at x / 2)
        const double sx = p.log2ChromaW && p.chromaLeft ? 0.25 : 0;
        const double sy = p.log2ChromaH && topSited ? 0.25 : 0;
        cb = resamplePlane(b, cw, ch, w, h, sx, sy, Filter::Bilinear);
        cr = resamplePlane(r, cw, ch, w, h, sx, sy, Filter::Bilinear);
    }
    // 2-3. Light, then the target's colour, at the source's size.
    std::vector<float> plane[3];
    for (auto& v : plane) v.resize(size_t(w) * size_t(h));
    static double m709[9], mP3[9];
    static const bool init = [] {
        primariesMatrix(Primaries::Bt2020, Primaries::Bt709, m709);
        primariesMatrix(Primaries::Bt2020, Primaries::P3D65, mP3);
        return true;
    }();
    (void)init;
    const double scale = double(1 << (p.bits - 8)), peak = p.peak();
    const double kr = p.kr, kb = p.kb, kg = 1 - kr - kb;
    const bool ictcp = t.matrix == "ictcp";
    const double okr = t.matrix == "bt709" ? 0.2126 : 0.2627, okb = t.matrix == "bt709" ? 0.0722 : 0.0593;
    forRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * size_t(w) + size_t(x);
                double rgb[3];
                if (p.rgb) {
                    rgb[0] = p.plane[2][i] / peak, rgb[1] = p.plane[0][i] / peak, rgb[2] = p.plane[1][i] / peak;
                } else {
                    double Y = p.plane[0][i], Cb = cb[i], Cr = cr[i];
                    if (p.fullRange) {
                        Y /= peak, Cb = (Cb - 128 * scale) / peak, Cr = (Cr - 128 * scale) / peak;
                    } else {
                        Y = (Y - 16 * scale) / (219 * scale), Cb = (Cb - 128 * scale) / (224 * scale), Cr = (Cr - 128 * scale) / (224 * scale);
                    }
                    rgb[0] = Y + 2 * (1 - kr) * Cr;
                    rgb[2] = Y + 2 * (1 - kb) * Cb;
                    rgb[1] = (Y - kr * rgb[0] - kb * rgb[2]) / kg;
                }
                double nits[3], out[3];
                nitsOfSignal(p, rgb, nits);
                if (ictcp) {
                    ictcpFromNits(nits, out);
                } else {
                    double lin[3] = {nits[0], nits[1], nits[2]};
                    if (t.primaries != "bt2020") {
                        const double* m = t.primaries == "p3" ? mP3 : m709;
                        for (int r = 0; r < 3; ++r) lin[r] = m[r * 3] * nits[0] + m[r * 3 + 1] * nits[1] + m[r * 3 + 2] * nits[2];
                    }
                    double sig[3];
                    for (int c = 0; c < 3; ++c)
                        sig[c] = t.transfer == "pq" ? pqOf(lin[c]) : std::pow(std::clamp(lin[c] / 100, 0.0, 1.0), 1 / 2.4);
                    out[0] = okr * sig[0] + (1 - okr - okb) * sig[1] + okb * sig[2];
                    out[1] = (sig[2] - out[0]) / (2 * (1 - okb));
                    out[2] = (sig[0] - out[0]) / (2 * (1 - okr));
                }
                for (int c = 0; c < 3; ++c) plane[c][i] = float(out[c]);
            }
    });
    // 4. Scaled to the display size: bicubic to enlarge, Lanczos to reduce.
    if (outW != w || outH != h) {
        const Filter f = int64_t(w) * h < int64_t(outW) * outH ? Filter::Bicubic : Filter::Lanczos;
        for (auto& v : plane) v = resamplePlane(v, w, h, outW, outH, 0, 0, f);
    }
    // 5. The chroma at the target's sampling, sited with the left luma sample.
    QualityPicture o;
    o.width = outW, o.height = outH, o.bits = t.bits, o.log2ChromaW = t.log2ChromaW, o.log2ChromaH = t.log2ChromaH;
    o.fullRange = t.fullRange, o.chromaLeft = true, o.chromaLoc = 1;
    o.transfer = t.transfer, o.primaries = t.primaries;
    o.kr = okr, o.kb = okb;
    o.frameRate = p.frameRate, o.time = p.time, o.clockMayJump = p.clockMayJump, o.damaged = p.damaged;
    const int ocw = o.planeWidth(1), och = o.planeHeight(1);
    for (int c = 1; c < 3; ++c)
        if (ocw != outW || och != outH)
            plane[c] = resamplePlane(plane[c], outW, outH, ocw, och, t.log2ChromaW ? -0.5 : 0, 0, Filter::Bilinear);
    // 6. Quantised.
    const double oscale = double(1 << (o.bits - 8)), opeak = o.peak();
    for (int c = 0; c < 3; ++c) {
        o.plane[c].resize(plane[c].size());
        for (size_t i = 0; i < plane[c].size(); ++i) {
            const double v = plane[c][i];
            const double code = o.fullRange ? (c ? v * opeak + 128 * oscale : v * opeak) : (c ? (128 + 224 * v) * oscale : (16 + 219 * v) * oscale);
            o.plane[c][i] = uint16_t(std::clamp(std::lround(code), 0L, long(opeak)));
        }
    }
    return o;
}

}  // namespace montage
