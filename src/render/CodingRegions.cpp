// Montage — Regions Coded Finer (see CodingRegions.h).
#include "render/CodingRegions.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <limits>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "core/Effects.h"
#include "media/Faces.h"
#include "render/Compositor.h"
#include "render/EncodeCompare.h"
#include "render/Exporter.h"
#include "render/Processing.h"

namespace montage {

bool encoderTakesRegions(const std::string& c) { return c == "libx264" || c == "libx265" || c == "libvpx-vp9"; }

std::string presetSkipsRegions(const std::string& c, const std::string& preset) {
    QString named = QString::fromStdString(preset).trimmed().toLower();
    // (x264 and x265 also take a preset by its number, as strtol reads it: 0 is ultrafast, 1 superfast)
    {
        const std::string text = named.toStdString();
        char* end = nullptr;
        const long n = text.empty() ? -1 : std::strtol(text.c_str(), &end, 10);
        static const char* const kNames[] = {"ultrafast", "superfast", "veryfast", "faster", "fast", "medium", "slow", "slower", "veryslow", "placebo"};
        if (end && *end == 0 && n >= 0 && n < long(std::size(kNames))) named = QString::fromLatin1(kNames[n]);
    }
    if (c == "libx264" && named == "ultrafast")
        return "H.264 at the ultrafast preset codes no regions finer (it turns adaptive quantisation off): choose superfast or slower";
    if (c == "libx265" && (named == "ultrafast" || named == "superfast"))
        return "HEVC at the " + named.toStdString() + " preset codes no regions finer (it turns adaptive quantisation off): choose veryfast or slower";
    return {};
}

double codingRegionOffset(double strength) { return -0.2 * std::clamp(strength, 0.0, 1.0); }

bool checkCodingRegions(const std::vector<CodingRegion>& regions, std::string* error) {
    std::string why;
    if (regions.size() > kMostCodingRegions) why = "At most " + std::to_string(kMostCodingRegions) + " regions are coded finer";
    for (const CodingRegion& r : regions) {
        if (!why.empty()) break;
        if (r.kind != "box" && r.kind != "mask" && r.kind != "faces") why = "A region coded finer is a box, a clip's masks or faces, not \"" + r.kind + "\"";
        else if (!(r.strength > 0 && r.strength <= 1)) why = "A region's strength is over 0 and at most 1";
        else if (r.kind == "box" && !(r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0 && r.x + r.w <= 1 + 1e-9 && r.y + r.h <= 1 + 1e-9))
            why = "A box coded finer lies within the frame and is not empty";
    }
    if (!why.empty() && error) *error = why;
    return why.empty();
}

namespace {

// Where one eye shown lies in the coded picture (the whole of it without stereo), the sequence's pixels' scale to it,
// and which eye it is (0 the left, 1 the right, -1 a sequence without stereo).
struct EyeArea {
    int left = 0, top = 0, right = 0, bottom = 0;
    double sx = 1, sy = 1;
    int eye = -1;
};

// A rectangle (sequence pixels) placed in an eye's area and clipped to it; false when nothing is left.
bool codedRect(double x0, double y0, double x1, double y1, const EyeArea& a, double qoffset, CodedRegion& out) {
    // (clamped as doubles first: a clip moved far off the frame gives coordinates no int holds)
    auto at = [](double v, int from, int to) { return from + int(std::isnan(v) ? 0.0 : std::clamp(v, 0.0, double(to - from))); };
    out.left = at(std::floor(x0 * a.sx), a.left, a.right), out.right = at(std::ceil(x1 * a.sx), a.left, a.right);
    out.top = at(std::floor(y0 * a.sy), a.top, a.bottom), out.bottom = at(std::ceil(y1 * a.sy), a.top, a.bottom);
    out.qoffset = qoffset;
    return out.right > out.left && out.bottom > out.top;
}

}  // namespace

std::vector<CodedRegion> codedRegionsAt(const Project& p, const Sequence& seq, const std::vector<CodingRegion>& regions, FrameTime f, int W, int H,
                                        const Image* picture, StereoView view) {
    std::vector<std::pair<double, CodedRegion>> found;  // (strength, region)
    if (W <= 0 || H <= 0 || seq.width <= 0 || seq.height <= 0) return {};
    // Each eye shown, as the packing puts it in the picture.
    auto area = [&](int left, int top, int right, int bottom, int eye) {
        return EyeArea{left, top, right, bottom, double(right - left) / seq.width, double(bottom - top) / seq.height, eye};
    };
    std::vector<EyeArea> eyes;
    if (!seq.stereo3d) eyes = {area(0, 0, W, H, -1)};
    else if (view == StereoView::SideBySide || view == StereoView::SideBySideHalf) eyes = {area(0, 0, W / 2, H, 0), area(W / 2, 0, W, H, 1)};
    else if (view == StereoView::TopBottom || view == StereoView::TopBottomHalf) eyes = {area(0, 0, W, H / 2, 0), area(0, H / 2, W, H, 1)};
    else if (view == StereoView::Right) eyes = {area(0, 0, W, H, 1)};
    else if (view == StereoView::Anaglyph || view == StereoView::Difference) eyes = {area(0, 0, W, H, 0), area(0, 0, W, H, 1)};
    else eyes = {area(0, 0, W, H, 0)};
    const EyeArea whole = area(0, 0, W, H, -1);
    std::shared_ptr<const std::vector<FaceBox>> faces;
    bool facesLooked = false;
    for (const CodingRegion& r : regions) {
        const double q = codingRegionOffset(r.strength);
        CodedRegion c;
        if (r.kind == "box") {
            for (size_t k = 0; k < eyes.size(); ++k) {
                const EyeArea& a = eyes[k];
                // (an anaglyph's two eyes are one area: the box once)
                if (k > 0 && a.left == eyes[k - 1].left && a.top == eyes[k - 1].top) continue;
                if (codedRect(r.x * seq.width, r.y * seq.height, (r.x + r.w) * seq.width, (r.y + r.h) * seq.height, a, q, c))
                    found.push_back({r.strength, c});
            }
        } else if (r.kind == "faces") {
            if (!picture || picture->width <= 0 || picture->height <= 0) continue;
            if (!facesLooked) faces = facesInPicture(*picture), facesLooked = true;
            if (!faces) continue;
            for (const FaceBox& b : *faces) {
                // (a tenth larger each way: the hair line and the chin; found in the picture as packed, eyes and all)
                const double mx = 0.1 * b.w, my = 0.1 * b.h;
                if (codedRect((b.x - mx) * seq.width, (b.y - my) * seq.height, (b.x + b.w + mx) * seq.width, (b.y + b.h + my) * seq.height, whole, q, c))
                    found.push_back({r.strength, c});
            }
        } else if (r.kind == "mask") {
            for (const Track& t : seq.videoTracks) {
                if (t.muted) continue;
                for (const Clip& clip : t.clips) {
                    if ((r.clip && clip.id != r.clip) || !clip.enabled || f < clip.start || f >= clip.end()) continue;
                    double cw = 0, ch = 0;
                    if (!clipFrameSize(p, seq, clip, cw, ch) || cw <= 0 || ch <= 0) continue;
                    const FrameTime lt = f - clip.start;
                    // (in a stereoscopic sequence the clip's depth moves it half the eyes' separation each way, as the
                    // compositor moves it: left in the left eye for a positive depth, right in the right)
                    double half = 0;
                    if (seq.stereo3d && !(clip.isGenerator() && clip.generator.type == "adjustment"))
                        for (const Effect* e : liveEffects(seq, clip))
                            if (e->type == "stereo_3d") {
                                half = e->p("depth", lt, 0) / 100.0 * seq.width / 2;
                                break;
                            }
                    for (const Effect& e : clip.effects) {
                        if (!e.enabled || (r.effect && e.id != r.effect)) continue;
                        // (an inverted mask is everything but its shape: no region of its own)
                        if (e.p("mask.invert", lt) > 0.5) continue;
                        const std::vector<std::array<double, 2>> outline = maskOutline(e, lt, int(std::lround(cw)), int(std::lround(ch)));
                        if (outline.empty()) continue;
                        double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
                        bool placed = true;
                        for (const auto& pt : outline) {
                            double X = 0, Y = 0;
                            if (!clipFrameToSequence(p, seq, clip, f, pt[0] / cw, pt[1] / ch, X, Y)) {
                                placed = false;
                                break;
                            }
                            x0 = std::min(x0, X), y0 = std::min(y0, Y), x1 = std::max(x1, X), y1 = std::max(y1, Y);
                        }
                        if (!placed) continue;
                        // (grown by the mask's own expansion and the outer half of its feather, which is centred on
                        // the expanded edge: in the clip's pixels taken as the sequence's)
                        const double grow = std::max(0.0, e.p("mask.expansion", lt) + std::max(0.0, e.p("mask.feather", lt, 20)) / 2);
                        for (const EyeArea& a : eyes) {
                            const double dx = a.eye < 0 ? 0 : a.eye ? half : -half;
                            if (codedRect(x0 - grow + dx, y0 - grow, x1 + grow + dx, y1 + grow, a, q, c)) found.push_back({r.strength, c});
                        }
                    }
                }
            }
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<CodedRegion> out;
    for (auto& [s, c] : found) out.push_back(c);
    return out;
}

std::string codingRegionsToJson(const std::vector<CodingRegion>& regions) {
    QJsonArray a;
    for (const CodingRegion& r : regions) {
        QJsonObject o{{"kind", QString::fromStdString(r.kind)}, {"strength", r.strength}};
        if (r.kind == "box") o["x"] = r.x, o["y"] = r.y, o["w"] = r.w, o["h"] = r.h;
        if (r.kind == "mask") {
            if (r.clip) o["clip"] = double(r.clip);
            if (r.effect) o["effect"] = double(r.effect);
        }
        a.append(o);
    }
    return QJsonDocument(a).toJson(QJsonDocument::Compact).toStdString();
}

bool codingRegionsFromJson(const std::string& json, std::vector<CodingRegion>& out, std::string* error) {
    out.clear();
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(QByteArray::fromStdString(json), &pe);
    if (pe.error != QJsonParseError::NoError || !d.isArray()) {
        if (error) *error = "Regions coded finer are a list of boxes, masks and faces";
        return false;
    }
    if (d.array().size() > qsizetype(kMostCodingRegions)) {
        if (error) *error = "At most " + std::to_string(kMostCodingRegions) + " regions are coded finer";
        return false;
    }
    // (a clip's or an effect's id: a whole number, not negative, that a double holds exactly)
    auto idOf = [&](const QJsonObject& o, const char* key, Id& to) {
        const double v = o.value(key).toDouble(0);
        if (!(v >= 0 && v <= 9007199254740992.0 && v == std::floor(v))) return false;
        to = Id(v);
        return true;
    };
    for (const QJsonValue& v : d.array()) {
        if (!v.isObject()) {
            if (error) *error = "Each region coded finer is an object";
            return false;
        }
        const QJsonObject o = v.toObject();
        CodingRegion r;
        r.kind = o.value("kind").toString("box").toStdString();
        r.strength = o.value("strength").toDouble(0.5);
        r.x = o.value("x").toDouble(0), r.y = o.value("y").toDouble(0), r.w = o.value("w").toDouble(1), r.h = o.value("h").toDouble(1);
        if (!idOf(o, "clip", r.clip) || !idOf(o, "effect", r.effect)) {
            if (error) *error = "A region's clip and effect are the ids of a clip and of one of its effects";
            return false;
        }
        out.push_back(r);
    }
    return checkCodingRegions(out, error);
}

std::string RegionReport::summary() const {
    char buf[600];
    std::snprintf(buf, sizeof buf,
                  "Regions coded finer: %.1f %% of the picture over %lld frames. Inside them, PSNR %.2f dB (%.2f without them); outside, %.2f dB "
                  "(%.2f without). %lld bytes (%lld without).",
                  insideShare * 100, (long long)framesWithRegions, psnrInside, psnrInsideWithout, psnrOutside, psnrOutsideWithout, (long long)bytes,
                  (long long)bytesWithout);
    std::string s = buf;
    if (vmaf >= 0 && vmafWithout >= 0) {
        std::snprintf(buf, sizeof buf, " VMAF %.2f (%.2f without).", vmaf, vmafWithout);
        s += buf;
    }
    return s;
}

bool regionPsnr(const std::string& reference, const std::string& coded, const std::vector<std::vector<CodedRegion>>& given, double& inside,
                double& outside, double* insideShare, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    CompareOptions o;
    std::string why;
    PictureSource ref = openPictureFile(reference, nullptr, o, &why);
    if (!ref) return fail(why.empty() ? "Cannot read " + reference : why);
    QualityPicture a;
    if (!ref(a)) return fail(reference + " has no pictures");
    PictureSource enc = openPictureFile(coded, &a, o, &why);
    if (!enc) return fail(why.empty() ? "Cannot read " + coded : why);
    double seIn = 0, seOut = 0;
    int64_t nIn = 0, nOut = 0;
    QualityPicture b;
    size_t k = 0;
    std::vector<uint8_t> in;
    for (bool more = true; more; ++k, more = ref(a)) {
        if (!enc(b)) return fail(coded + " has fewer pictures than " + reference);
        if (!a.sameLayout(b) || a.rgb) return fail("The two files' pictures are not alike");
        const int W = a.width, H = a.height;
        in.assign(size_t(W) * size_t(H), 0);
        if (k < given.size())
            for (const CodedRegion& r : given[k])
                for (int y = std::max(0, r.top); y < std::min(H, r.bottom); ++y)
                    std::fill(in.begin() + y * W + std::max(0, r.left), in.begin() + y * W + std::min(W, r.right), uint8_t(1));
        for (size_t i = 0; i < in.size(); ++i) {
            const double e = double(a.plane[0][i]) - double(b.plane[0][i]);
            if (in[i]) seIn += e * e, ++nIn;
            else seOut += e * e, ++nOut;
        }
    }
    const double peak = double(a.peak());
    auto psnr = [&](double se, int64_t n) { return n == 0 ? 0.0 : se <= 0 ? 100.0 : 10 * std::log10(peak * peak / (se / double(n))); };
    inside = psnr(seIn, nIn), outside = psnr(seOut, nOut);
    if (insideShare) *insideShare = nIn + nOut > 0 ? double(nIn) / double(nIn + nOut) : 0;
    return true;
}

bool regionCodingReport(const Project& p, const Sequence& seq, const ExportSettings& s, const std::vector<std::vector<CodedRegion>>& given,
                        RegionReport& out, const std::atomic<bool>* cancel, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    out = RegionReport{};
    const QFileInfo fi(QString::fromStdString(s.path));
    const std::string without = fi.dir().filePath(fi.completeBaseName() + ".without-regions." + fi.suffix()).toStdString();
    const std::string reference = fi.dir().filePath(fi.completeBaseName() + ".regions-reference.mkv").toStdString();
    struct Remove {
        std::vector<std::string> paths;
        ~Remove() {
            for (const std::string& f : paths) QFile::remove(QString::fromStdString(f));
        }
    } remove{{without, reference}};
    ExportSettings plain = s;
    plain.path = without;
    plain.regions.clear();
    if (s.videoCodec == "libvpx-vp9") {
        // (VP9 with regions codes in its real-time mode: the export without them in the same mode, given a region
        // that never lies anywhere, the mask of a clip there is none of)
        CodingRegion none;
        none.kind = "mask", none.clip = std::numeric_limits<Id>::max();
        plain.regions = {none};
    }
    plain.regionsGiven = {};
    plain.credentialCertificate.clear(), plain.credentialKey.clear();
    plain.loudnessReport = false;
    std::string why;
    if (!exportSequence(p, seq, plain, {}, cancel, &why)) return fail(why.empty() ? "Cannot make the export without its regions" : why);
    // (the picture both were coded from, losslessly: the same size, eyes, sampling, depth and colour. A chosen size is
    // each eye's, and the eyes packed as the export packs them.)
    ExportSettings ref;
    ref.path = reference;
    ref.videoCodec = "ffv1";
    ref.audioCodec = "none";
    ref.width = s.width, ref.height = s.height, ref.stereo = s.stereo;
    ref.in = s.in, ref.out = s.out;
    ref.colorSpace = s.colorSpace, ref.toneMapping = s.toneMapping;
    ref.useProxies = s.useProxies;
    ref.pixFmt = s.pixFmt;
    ref.chapters = false, ref.embedCaptions = false;
    ref.burnIn = s.burnIn, ref.burnInCaptions = s.burnInCaptions, ref.captionTrack = s.captionTrack;
    // (graded for the same trim target, with motion blur as the export has it, drawn where it was)
    ref.trimTarget = s.trimTarget, ref.motionBlur = s.motionBlur, ref.gpu = s.gpu;
    if (ref.pixFmt.empty()) {
        // (the coded file's own sampling and depth: an HDR export is 10-bit when no format is asked)
        CompareOptions o;
        PictureSource src = openPictureFile(s.path, nullptr, o, &why);
        QualityPicture q;
        if (!src || !src(q)) return fail("Cannot read " + s.path + " back");
        ref.pixFmt = q.bits > 8 ? (q.log2ChromaH ? "yuv420p10le" : q.log2ChromaW ? "yuv422p10le" : "yuv444p10le")
                                : (q.log2ChromaH ? "yuv420p" : q.log2ChromaW ? "yuv422p" : "yuv444p");
    }
    if (!exportSequence(p, seq, ref, {}, cancel, &why)) return fail(why.empty() ? "Cannot make the reference picture" : why);
    if (!regionPsnr(reference, s.path, given, out.psnrInside, out.psnrOutside, &out.insideShare, &why)) return fail(why);
    if (!regionPsnr(reference, without, given, out.psnrInsideWithout, out.psnrOutsideWithout, nullptr, &why)) return fail(why);
    out.bytes = QFileInfo(QString::fromStdString(s.path)).size();
    out.bytesWithout = QFileInfo(QString::fromStdString(without)).size();
    for (const auto& g : given) out.framesWithRegions += g.empty() ? 0 : 1;
    if (vmafAvailable()) {
        CompareOptions o;
        o.metrics = MetricVmaf;
        const EncodeComparison a = compareEncodeFiles(reference, s.path, o, {}, cancel);
        const EncodeComparison b = compareEncodeFiles(reference, without, o, {}, cancel);
        if (a.ok && a.vmafScored) out.vmaf = a.mean.vmaf;
        if (b.ok && b.vmafScored) out.vmafWithout = b.mean.vmaf;
    }
    return true;
}

}  // namespace montage
