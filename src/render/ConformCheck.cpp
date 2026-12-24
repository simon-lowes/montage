#include "ConformCheck.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sys/stat.h>
#include <tuple>

#include "Compositor.h"
#include "core/ClipAnimation.h"
#include "core/EditOps.h"
#include "core/Numbers.h"
#include "media/Tracking.h"

namespace montage {

const char* conformVerdictName(ConformVerdict v) {
    switch (v) {
        case ConformVerdict::Matches: return "Matches";
        case ConformVerdict::Reframed: return "Reframed";
        case ConformVerdict::Slipped: return "Slipped";
        case ConformVerdict::OtherTake: return "Other take";
        case ConformVerdict::Missing: return "Missing";
        case ConformVerdict::NoMatch: break;
    }
    return "No match";
}

namespace {

// x' = a x + b y + c, y' = d x + e y + f.
struct Affine {
    double a = 1, b = 0, c = 0, d = 0, e = 1, f = 0;
    Point2 apply(Point2 p) const { return {a * p.x + b * p.y + c, d * p.x + e * p.y + f}; }
    Affine then(const Affine& o) const {  // o after this
        return {o.a * a + o.b * d, o.a * b + o.b * e, o.a * c + o.b * f + o.c, o.d * a + o.e * d, o.d * b + o.e * e, o.d * c + o.e * f + o.f};
    }
    Affine inverse() const {
        const double det = a * e - b * d;
        if (std::fabs(det) < 1e-12) return {};
        const double ia = e / det, ib = -b / det, id = -d / det, ie = a / det;
        return {ia, ib, -(ia * c + ib * f), id, ie, -(id * c + ie * f)};
    }
};

Affine fromSimilarity(const Similarity& s) {
    const double c = s.scale * std::cos(s.angle), n = s.scale * std::sin(s.angle);
    return {c, -n, s.tx, n, c, s.ty};
}

// A picture as the check sees it: grey, each picture's levels set to the same mean and contrast where it counts, so a
// grade or a different gamma does not tell two pictures apart.
struct Picture {
    GrayImage g;
    std::vector<uint8_t> valid;  // 1 where it shows the shot (inside a warped picture, outside the mask)
    mutable std::vector<Point2> corners;  // a reference's features to follow, outside the mask (found once)
    mutable bool cornersFound = false;
};

void normalise(Picture& p, const std::vector<uint8_t>* mask) {
    double sum = 0, sq = 0;
    size_t n = 0;
    for (size_t i = 0; i < p.g.px.size(); ++i)
        if (p.valid[i] && !(mask && (*mask)[i])) sum += p.g.px[i], sq += double(p.g.px[i]) * p.g.px[i], ++n;
    if (n < 16) return;
    const double mean = sum / double(n), sd = std::sqrt(std::max(1e-12, sq / double(n) - mean * mean));
    for (float& v : p.g.px) v = float(0.5 + (v - mean) / sd * 0.15);
}

GrayImage grey(const Image& img) {
    GrayImage g;
    g.width = img.width;
    g.height = img.height;
    g.px.resize(size_t(img.width) * size_t(img.height));
    for (size_t i = 0; i < g.px.size(); ++i) {
        const float* q = &img.px[i * 4];
        g.px[i] = 0.2126f * q[0] + 0.7152f * q[1] + 0.0722f * q[2];
    }
    return g;
}

// What a clip's Transform crops off its picture, as fractions of each side.
struct Crop {
    double left = 0, right = 0, top = 0, bottom = 0;
};

// `src` drawn into a w x h frame through `toFrame` (src pixel -> frame pixel), less what `crop` takes off.
Picture warp(const GrayImage& src, const Affine& toFrame, int w, int h, const Crop& crop = {}) {
    Picture out;
    out.g.width = w;
    out.g.height = h;
    out.g.px.assign(size_t(w) * size_t(h), 0.0f);
    out.valid.assign(out.g.px.size(), 0);
    const Affine back = toFrame.inverse();
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const Point2 q = back.apply({x + 0.5, y + 0.5});
            if (q.x < crop.left * src.width || q.y < crop.top * src.height || q.x > (1 - crop.right) * src.width ||
                q.y > (1 - crop.bottom) * src.height)
                continue;
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            out.g.px[i] = src.sample(q.x - 0.5, q.y - 0.5);
            out.valid[i] = 1;
        }
    return out;
}

// Normalised cross-correlation of two frames where both show picture and the mask leaves it; 0 when they overlap on
// less than a third of the frame.
double likeness(const Picture& a, const Picture& b, const std::vector<uint8_t>& mask) {
    double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
    size_t n = 0;
    for (size_t i = 0; i < a.g.px.size(); ++i) {
        if (!a.valid[i] || !b.valid[i] || mask[i]) continue;
        const double x = a.g.px[i], y = b.g.px[i];
        sa += x, sb += y, saa += x * x, sbb += y * y, sab += x * y, ++n;
    }
    if (n < a.g.px.size() / 3 || n < 16) return 0;
    const double cov = sab - sa * sb / double(n), va = saa - sa * sa / double(n), vb = sbb - sb * sb / double(n);
    if (va <= 1e-12 || vb <= 1e-12) return 0;
    return std::max(0.0, cov / std::sqrt(va * vb));
}

struct Checker {
    const Project& p;
    const Sequence& seq;
    const MediaItem& ref;
    ConformOptions o;
    int aw = 0, ah = 0;
    double k = 1;  // analysis pixels per sequence pixel
    double fps = 25;
    std::vector<uint8_t> mask;  // 1: a burn-in or other overlay of the reference's own
    std::map<FrameTime, Picture> refCache;
    std::map<std::pair<Id, int64_t>, GrayImage> mediaCache;

    bool refCovers(FrameTime t) const {
        const double sec = double(t - o.referenceStart) / fps;
        return sec >= 0 && sec < ref.duration - 0.5 / fps;
    }
    Picture& reference(FrameTime t) {
        auto it = refCache.find(t);
        if (it != refCache.end()) return it->second;
        Picture pic;
        pic.g = grey(renderMediaFrame(p, ref, double(t - o.referenceStart) / fps, aw, ah));
        pic.valid.assign(pic.g.px.size(), 1);
        normalise(pic, &mask);
        if (refCache.size() > 64) refCache.clear();
        return refCache.emplace(t, std::move(pic)).first->second;
    }

    Crop crop;                  // the shot's (set for each shot)

    // How the clip's media sits in the frame before its own Transform (its Fit), as a factor per axis.
    void fit(const Clip& c, const MediaItem& m, FrameTime lt, double& fx, double& fy) const {
        const double mw = std::max(1, m.width), mh = std::max(1, m.height);
        fx = fy = 1;
        switch (wholeInt(c.motion.p("fit", lt, 0))) {
            case 0: fx = fy = std::min(seq.width / mw, seq.height / mh); break;
            case 1: fx = fy = std::max(seq.width / mw, seq.height / mh); break;
            case 2: fx = seq.width / mw, fy = seq.height / mh; break;
            default: break;
        }
    }
    // The media at sequence frame `src` (source frames, as Clip::sourceIn), uniformly scaled to about the size that
    // fills the analysis frame (how a clip then places it is the placement's business).
    const GrayImage& media(const MediaItem& m, double src) {
        const bool still = m.kind == MediaKind::Image;
        const int64_t frame = still ? 0 : int64_t(std::floor(src + 1e-6));
        const auto key = std::make_pair(m.id, frame);
        auto it = mediaCache.find(key);
        if (it != mediaCache.end()) return it->second;
        const double mw = std::max(1, m.width), mh = std::max(1, m.height);
        const double u = std::max(seq.width / mw, seq.height / mh) * k;
        const int tw = std::max(8, int(std::lround(mw * u))), th = std::max(8, int(std::lround(mh * u)));
        GrayImage g = grey(renderMediaFrame(p, m, still ? 0.0 : std::max(0.0, double(frame) / fps), tw, th));
        if (mediaCache.size() > cacheLimit) mediaCache.clear();
        return mediaCache.emplace(key, std::move(g)).first->second;
    }
    size_t cacheLimit = 160;
    // The clip's Transform at clip-local frame lt as the compositor applies it (render/Compositor.cpp clipGeometry):
    // per-axis scale with its Fit and flips, rotation, position, anchor, and the animation presets on top.
    struct Pose {
        double sx = 1, sy = 1, rotation = 0, posX = 0, posY = 0, anchorX = 0, anchorY = 0;
    };
    Pose pose(const Clip& c, const MediaItem& m, FrameTime lt) const {
        const Effect& mo = c.motion;
        double fx = 1, fy = 1;
        fit(c, m, lt, fx, fy);
        Pose q;
        const double s = mo.p("scale", lt, 100) / 100;
        q.sx = fx * s * mo.p("scale_x", lt, 100) / 100 * (mo.p("flip_h", lt) > 0.5 ? -1 : 1);
        q.sy = fy * s * mo.p("scale_y", lt, 100) / 100 * (mo.p("flip_v", lt) > 0.5 ? -1 : 1);
        q.rotation = mo.p("rotation", lt);
        q.posX = mo.p("pos_x", lt), q.posY = mo.p("pos_y", lt);
        q.anchorX = mo.p("anchor_x", lt), q.anchorY = mo.p("anchor_y", lt);
        if (hasClipAnimation(c)) {
            const AnimationPose a = clipAnimationPose(c, double(lt), fps);
            q.posX += a.dx * seq.width, q.posY += a.dy * seq.height;
            q.sx *= a.scale, q.sy *= a.scale;
            q.rotation += a.rotation;
        }
        return q;
    }
    // Media thumbnail pixels -> analysis frame, under a pose (anchor in media pixels).
    Affine placement(const GrayImage& t, const MediaItem& m, const Pose& q) const {
        const double mw = std::max(1, m.width), mh = std::max(1, m.height);
        // q (thumbnail) -> u (media) -> frame: C + pos + R * diag(sx, sy) * (u - mc - anchor), all times k.
        const double ux = mw / t.width, uy = mh / t.height;
        const double sx = q.sx * k, sy = q.sy * k;
        const double r = q.rotation * M_PI / 180, cr = std::cos(r), sr = std::sin(r);
        Affine a;
        a.a = cr * sx * ux, a.b = -sr * sy * uy;
        a.d = sr * sx * ux, a.e = cr * sy * uy;
        const double ox = -(mw / 2 + q.anchorX), oy = -(mh / 2 + q.anchorY);
        a.c = aw / 2.0 + q.posX * k + cr * sx * ox - sr * sy * oy;
        a.f = ah / 2.0 + q.posY * k + sr * sx * ox + cr * sy * oy;
        return a;
    }
    Affine current(const Clip& c, const GrayImage& t, const MediaItem& m, FrameTime lt) const { return placement(t, m, pose(c, m, lt)); }
    Picture place(const GrayImage& t, const Affine& a) const { return warp(t, a, aw, ah, crop); }
    // The placement that best lays `t` over the reference, from `guess`: features of the reference followed into the
    // picture as `guess` places it, a similarity fitted to them (twice, the second from the first's placement). `wide`:
    // when that does not match, a coarse search first (sizes and positions far from `guess`), then the same.
    bool solve(const Picture& reference, const GrayImage& t, Affine guess, Affine& out, bool wide = false) {
        if (!reference.cornersFound) {
            // Found with the mask flattened out: a burnt-in timecode's sharp digits would otherwise set the bar for
            // what counts as a corner, and leave few of the picture's own.
            GrayImage flat = reference.g;
            for (size_t i = 0; i < flat.px.size(); ++i)
                if (mask[i]) flat.px[i] = 0.5f;
            for (const Point2& q : goodFeatures(flat, 250, std::max(4.0, aw / 64.0))) {
                const size_t i = size_t(std::clamp(int(q.y), 0, ah - 1)) * size_t(aw) + size_t(std::clamp(int(q.x), 0, aw - 1));
                if (!mask[i]) reference.corners.push_back(q);
            }
            reference.cornersFound = true;
        }
        const std::vector<Point2>& corners = reference.corners;
        if (corners.size() < 8) return false;
        auto follow = [&](Affine from, Affine& to) {
            bool any = false;
            for (int round = 0; round < 2; ++round) {
                Picture placed = place(t, from);
                normalise(placed, &mask);
                std::vector<Point2> tracked;
                std::vector<bool> ok;
                trackPoints(reference.g, placed.g, corners, tracked, ok);
                std::vector<Point2> src, onto;
                for (size_t i = 0; i < corners.size(); ++i)
                    if (ok[i]) {
                        const size_t at = size_t(std::clamp(int(tracked[i].y), 0, ah - 1)) * size_t(aw) +
                                          size_t(std::clamp(int(tracked[i].x), 0, aw - 1));
                        if (placed.valid[at]) src.push_back(tracked[i]), onto.push_back(corners[i]);
                    }
                Similarity sim;
                int inliers = 0;
                if (src.size() < 8 || !fitMotion(src, onto, MotionModel::Similarity, sim, &inliers) || inliers < 6) return any;
                from = from.then(fromSimilarity(sim));
                to = from;
                any = true;
            }
            return any;
        };
        Affine closeBy;
        const bool found = follow(guess, closeBy);
        if (!wide) {
            if (found) out = closeBy;
            return found;
        }
        const double nearScore = found ? score(reference, t, closeBy) : 0;
        if (nearScore >= o.matchScore) {
            out = closeBy;
            return true;
        }
        // (Each of the coarse search's best few followed, the one that then matches best taken: at that size a fine
        // texture can look most alike a little way off.)
        double bestScore = nearScore;
        bool any = found;
        out = closeBy;
        for (const Affine& start : coarse(reference, t, guess)) {
            Affine distant;
            if (!follow(start, distant)) continue;
            const double sc = score(reference, t, distant);
            if (sc > bestScore) bestScore = sc, out = distant, any = true;
            if (bestScore >= o.matchScore) break;
        }
        return any;
    }
    // Sizes (about the frame's centre) and positions that lay `t`, as `guess` places it, over the reference, best
    // first: every size and position searched at about 64 pixels across, the best few searched again near where they
    // are at about 160; `guess` with each added.
    std::vector<Affine> coarse(const Picture& reference, const GrayImage& t, const Affine& guess) {
        const Picture placed = place(t, guess);
        const int f1 = std::max(1, aw / 64), f2 = std::max(1, aw / 160);
        std::vector<Peak> peaks = search(reference, placed, f1, {1.0, 1.06, 1.12, 1.2, 1.3, 1.42, 1.56, 1.75, 2.0, 0.94, 0.88, 0.8}, -1, {}, 4);
        if (f2 < f1)
            for (Peak& pk : peaks) {
                std::vector<double> near;
                for (int i = -4; i <= 4; ++i) near.push_back(pk.scale * (1 + 0.0125 * i));
                if (const std::vector<Peak> fine = search(reference, placed, f2, near, f1 / f2 + 1, pk, 1); !fine.empty()) pk = fine[0];
            }
        std::vector<Affine> out;
        const double fcx = aw / 2.0, fcy = ah / 2.0;
        for (const Peak& pk : peaks)  // (scaled about the frame's centre, then moved)
            out.push_back(guess.then(Affine{pk.scale, 0, fcx - pk.scale * fcx + pk.x, 0, pk.scale, fcy - pk.scale * fcy + pk.y}));
        return out;
    }
    struct Peak {
        double r = -2, scale = 1, x = 0, y = 0;  // likeness; size; move in analysis pixels
    };
    // One pass of that, the pictures boxed down by `f`: each of `scales`, at every position (range -1) or within
    // `range` small pixels of `around`; the `count` best, apart from each other (none when nothing overlaps enough).
    std::vector<Peak> search(const Picture& reference, const Picture& placed, int f, const std::vector<double>& scales, int range,
                             const Peak& around, size_t count) const {
        const int w = aw / f, h = ah / f;
        if (w < 8 || h < 8) return {};
        // A small pixel counts when all of it shows the shot and none of it is masked.
        std::vector<float> ref(size_t(w) * size_t(h)), pic(ref.size());
        std::vector<uint8_t> refOk(ref.size()), picOk(ref.size());
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                double sa = 0, sb = 0;
                bool masked = false, shows = true;
                for (int yy = y * f; yy < (y + 1) * f; ++yy)
                    for (int xx = x * f; xx < (x + 1) * f; ++xx) {
                        const size_t i = size_t(yy) * size_t(aw) + size_t(xx);
                        sa += reference.g.px[i], sb += placed.g.px[i];
                        masked = masked || mask[i];
                        shows = shows && placed.valid[i];
                    }
                const size_t j = size_t(y) * size_t(w) + size_t(x);
                ref[j] = float(sa / (f * f)), pic[j] = float(sb / (f * f));
                refOk[j] = !masked, picOk[j] = shows;
            }
        GrayImage small;
        small.width = w, small.height = h, small.px = pic;
        const int cx0 = int(std::lround(around.x / f)), cy0 = int(std::lround(around.y / f));
        const int x0 = range < 0 ? -w / 2 : cx0 - range, x1 = range < 0 ? w / 2 : cx0 + range;
        const int y0 = range < 0 ? -h / 2 : cy0 - range, y1 = range < 0 ? h / 2 : cy0 + range;
        std::vector<Peak> all;
        std::vector<float> scaled(ref.size());
        std::vector<uint8_t> scaledOk(ref.size());
        const double cx = w / 2.0, cy = h / 2.0;
        for (double sc : scales) {
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const double sx = cx + (x + 0.5 - cx) / sc - 0.5, sy = cy + (y + 0.5 - cy) / sc - 0.5;
                    const size_t j = size_t(y) * size_t(w) + size_t(x);
                    const int ix = int(std::lround(sx)), iy = int(std::lround(sy));
                    scaledOk[j] = ix >= 0 && iy >= 0 && ix < w && iy < h && picOk[size_t(iy) * size_t(w) + size_t(ix)];
                    scaled[j] = scaledOk[j] ? small.sample(sx, sy) : 0.0f;
                }
            for (int dy = y0; dy <= y1; ++dy)
                for (int dx = x0; dx <= x1; ++dx) {
                    double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
                    int n = 0;
                    for (int y = std::max(0, dy); y < std::min(h, h + dy); ++y)
                        for (int x = std::max(0, dx); x < std::min(w, w + dx); ++x) {
                            const size_t i = size_t(y) * size_t(w) + size_t(x), j = size_t(y - dy) * size_t(w) + size_t(x - dx);
                            if (!refOk[i] || !scaledOk[j]) continue;
                            const double a = ref[i], b = scaled[j];
                            sa += a, sb += b, saa += a * a, sbb += b * b, sab += a * b, ++n;
                        }
                    if (n < w * h / 3) continue;
                    const double cov = sab - sa * sb / n, va = saa - sa * sa / n, vb = sbb - sb * sb / n;
                    if (va <= 1e-12 || vb <= 1e-12) continue;
                    all.push_back({cov / std::sqrt(va * vb), sc, double(dx * f), double(dy * f)});
                }
        }
        std::sort(all.begin(), all.end(), [](const Peak& a, const Peak& b) { return a.r > b.r; });
        std::vector<Peak> best;
        for (const Peak& pk : all) {
            if (best.size() >= count) break;
            const bool apart = std::all_of(best.begin(), best.end(), [&](const Peak& b) {
                return std::hypot(pk.x - b.x, pk.y - b.y) > 2.5 * f || std::fabs(pk.scale / b.scale - 1) > 0.05;
            });
            if (apart) best.push_back(pk);
        }
        return best;
    }
    double score(const Picture& reference, const GrayImage& t, const Affine& a) {
        Picture placed = place(t, a);
        normalise(placed, &mask);
        return likeness(reference, placed, mask);
    }
    // A placement as the Transform's values: Fit, flips, width and height scales and the animation presets kept, the
    // anchor back to the centre.
    ConformKey key(const Affine& a, const GrayImage& t, const Clip& c, const MediaItem& m, FrameTime lt) const {
        const double mw = std::max(1, m.width), mh = std::max(1, m.height);
        const double ux = mw / t.width, uy = mh / t.height;
        // Sequence pixels per media pixel, with what the clip keeps (its pose at scale 100, rotation 0) taken out.
        Pose keep = pose(c, m, lt);
        const double s = c.motion.p("scale", lt, 100) / 100;
        keep.sx /= s, keep.sy /= s;
        double animScale = 1, animRotation = 0, animX = 0, animY = 0;
        if (hasClipAnimation(c)) {
            const AnimationPose an = clipAnimationPose(c, double(lt), fps);
            animScale = an.scale, animRotation = an.rotation, animX = an.dx * seq.width, animY = an.dy * seq.height;
            keep.sx /= an.scale, keep.sy /= an.scale;  // (the presets' scale goes back in below)
        }
        const double m00 = a.a / ux / k / keep.sx, m01 = a.b / uy / k / keep.sy;
        const double m10 = a.d / ux / k / keep.sx, m11 = a.e / uy / k / keep.sy;
        ConformKey kf;
        kf.at = lt;
        kf.scale = std::sqrt(std::fabs(m00 * m11 - m01 * m10)) / animScale * 100;
        kf.rotation = std::atan2(m10, m00) * 180 / M_PI - animRotation;
        const Point2 centre = a.apply({t.width / 2.0, t.height / 2.0});
        kf.posX = (centre.x - aw / 2.0) / k - animX;
        kf.posY = (centre.y - ah / 2.0) / k - animY;
        return kf;
    }
};

// The project's movies as a picture index, for finding a take by what it shows: each sampled every `stepFor` seconds
// (a fifth of a second, or 200 samples over a long one), grey and small (the size a sequence frame kIndexWidth across
// would fill), 8 bits a pixel. Kept between checks in this process, by the file (its size and time) and the size.
constexpr int kIndexWidth = 96;

class TakeIndex {
public:
    struct Movie {
        const MediaItem* media = nullptr;
        double step = 1;
        int w = 0, h = 0;
        std::shared_ptr<const std::vector<std::vector<uint8_t>>> frames;
        size_t size() const { return frames ? frames->size() : 0; }
        GrayImage sample(size_t i) const {
            GrayImage g;
            g.width = w, g.height = h;
            g.px.resize(size_t(w) * size_t(h));
            const std::vector<uint8_t>& b = (*frames)[i];
            for (size_t j = 0; j < g.px.size() && j < b.size(); ++j) g.px[j] = float(b[j]) / 255.0f;
            return g;
        }
    };
    TakeIndex(const Project& p, const Sequence& seq, double k, Id reference) : p_(p), seq_(seq), k_(k), reference_(reference) {}
    static double stepFor(const MediaItem& m) { return std::max(0.2, m.duration / 200); }
    // Every movie of its own in the project (not nested sequences, multicam or merged clips, subclips or stills; not
    // the reference), indexed the first time it is asked for.
    const std::vector<Movie>& movies(const std::atomic<bool>* cancel) {
        if (built_) return movies_;
        for (const MediaItem& o : p_.media) {
            if (cancel && cancel->load()) return movies_;
            if (o.id == reference_ || !o.hasVideo || o.kind != MediaKind::Video || o.subclipOf || o.duration <= 0) continue;
            Movie mv;
            mv.media = &o;
            mv.step = stepFor(o);
            const double mw = std::max(1, o.width), mh = std::max(1, o.height);
            const double u = std::max(seq_.width / mw, seq_.height / mh) * k_;
            mv.w = std::max(8, int(std::lround(mw * u))), mv.h = std::max(8, int(std::lround(mh * u)));
            mv.frames = framesOf(o, mv.step, mv.w, mv.h, cancel);
            if (!mv.frames) return movies_;  // (cancelled)
            movies_.push_back(std::move(mv));
        }
        built_ = true;
        return movies_;
    }

private:
    using Frames = std::vector<std::vector<uint8_t>>;
    struct Key {
        std::string path;
        int64_t bytes = 0, time = 0;
        int w = 0, h = 0;
        double step = 0;
        bool operator<(const Key& o) const {
            return std::tie(path, bytes, time, w, h, step) < std::tie(o.path, o.bytes, o.time, o.w, o.h, o.step);
        }
    };
    struct Kept {
        std::mutex m;
        std::map<Key, std::shared_ptr<const Frames>> frames;
        std::vector<Key> order;  // oldest first
        size_t bytes = 0;
    };
    static Kept& kept() {
        static Kept k;
        return k;
    }
    std::shared_ptr<const Frames> framesOf(const MediaItem& o, double step, int w, int h, const std::atomic<bool>* cancel) {
        Key key{o.path, 0, 0, w, h, step};
        struct stat st {};
        if (::stat(o.path.c_str(), &st) == 0) key.bytes = int64_t(st.st_size), key.time = int64_t(st.st_mtime);
        {
            Kept& k = kept();
            std::lock_guard<std::mutex> lock(k.m);
            if (auto it = k.frames.find(key); it != k.frames.end()) return it->second;
        }
        auto frames = std::make_shared<Frames>();
        for (double sec = 0; sec < o.duration; sec += step) {
            if (cancel && cancel->load()) return nullptr;
            const GrayImage g = grey(renderMediaFrame(p_, o, sec, w, h));
            std::vector<uint8_t> b(g.px.size());
            for (size_t i = 0; i < b.size(); ++i) b[i] = uint8_t(std::lround(std::clamp(g.px[i], 0.0f, 1.0f) * 255));
            frames->push_back(std::move(b));
        }
        Kept& k = kept();
        std::lock_guard<std::mutex> lock(k.m);
        if (!k.frames.count(key)) {
            k.frames[key] = frames;
            k.order.push_back(key);
            k.bytes += frames->size() * size_t(w) * size_t(h);
            constexpr size_t kLimit = size_t(160) << 20;  // (the oldest let go past this)
            while (k.bytes > kLimit && k.order.size() > 1) {
                const auto it = k.frames.find(k.order.front());
                if (it != k.frames.end()) {
                    k.bytes -= it->second->size() * size_t(it->first.w) * size_t(it->first.h);
                    k.frames.erase(it);
                }
                k.order.erase(k.order.begin());
            }
        }
        return frames;
    }
    const Project& p_;
    const Sequence& seq_;
    double k_;
    Id reference_;
    bool built_ = false;
    std::vector<Movie> movies_;
};

// The stretches where each clip from media is the picture on top (the longest one per clip).
std::vector<ConformShot> shotsOf(const Project& p, const Sequence& seq) {
    std::vector<ConformShot> shots;
    for (int ti = int(seq.videoTracks.size()) - 1; ti >= 0; --ti) {
        const Track& tr = seq.videoTracks[size_t(ti)];
        if (tr.muted) continue;
        for (const Clip& c : tr.clips) {
            if (!c.enabled || c.isGenerator() || !c.mediaId) continue;
            const MediaItem* m = p.findMedia(c.mediaId);
            if (!m || !(m->hasVideo || m->kind == MediaKind::Image || m->kind == MediaKind::Sequence)) continue;
            // What the tracks above cover (their clips from media, fully opaque).
            std::vector<std::pair<FrameTime, FrameTime>> above;
            for (size_t u = size_t(ti) + 1; u < seq.videoTracks.size(); ++u) {
                if (seq.videoTracks[u].muted) continue;
                for (const Clip& o : seq.videoTracks[u].clips)
                    if (o.enabled && !o.isGenerator() && o.mediaId && o.end() > c.start && o.start < c.end() &&
                        o.motion.p("opacity", 0, 100) >= 100)
                        above.emplace_back(std::max(o.start, c.start), std::min(o.end(), c.end()));
            }
            std::sort(above.begin(), above.end());
            FrameTime at = c.start, bestFrom = 0, bestTo = 0;
            auto consider = [&](FrameTime a, FrameTime b) {
                if (b - a > bestTo - bestFrom) bestFrom = a, bestTo = b;
            };
            for (const auto& [a, b] : above) {
                if (a > at) consider(at, a);
                at = std::max(at, b);
            }
            if (at < c.end()) consider(at, c.end());
            if (bestTo <= bestFrom) continue;
            ConformShot s;
            s.clip = c.id;
            s.start = bestFrom;
            s.length = bestTo - bestFrom;
            shots.push_back(s);
        }
    }
    std::sort(shots.begin(), shots.end(), [](const ConformShot& a, const ConformShot& b) { return a.start < b.start; });
    return shots;
}

std::string formatKey(const ConformKey& k) {
    char buf[128];
    std::snprintf(buf, sizeof buf, "scale %.1f %%, rotation %.2f°, position (%.1f, %.1f)", k.scale, k.rotation, k.posX, k.posY);
    return buf;
}

}  // namespace

namespace {

// The check (transformsOnly: transform matching alone), on the shots of `only` (empty: every shot).
std::vector<ConformShot> runCheck(const Project& p, const Sequence& seq, Id reference, const ConformOptions& options,
                                  const ConformProgress& progress, const std::atomic<bool>* cancel, std::string* error,
                                  const std::vector<Id>& only, bool transformsOnly) {
    const MediaItem* ref = p.findMedia(reference);
    if (!ref || !(ref->hasVideo || ref->kind == MediaKind::Sequence) || ref->duration <= 0) {
        if (error) *error = "The reference has to be a movie in the project";
        return {};
    }
    Checker ck{p, seq, *ref, options};
    ck.fps = std::max(1.0, seq.fpsValue());
    ck.aw = std::max(16, std::min(seq.width, std::max(64, options.analysisWidth)));
    ck.k = double(ck.aw) / std::max(1, seq.width);
    ck.ah = std::max(16, int(std::lround(seq.height * ck.k)));
    ck.mask.assign(size_t(ck.aw) * size_t(ck.ah), 0);
    const int range = options.slipRange > 0 ? options.slipRange : int(std::lround(2 * ck.fps));
    std::vector<ConformShot> shots = shotsOf(p, seq);

    // The reference's own overlays: what stays the same across its shots (a burnt-in timecode's box, a watermark,
    // letterbox bars), closed so the changing digits inside a box are covered too. Not when that is most of the frame.
    {
        std::vector<GrayImage> seen;
        for (const ConformShot& s : shots)
            if (const FrameTime t = s.start + s.length / 2; ck.refCovers(t))
                seen.push_back(grey(renderMediaFrame(p, *ref, double(t - options.referenceStart) / ck.fps, ck.aw, ck.ah)));
        if (seen.size() >= 3) {
            std::vector<uint8_t> still(ck.mask.size(), 0);
            for (size_t i = 0; i < still.size(); ++i) {
                double lo = 1e9, hi = -1e9;
                for (const GrayImage& g : seen) lo = std::min(lo, double(g.px[i])), hi = std::max(hi, double(g.px[i]));
                still[i] = hi - lo < 0.02;
            }
            const int r = std::max(2, ck.aw / 160);
            auto morph = [&](const std::vector<uint8_t>& in, bool grow) {
                std::vector<uint8_t> out(in.size());
                for (int y = 0; y < ck.ah; ++y)
                    for (int x = 0; x < ck.aw; ++x) {
                        bool v = !grow;
                        for (int dy = -r; dy <= r && v != grow; ++dy)
                            for (int dx = -r; dx <= r; ++dx) {
                                const int xx = std::clamp(x + dx, 0, ck.aw - 1), yy = std::clamp(y + dy, 0, ck.ah - 1);
                                if (bool(in[size_t(yy) * size_t(ck.aw) + size_t(xx)]) == grow) {
                                    v = grow;
                                    break;
                                }
                            }
                        out[size_t(y) * size_t(ck.aw) + size_t(x)] = v;
                    }
                return out;
            };
            std::vector<uint8_t> closed = morph(morph(still, true), false);
            const size_t covered = size_t(std::count(closed.begin(), closed.end(), uint8_t(1)));
            if (covered < closed.size() / 2) ck.mask = std::move(closed);
        }
    }
    if (!only.empty()) {
        const std::set<Id> wanted(only.begin(), only.end());
        shots.erase(std::remove_if(shots.begin(), shots.end(), [&](const ConformShot& s) { return !wanted.count(s.clip); }), shots.end());
    }

    std::unique_ptr<Checker> tiny;  // the other takes, compared small
    std::unique_ptr<TakeIndex> index;
    for (size_t si = 0; si < shots.size(); ++si) {
        if (cancel && cancel->load()) return {};
        if (progress) progress(double(si) / double(shots.size()));
        ConformShot& shot = shots[si];
        const Clip* c = edit::clipById(seq, shot.clip);
        const MediaItem* m = c ? p.findMedia(c->mediaId) : nullptr;
        if (!c || !m) continue;
        // Three frames of the shot: a quarter, half and three quarters of the way in.
        std::vector<FrameTime> at;
        for (double f : {0.25, 0.5, 0.75}) {
            const FrameTime t = shot.start + std::clamp(FrameTime(std::floor(double(shot.length) * f)), FrameTime(0), shot.length - 1);
            if (ck.refCovers(t) && (at.empty() || at.back() != t)) at.push_back(t);
        }
        if (at.empty()) {
            shot.details = "Outside the reference";
            continue;
        }
        {
            const Effect& mo = c->motion;
            const FrameTime lt = at[at.size() / 2] - c->start;
            auto side = [&](const char* name) { return std::clamp(mo.p(name, lt) / 100.0, 0.0, 1.0); };
            ck.crop = Crop{side("crop_left"), side("crop_right"), side("crop_top"), side("crop_bottom")};
        }
        auto sourceAt = [&](const Clip& clip, FrameTime t) { return clip.sourceAt(double(t - clip.start)); };
        // As it is.
        double worst = 1;
        for (FrameTime t : at) {
            const GrayImage& g = ck.media(*m, sourceAt(*c, t));
            worst = std::min(worst, ck.score(ck.reference(t), g, ck.current(*c, g, *m, t - c->start)));
        }
        shot.score = worst;
        if (worst >= options.matchScore && !transformsOnly) {
            shot.verdict = ConformVerdict::Matches;
            continue;
        }
        // The same frames framed otherwise: a placement solved at each.
        auto solvedAt = [&](const MediaItem& med, double src, FrameTime t, const Affine* from, Affine& out, double& s) {
            const GrayImage& g = ck.media(med, src);
            const Affine guess = from ? *from : ck.current(*c, g, med, t - c->start);
            if (!ck.solve(ck.reference(t), g, guess, out, true)) out = guess;
            s = ck.score(ck.reference(t), g, out);
            return s;
        };
        auto holds = [&](const MediaItem& med, double offset, double& least, std::vector<Affine>& placements) {
            least = 1;
            placements.clear();
            for (FrameTime t : at) {
                Affine a;
                double s = 0;
                solvedAt(med, sourceAt(*c, t) + offset, t, nullptr, a, s);
                placements.push_back(a);
                least = std::min(least, s);
            }
            return least >= options.matchScore;
        };
        // Its keys: the placement every keyEvery frames, one key when it does not move.
        auto keysFor = [&](const MediaItem& med, double offset, std::vector<ConformKey>& keys) {
            std::vector<FrameTime> times;
            const int step = std::max(1, options.keyEvery);
            for (FrameTime t = shot.start; t < shot.start + shot.length; t += step)
                if (ck.refCovers(t)) times.push_back(t);
            if (times.size() > 24) {
                std::vector<FrameTime> fewer;
                for (size_t i = 0; i < 24; ++i) fewer.push_back(times[i * times.size() / 24]);
                times = fewer;
            }
            const FrameTime last = shot.start + shot.length - 1;
            if (ck.refCovers(last) && (times.empty() || times.back() != last)) times.push_back(last);
            std::vector<ConformKey> all;
            for (FrameTime t : times) {
                Affine a;
                double s = 0;
                if (solvedAt(med, sourceAt(*c, t) + offset, t, nullptr, a, s) < options.matchScore) continue;
                const GrayImage& g = ck.media(med, sourceAt(*c, t) + offset);
                all.push_back(ck.key(a, g, *c, med, t - c->start));
            }
            if (all.empty()) return;
            // Still within what the measure itself wanders by (about half a pixel, a third of a percent and a tenth of a
            // degree, from frame to frame of a still reframe): one key, the median.
            auto median = [&](double ConformKey::*f) {
                std::vector<double> v;
                for (const ConformKey& kf : all) v.push_back(kf.*f);
                std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
                return v[v.size() / 2];
            };
            ConformKey mid;
            mid.at = 0;
            mid.posX = median(&ConformKey::posX), mid.posY = median(&ConformKey::posY);
            mid.scale = median(&ConformKey::scale), mid.rotation = median(&ConformKey::rotation);
            const double tol = 0.5 / std::max(0.25, ck.k);
            const bool still = std::all_of(all.begin(), all.end(), [&](const ConformKey& kf) {
                return std::fabs(kf.posX - mid.posX) < tol && std::fabs(kf.posY - mid.posY) < tol && std::fabs(kf.scale - mid.scale) < 0.35 &&
                       std::fabs(kf.rotation - mid.rotation) < 0.12;
            });
            keys = still ? std::vector<ConformKey>{mid} : all;
        };
        // Whether a placement differs from the clip's own Transform by more than the check can see.
        auto moved = [&](const std::vector<ConformKey>& keys) {
            const double tol = 0.5 / std::max(0.25, ck.k);
            for (const ConformKey& kf : keys) {
                const Effect& mo = c->motion;
                if (std::fabs(kf.posX - mo.p("pos_x", kf.at)) > tol || std::fabs(kf.posY - mo.p("pos_y", kf.at)) > tol ||
                    std::fabs(kf.scale - mo.p("scale", kf.at, 100)) > 0.25 || std::fabs(kf.rotation - mo.p("rotation", kf.at)) > 0.1 ||
                    mo.p("anchor_x", kf.at) != 0 || mo.p("anchor_y", kf.at) != 0)
                    return true;
            }
            return false;
        };
        std::vector<Affine> placements;
        double least = 0;
        const bool reframed = holds(*m, 0, least, placements);
        if (transformsOnly) {
            // Transform matching: the placement solved at the shot's own frames, set however little it moves.
            std::vector<ConformKey> keys;
            if (reframed) keysFor(*m, 0, keys);
            if (keys.empty()) {
                char buf[96];
                std::snprintf(buf, sizeof buf, "not found in the reference (best %.0f %%)", std::max(least, worst) * 100);
                shot.verdict = ConformVerdict::NoMatch;
                shot.score = std::max(least, worst);
                shot.details = buf;
                continue;
            }
            shot.score = least;
            if (moved(keys)) {
                shot.verdict = ConformVerdict::Reframed;
                shot.keys = keys;
                shot.details = keys.size() == 1 ? formatKey(keys[0]) : std::to_string(keys.size()) + " keys, from " + formatKey(keys[0]);
            } else {
                shot.verdict = ConformVerdict::Matches;
                shot.details = "placed as the reference has it";
            }
            continue;
        }
        const double reframedScore = least;
        std::vector<ConformKey> reframeKeys;
        if (reframed) {
            keysFor(*m, 0, reframeKeys);
            // Moved but not resized or turned, it may be the same picture a few frames on in a shot that pans: the
            // slips are tried too, and the closer of the two taken (a slip, when they are as close).
            const bool turned = std::any_of(reframeKeys.begin(), reframeKeys.end(), [&](const ConformKey& kf) {
                return std::fabs(kf.scale - c->motion.p("scale", kf.at, 100)) > 0.5 || std::fabs(kf.rotation - c->motion.p("rotation", kf.at)) > 0.2;
            });
            if (turned || reframeKeys.empty()) {
                shot.keys = reframeKeys;
                shot.score = least;
                shot.verdict = ConformVerdict::Reframed;
                shot.details = shot.keys.empty()          ? "framed differently"
                               : shot.keys.size() == 1 ? formatKey(shot.keys[0])
                                                       : std::to_string(shot.keys.size()) + " keys, from " + formatKey(shot.keys[0]);
                continue;
            }
        }
        auto asReframed = [&] {
            shot.keys = reframeKeys;
            shot.score = reframedScore;
            shot.verdict = ConformVerdict::Reframed;
            shot.details = shot.keys.size() == 1 ? formatKey(shot.keys[0]) : std::to_string(shot.keys.size()) + " keys, from " + formatKey(shot.keys[0]);
        };
        // A still has no other frames, and is not taken for another take.
        if (m->kind == MediaKind::Image) {
            if (reframed) asReframed();
            else shot.details = "nothing near matches";
            continue;
        }
        // Another frame of its source, placed as it is: the middle frame searched either side, then the others checked.
        const FrameTime mid = at[at.size() / 2];
        const double speed = c->speedAt(double(mid - c->start)) > 1e-9 ? c->speedAt(double(mid - c->start)) : 1.0;
        // (edit::slip moves the source by frames at the clip's head speed.)
        const double headSpeed = c->speedAt(0) > 1e-9 ? c->speedAt(0) : 1.0;
        auto inSource = [&](double src) { return src >= 0 && (m->kind == MediaKind::Image || src / ck.fps <= m->duration); };
        auto asPlaced = [&](double offset, FrameTime t) {
            const GrayImage& g = ck.media(*m, sourceAt(*c, t) + offset);
            return ck.score(ck.reference(t), g, ck.current(*c, g, *m, t - c->start));
        };
        auto slipped = [&](int d, double score) {
            shot.verdict = ConformVerdict::Slipped;
            shot.slip = FrameTime(std::llround(d * speed / headSpeed));
            shot.score = score;
            char buf[96];
            std::snprintf(buf, sizeof buf, "%d frame%s %s", std::abs(d), std::abs(d) == 1 ? "" : "s",
                          d > 0 ? "late (the reference is further into the take)" : "early (the reference is earlier in the take)");
            shot.details = buf;
        };
        double best = 0;
        int bestSlip = 0;
        for (int d = -range; d <= range; ++d) {
            if (cancel && cancel->load()) return {};
            if (d && inSource(sourceAt(*c, mid) + d * speed))
                if (const double sc = asPlaced(d * speed, mid); sc > best) best = sc, bestSlip = d;
        }
        if (best >= options.matchScore) {
            double held = 1;
            for (FrameTime t : at) held = std::min(held, asPlaced(bestSlip * speed, t));
            // (Where the reframe found above only moved the picture, the closer of the two; a slip when they are as close.)
            if (held >= options.matchScore && (!reframed || held >= reframedScore - 0.005)) {
                slipped(bestSlip, held);
                continue;
            }
        }
        if (reframed) {
            asReframed();
            continue;
        }
        // Slipped and reframed: the slips again, a placement solved for each (also from the one found at the middle
        // frame above, when the clip's own is too far from it).
        const Affine* placed = placements.size() == at.size() ? &placements[at.size() / 2] : nullptr;
        double both = 0;
        int bothSlip = 0;
        for (int d = -range; d <= range; ++d) {
            if (cancel && cancel->load()) return {};
            const double src = sourceAt(*c, mid) + d * speed;
            if (!d || !inSource(src)) continue;
            const GrayImage& g = ck.media(*m, src);
            Affine a;
            const Affine guess = ck.current(*c, g, *m, mid - c->start);
            if (!ck.solve(ck.reference(mid), g, guess, a)) a = guess;
            double sc = ck.score(ck.reference(mid), g, a);
            if (placed && sc < options.matchScore) {
                Affine b;
                if (ck.solve(ck.reference(mid), g, *placed, b)) sc = std::max(sc, ck.score(ck.reference(mid), g, b));
            }
            if (sc > both) both = sc, bothSlip = d;
        }
        if (both >= options.matchScore && holds(*m, bothSlip * speed, least, placements)) {
            slipped(bothSlip, least);
            std::vector<ConformKey> keys;
            keysFor(*m, bothSlip * speed, keys);
            if (moved(keys)) {
                shot.keys = keys;
                shot.details += "; reframed: " + formatKey(keys[0]);
            }
            continue;
        }
        best = std::max(best, both);
        // Another take, looked up by its picture among all the project's movies (the scene's and the others: a take
        // logged under another scene is found too): each movie's index samples (TakeIndex) laid over the reference's
        // middle frame small and ranked, then the best few searched frame by frame and checked at the other frames.
        if (!tiny) {
            tiny = std::make_unique<Checker>(Checker{p, seq, *ref, options});
            tiny->fps = ck.fps;
            tiny->aw = std::max(16, std::min(ck.aw, kIndexWidth));
            tiny->k = double(tiny->aw) / std::max(1, seq.width);
            tiny->ah = std::max(9, int(std::lround(seq.height * tiny->k)));
            tiny->mask.assign(size_t(tiny->aw) * size_t(tiny->ah), 0);
            for (int y = 0; y < tiny->ah; ++y)
                for (int x = 0; x < tiny->aw; ++x)
                    tiny->mask[size_t(y) * size_t(tiny->aw) + size_t(x)] =
                        ck.mask[size_t(std::min(ck.ah - 1, y * ck.ah / tiny->ah)) * size_t(ck.aw) + size_t(std::min(ck.aw - 1, x * ck.aw / tiny->aw))];
            index = std::make_unique<TakeIndex>(p, seq, tiny->k, ref->id);
        }
        tiny->crop = ck.crop;
        const Picture small = tiny->reference(mid);
        struct Candidate {
            const MediaItem* media;
            double src;  // sequence frames
            double coarse;
        };
        std::vector<Candidate> candidates;
        for (const TakeIndex::Movie& movie : index->movies(cancel)) {
            if (cancel && cancel->load()) return {};
            if (movie.media->id == m->id) continue;
            Candidate cand{movie.media, 0, 0};
            for (size_t i = 0; i < movie.size(); ++i) {
                const GrayImage g = movie.sample(i);
                const double s = tiny->score(small, g, tiny->current(*c, g, *movie.media, mid - c->start));
                if (s > cand.coarse) cand.coarse = s, cand.src = double(i) * movie.step * ck.fps;
            }
            if (cand.coarse > 0) candidates.push_back(cand);
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.coarse > b.coarse; });
        std::vector<ConformTake> verified, offered;
        for (size_t ci = 0; ci < candidates.size() && ci < 5; ++ci) {
            const Candidate& cand = candidates[ci];
            const MediaItem& o = *cand.media;
            ConformTake take;
            take.media = o.id;
            take.sourceIn = c->sourceIn + (cand.src - sourceAt(*c, mid));
            take.score = cand.coarse;
            if (ci >= 3) {  // (the best three searched; the others offered as the index has them)
                offered.push_back(take);
                continue;
            }
            // (In a shot that pans, a frame or two away moved by the pan matches as well: of the frames that match about
            // as well as the best, the one that needs the least moving, as a slip is preferred to a reframe.)
            const int around = int(std::ceil(TakeIndex::stepFor(o) * ck.fps)) + 2;
            struct Tried {
                double src, score, move;
            };
            std::vector<Tried> tried;
            for (int d = -around; d <= around; ++d) {
                if (cancel && cancel->load()) return {};
                const double src = std::floor(cand.src) + d;
                if (src < 0 || src / ck.fps > o.duration) continue;
                const GrayImage& g = ck.media(o, src);
                Affine a;
                const Affine guess = ck.current(*c, g, o, mid - c->start);
                if (!ck.solve(ck.reference(mid), g, guess, a)) a = guess;
                const Point2 centre{g.width / 2.0, g.height / 2.0}, was = guess.apply(centre), now = a.apply(centre);
                tried.push_back({src, ck.score(ck.reference(mid), g, a), std::hypot(now.x - was.x, now.y - was.y)});
            }
            double bestHere = 0, bestSrc = 0;
            for (const Tried& tr : tried) bestHere = std::max(bestHere, tr.score);
            double leastMove = 1e300;
            for (const Tried& tr : tried)
                if (tr.score >= bestHere - 0.005 && tr.move < leastMove) leastMove = tr.move, bestSrc = tr.src;
            for (const Tried& tr : tried)
                if (tr.src == bestSrc) bestHere = tr.score;
            const double offset = bestSrc - sourceAt(*c, mid);
            if (bestHere >= options.matchScore) take.sourceIn = c->sourceIn + offset;
            if (bestHere < options.matchScore || !holds(o, offset, least, placements)) {
                take.score = std::max(cand.coarse, bestHere);
                offered.push_back(take);
                continue;
            }
            take.verified = true;
            take.score = least;
            std::vector<ConformKey> keys;
            keysFor(o, offset, keys);
            if (moved(keys)) take.keys = keys;
            verified.push_back(take);
        }
        std::stable_sort(verified.begin(), verified.end(), [](const ConformTake& a, const ConformTake& b) { return a.score > b.score; });
        std::stable_sort(offered.begin(), offered.end(), [](const ConformTake& a, const ConformTake& b) { return a.score > b.score; });
        shot.takes = verified;
        shot.takes.insert(shot.takes.end(), offered.begin(), offered.end());
        const bool found = !verified.empty();
        if (found) {
            const ConformTake& t = verified.front();
            const MediaItem& o = *p.findMedia(t.media);
            shot.verdict = ConformVerdict::OtherTake;
            shot.media = o.id;
            shot.sourceIn = t.sourceIn;
            shot.score = t.score;
            shot.details = "the reference shows " + o.name;
            shot.keys = t.keys;
            if (!shot.keys.empty()) shot.details += "; reframed: " + formatKey(shot.keys[0]);
            if (shot.takes.size() > 1) {
                const MediaItem* next = p.findMedia(shot.takes[1].media);
                char buf[32];
                std::snprintf(buf, sizeof buf, " (%.0f %%)", shot.takes[1].score * 100);
                if (next) shot.details += "; next nearest: " + next->name + buf;
            }
            // Sound recorded apart (another media item linked to the picture) is not the take's: it stays as it is.
            for (Id id : edit::linkedClips(seq, c->id))
                if (const Clip* l = edit::clipById(seq, id); l && id != c->id && l->mediaId != c->mediaId) {
                    shot.details += "; its separate sound stays as it is";
                    break;
                }
        }
        if (!found) {
            char buf[64];
            std::snprintf(buf, sizeof buf, "nothing near matches (best %.0f %%)", std::max(best, worst) * 100);
            shot.details = buf;
            if (!shot.takes.empty())
                if (const MediaItem* near = p.findMedia(shot.takes[0].media)) shot.details += "; nearest take: " + near->name;
        }
    }
    if (transformsOnly) {
        if (progress) progress(1);
        return shots;
    }
    // Where this sequence shows nothing at all while the reference shows a picture (not black, not only its overlays):
    // a shot missing.
    {
        const FrameTime to = options.referenceStart + FrameTime(std::floor(ref->duration * ck.fps + 1e-6));
        std::vector<std::pair<FrameTime, FrameTime>> covered;
        for (const Track& tr : seq.videoTracks)
            if (!tr.muted)
                for (const Clip& c : tr.clips)
                    if (c.enabled) covered.emplace_back(c.start, c.end());
        std::sort(covered.begin(), covered.end());
        std::vector<std::pair<FrameTime, FrameTime>> gaps;
        FrameTime at = std::max<FrameTime>(0, options.referenceStart);
        for (const auto& [a, b] : covered) {
            if (a > at && at < to) gaps.emplace_back(at, std::min(a, to));
            at = std::max(at, b);
        }
        if (at < to) gaps.emplace_back(at, to);
        for (const auto& [a, b] : gaps) {
            const FrameTime t = a + (b - a) / 2;
            if (!ck.refCovers(t)) continue;
            const GrayImage g = grey(renderMediaFrame(p, *ref, double(t - options.referenceStart) / ck.fps, ck.aw, ck.ah));
            std::vector<float> v;
            for (size_t i = 0; i < g.px.size(); ++i)
                if (!ck.mask[i]) v.push_back(g.px[i]);
            if (v.empty()) continue;
            std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
            const float median = v[v.size() / 2];
            const size_t apart = size_t(std::count_if(v.begin(), v.end(), [&](float x) { return std::fabs(x - median) > 0.05f; }));
            if (apart * 10 < v.size()) continue;  // (flat: black, or a colour, maybe with a slate's few words)
            ConformShot missing;
            missing.start = a;
            missing.length = b - a;
            missing.verdict = ConformVerdict::Missing;
            missing.details = "the reference shows a picture here; this sequence has none";
            shots.push_back(missing);
        }
        std::stable_sort(shots.begin(), shots.end(), [](const ConformShot& x, const ConformShot& y) { return x.start < y.start; });
    }
    if (progress) progress(1);
    return shots;
}

}  // namespace

std::vector<ConformShot> conformCheck(const Project& p, const Sequence& seq, Id reference, const ConformOptions& options,
                                      const ConformProgress& progress, const std::atomic<bool>* cancel, std::string* error) {
    return runCheck(p, seq, reference, options, progress, cancel, error, {}, false);
}

std::vector<ConformShot> matchTransforms(const Project& p, const Sequence& seq, Id reference, const std::vector<Id>& clips,
                                         const ConformOptions& options, const ConformProgress& progress,
                                         const std::atomic<bool>* cancel, std::string* error) {
    return runCheck(p, seq, reference, options, progress, cancel, error, clips, true);
}

bool ConformShot::useTake(size_t i) {
    if (i >= takes.size() || !clip) return false;
    const ConformTake t = takes[i];
    verdict = ConformVerdict::OtherTake;
    media = t.media;
    sourceIn = t.sourceIn;
    score = t.score;
    slip = 0;
    keys = t.keys;
    std::rotate(takes.begin(), takes.begin() + ptrdiff_t(i), takes.begin() + ptrdiff_t(i) + 1);  // (the one used first)
    details = t.verified ? "another take, as the reference shows it" : "another take, picked from those offered (not checked frame by frame)";
    return true;
}

bool applyConformFix(Project& p, Sequence& seq, const ConformShot& shot) {
    if (!shot.fixable()) return false;
    const auto at = edit::locate(seq, shot.clip);
    if (!at) return false;
    const Track* track = shot.clip ? (at->track.kind == TrackKind::Video ? &seq.videoTracks[size_t(at->track.index)] : nullptr) : nullptr;
    if (!track || track->locked) return false;
    // Tried on a copy first, so a fix that does not fit changes nothing.
    Sequence s = seq;
    Clip* c = edit::clipById(s, shot.clip);
    if (shot.verdict == ConformVerdict::Slipped) {
        const edit::Result r = edit::slip(p, s, shot.clip, shot.slip);
        if (!r.ok || r.applied != shot.slip) return false;
    }
    if (shot.verdict == ConformVerdict::OtherTake) {
        const MediaItem* to = p.findMedia(shot.media);
        if (!to) return false;
        const Id from = c->mediaId;
        if (!c->takes.empty()) {
            // An audition: the take picked when it is one of its takes (its own offsets kept), else left alone.
            int index = -1;
            for (size_t i = 0; i < c->takes.size(); ++i)
                if (c->takes[i].mediaId == to->id) index = int(i);
            if (index < 0 || !edit::pickTake(p, s, shot.clip, index).ok) return false;
            c = edit::clipById(s, shot.clip);
        }
        // The picture and the sound linked to it that plays the same media, all by the same amount.
        const double shift = shot.sourceIn - c->sourceIn;
        const Id now = c->mediaId;
        for (Id id : edit::linkedClips(s, shot.clip)) {
            Clip* l = edit::clipById(s, id);
            if (!l || (l->mediaId != from && l->mediaId != now) || (!l->takes.empty() && id != shot.clip)) continue;
            if (const auto la = edit::locate(s, id); !la || (la->track.kind == TrackKind::Video ? s.videoTracks : s.audioTracks)[size_t(la->track.index)].locked)
                return false;
            if (const MediaItem* was = p.findMedia(l->mediaId); was && l->name == was->name) l->name = to->name;
            l->mediaId = to->id;
            l->sourceIn += shift;
            if (l->sourceIn < -1e-6) return false;
            if (const FrameTime limit = edit::sourceLimit(p, s, *l); limit < kInfiniteFrames && l->sourceIn + l->sourceExtent() > double(limit) + 1e-6)
                return false;
            if (!l->takes.empty()) l->takes[size_t(l->take)].mediaId = to->id;
        }
    }
    if (!shot.keys.empty()) {
        Effect& mo = c->motion;
        auto set = [&](const char* name, double ConformKey::*f) {
            Param prm;
            if (shot.keys.size() == 1) prm = Param(shot.keys[0].*f);
            else
                for (const ConformKey& kf : shot.keys) prm.addKey(kf.at, kf.*f);
            mo.params[name] = prm;
        };
        set("pos_x", &ConformKey::posX);
        set("pos_y", &ConformKey::posY);
        set("scale", &ConformKey::scale);
        set("rotation", &ConformKey::rotation);
        for (const char* name : {"anchor_x", "anchor_y"}) mo.params[name] = Param(0.0);
    }
    seq = std::move(s);
    return true;
}

Image conformReferenceFrame(const Project& p, const Sequence& seq, const ConformView& view, FrameTime t, int w, int h) {
    const MediaItem* ref = p.findMedia(view.reference);
    const double fps = std::max(1.0, seq.fpsValue());
    const double sec = double(t - view.referenceStart) / fps;
    if (!ref || sec < 0 || sec >= ref->duration - 0.5 / fps || !(ref->hasVideo || ref->kind == MediaKind::Sequence)) {
        Image black(std::max(1, w), std::max(1, h));
        black.fill(0, 0, 0, 1);
        return black;
    }
    return renderMediaFrame(p, *ref, sec, w, h);
}

namespace {
// The reference's pixel under picture pixel (x, y), sampled to the picture's size.
inline const float* referencePixel(const Image& reference, const Image& picture, int x, int y) {
    const int rx = reference.width == picture.width ? x : std::min(reference.width - 1, int((x + 0.5) * reference.width / picture.width));
    const int ry = reference.height == picture.height ? y : std::min(reference.height - 1, int((y + 0.5) * reference.height / picture.height));
    return reference.row(ry) + 4 * size_t(rx);
}
}  // namespace

void conformDifference(Image& picture, const Image& reference) {
    if (picture.width <= 0 || picture.height <= 0 || reference.width <= 0 || reference.height <= 0) return;
    for (int y = 0; y < picture.height; ++y) {
        float* o = picture.row(y);
        for (int x = 0; x < picture.width; ++x, o += 4) {
            const float* r = referencePixel(reference, picture, x, y);
            for (int c = 0; c < 3; ++c) o[c] = std::min(1.0f, 2.0f * std::fabs(o[c] - r[c]));
            o[3] = 1;
        }
    }
}

void conformWipe(Image& picture, const Image& reference, double split) {
    if (picture.width <= 0 || picture.height <= 0 || reference.width <= 0 || reference.height <= 0) return;
    const int to = std::clamp(int(std::lround(std::clamp(split, 0.0, 1.0) * picture.width)), 0, picture.width);
    for (int y = 0; y < picture.height; ++y) {
        float* o = picture.row(y);
        for (int x = 0; x < to; ++x, o += 4) {
            const float* r = referencePixel(reference, picture, x, y);
            for (int c = 0; c < 4; ++c) o[c] = r[c];
        }
    }
}

}  // namespace montage
