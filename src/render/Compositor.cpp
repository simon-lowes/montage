#include "Compositor.h"

#include <optional>

#include "AdaptiveHdr.h"
#include "CleanPlate.h"
#include "GrainMatch.h"
#include "TrimPasses.h"
#include "OGraf.h"
#include "Ofx.h"

#include "core/Numbers.h"
#include "core/StageTimes.h"
#include "core/ColorGroups.h"
#include "core/FilmCount.h"
#include "core/CompositeGraph.h"
#include "core/ShaderProgram.h"
#include "core/Expression.h"
#include "core/GradeGraph.h"
#include "GradeGraph.h"
#include "core/Automation.h"

#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QTransform>
#include <algorithm>
#include <functional>
#include <string_view>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <map>
#include <mutex>
#include <set>
#include <locale>
#include <sstream>
#include <thread>
#include <tuple>

#include "AudioFx.h"
#include "audio/PluginHost.h"
#include "audio/Upmix.h"
#include "ColorSpace.h"
#include "CompositeRender.h"
#include "Exporter.h"
#include "Fdl.h"
#include "GpuCompositor.h"
#include "PaintFx.h"
#include "Processing.h"
#include "SurfaceTrack.h"
#include "VolumeMask.h"
#include "Restoration.h"
#include "FilmScan.h"
#include "FrameRepair.h"
#include "Particles.h"
#include "Retime.h"
#include "media/Tracking.h"
#include "media/FrameTiming.h"
#include "Shapes.h"
#include "Title3D.h"
#include "ShapeLayers.h"
#include "ShapeRaster.h"
#include "Titles.h"
#include "Layer3D.h"
#include "ModelClip.h"
#include "TemporalFx.h"
#include "VideoDenoise.h"
#include "audio/DialogueAlign.h"
#include "audio/ElasticAudio.h"
#include "audio/PluginEffect.h"
#include "audio/RoomResponse.h"
#include "audio/SpeechCleanup.h"
#include "audio/TimeStretch.h"
#include "core/ProjectIO.h"
#include "core/AudioDescription.h"
#include "core/Bleep.h"
#include "core/ClipAnimation.h"
#include "render/Spherical.h"
#include "render/AudioReactive.h"
#include "core/EditOps.h"
#include "core/MaskPath.h"
#include "core/ShapeContents.h"
#include "core/GraphicsTemplate.h"
#include "core/Effects.h"
#include "core/Surround.h"
#include "core/History.h"
#include "core/WideRegisters.h"
#include "media/MediaPool.h"
#include "media/Sample4.h"
#include "media/Sofa.h"
#include "media/Proxy.h"
#include "media/Relink.h"
#include "media/DepthMap.h"
#include "media/VideoDepth.h"
#include "RenderCache.h"
#include "SkyReplace.h"
#include "media/Matting.h"
#include "media/Faces.h"
#include "media/FaceMesh.h"
#include "media/FaceMotion.h"
#include "media/LipSync.h"
#include "media/MotionDeblur.h"
#include "media/Rife.h"
#include "media/SuperScale.h"
#include "core/Interpretation.h"
#include "media/DeepImage.h"
#include "media/Exr.h"
#include "render/SurfaceInputs.h"

namespace montage {

namespace {

constexpr int kMaxDepth = 8;

}  // namespace

Image renderGenerator(const Effect& g, FrameTime t, int w, int h, double scale, FrameTime duration, double fps) {
    Image img(w, h);
    if (g.type == "color") {
        img.fill(float(g.p("color.r", t)), float(g.p("color.g", t)), float(g.p("color.b", t)),
                 float(std::clamp(g.p("alpha", t, 100) / 100.0, 0.0, 1.0)));
    } else if (g.type == "gradient") {
        float a[3] = {float(g.p("color_a.r", t)), float(g.p("color_a.g", t)), float(g.p("color_a.b", t))};
        float b[3] = {float(g.p("color_b.r", t)), float(g.p("color_b.g", t)), float(g.p("color_b.b", t))};
        double ang = g.p("angle", t, 90) * M_PI / 180.0;
        bool radial = g.p("shape", t) > 0.5;
        float dx = float(std::cos(ang)), dy = float(std::sin(ang));
        float ext = 0.5f * (std::fabs(dx) + std::fabs(dy));
        parallelRows(h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < w; ++x) {
                    float nx = (x + 0.5f) / w - 0.5f, ny = (y + 0.5f) / h - 0.5f;
                    float u = radial ? std::min(1.0f, std::sqrt(nx * nx + ny * ny) / 0.7071f)
                                     : std::clamp((nx * dx + ny * dy + ext) / (2 * ext), 0.0f, 1.0f);
                    float* p = img.at(x, y);
                    for (int c = 0; c < 3; ++c) p[c] = a[c] + (b[c] - a[c]) * u;
                    p[3] = 1;
                }
        });
    } else if (g.type == "bars") {
        static const float top[7][3] = {{.75f, .75f, .75f}, {.75f, .75f, 0}, {0, .75f, .75f}, {0, .75f, 0},
                                        {.75f, 0, .75f},    {.75f, 0, 0},    {0, 0, .75f}};
        static const float mid[7][3] = {{0, 0, .75f}, {0, 0, 0}, {.75f, 0, .75f}, {0, 0, 0},
                                        {0, .75f, .75f}, {0, 0, 0}, {.75f, .75f, .75f}};
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                int bar = std::min(6, x * 7 / std::max(1, w));
                const float* c;
                static const float bottom[4][3] = {{0, .13f, .3f}, {1, 1, 1}, {.2f, 0, .42f}, {.03f, .03f, .03f}};
                if (y < h * 2 / 3) c = top[bar];
                else if (y < h * 3 / 4) c = mid[bar];
                else c = bottom[std::min(3, x * 4 / std::max(1, w))];
                float* p = img.at(x, y);
                p[0] = c[0];
                p[1] = c[1];
                p[2] = c[2];
                p[3] = 1;
            }
    } else if (g.type == "title") {
        return renderTitle(g, t, w, h, scale, duration, fps);
    } else if (g.type == "shape") {
        return renderShape(g, t, w, h, scale, fps);
    } else if (g.type == "title3d") {
        return renderTitle3D(g, t, w, h, scale, duration, fps);
    } else if (g.type == "particles") {
        // (Clips draw it through clipSource, which knows the sequence's size.)
        return renderParticles(g, t, w, h, std::max(1, int(std::lround(w / scale))), std::max(1, int(std::lround(h / scale))), fps);
    } else if (g.type == "ofx") {
        // An OpenFX generator plug-in (render/Ofx.h); nothing when it fails.
        Image made;
        if (ofx::renderGenerator(g, double(t), w, h, scale, made, nullptr, &currentWorkingSpace()) && made.width == w && made.height == h) return made;
    }
    // (OGraf graphics are drawn by clipLayer: they need the sequence's size.)
    return img;
}

namespace {

// The picture of a clip whose file is gone: "Media Offline" on red, as the other editors show it.
Frame16Ptr offlineSlate(int w, int h) {
    static std::mutex m;
    static Frame16Ptr last;
    std::lock_guard lock(m);
    if (last && last->width == w && last->height == h) return last;
    QImage qi(std::max(1, w), std::max(1, h), QImage::Format_RGBA8888);
    qi.fill(QColor(0x8c, 0x12, 0x12));
    {
        QPainter pa(&qi);
        pa.setRenderHint(QPainter::TextAntialiasing);
        QFont f;
        f.setPixelSize(std::max(6, qi.height() / 12));
        f.setBold(true);
        pa.setFont(f);
        pa.setPen(Qt::white);
        pa.drawText(qi.rect(), Qt::AlignCenter, QStringLiteral("Media Offline"));
    }
    auto fr = std::make_shared<Frame16>();
    fr->width = qi.width();
    fr->height = qi.height();
    fr->px.resize(size_t(fr->width) * size_t(fr->height) * 4);
    for (int y = 0; y < fr->height; ++y) {
        const uchar* s = qi.constScanLine(y);
        uint16_t* d = fr->px.data() + size_t(y) * size_t(fr->width) * 4;
        for (int x = 0; x < fr->width * 4; ++x) d[x] = uint16_t(s[x] * 257);
    }
    last = fr;
    return last;
}

struct Geometry {
    double mw = 1, mh = 1;  // media logical size (pixels)
    double sx = 1, sy = 1;  // total scale (media px -> sequence px), may be negative for flips
    double rot = 0;         // radians
    double px = 0, py = 0;  // position offset (sequence px)
    double ax = 0, ay = 0;  // anchor offset (media px)
    double cl = 0, cr = 0, ct = 0, cb = 0;  // crop fractions
    double opacity = 1;
};

// Clips whose compositing graph (core/CompositeGraph.h) is being drawn on this thread: inside it, such a clip (taken as
// an input, or seen on a track another input shows) is drawn as it comes, so no graph draws itself again.
thread_local std::vector<Id> tCompositing;
bool compositeShown(const Clip& c) {
    return !c.composite.empty() && std::find(tCompositing.begin(), tCompositing.end(), c.id) == tCompositing.end();
}
Image compositeLayer(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o, bool* displayReferred);  // (below)

// Sequence pixels to this image's pixels, for pixel-sized effect parameters.
double effectPixelScale(const Clip& c, FrameTime lt, double sx, double mw, int srcWidth) {
    const double fitX = std::fabs(sx) / std::max(1e-9, std::fabs(c.motion.p("scale", lt, 100) / 100.0 *
                                                                 c.motion.p("scale_x", lt, 100) / 100.0));
    return srcWidth / std::max(1.0, mw * fitX);
}

}  // namespace

// The clip's effects that take part, in order: its own that are on and outside its grade graph or in a node of it that
// is on and feeds the output, and then the effects of the shared nodes it shows there. Effects that work on the picture
// as it comes (Video NR, Super Scale, Motion Deblur, Reframe 360, Redact Faces, Stereo 3D, Motion Blur, Deflicker)
// run there, before the graph, whichever of its nodes holds them; a node switched off or left out turns them off too.
std::vector<const Effect*> liveEffects(const Sequence& seq, const Clip& c) {
    std::vector<const Effect*> out;
    if (c.grade.empty()) {
        for (const Effect& e : c.effects)
            if (e.enabled) out.push_back(&e);
        return out;
    }
    const std::vector<int> order = gradeOrder(c.grade);
    auto live = [&](int key) {
        if (std::find(order.begin(), order.end(), key) == order.end()) return false;
        const GradeNode* n = findGradeNode(c.grade, key);
        return n && n->enabled;
    };
    for (const Effect& e : c.effects)
        if (e.enabled && (e.node == 0 || live(e.node))) out.push_back(&e);
    for (int key : order)
        if (const GradeNode* n = findGradeNode(c.grade, key); n && n->enabled && n->shared)
            if (const SharedNode* sn = findSharedNode(seq, n->shared))
                for (const Effect& e : sn->effects)
                    if (e.enabled) out.push_back(&e);
    return out;
}

namespace {

const Effect* enabledEffect(const Sequence& seq, const Clip& c, const char* type) {
    if (c.grade.empty()) {  // (the common case, without building a list)
        for (const Effect& e : c.effects)
            if (e.enabled && e.type == type) return &e;
        return nullptr;
    }
    for (const Effect* e : liveEffects(seq, c))
        if (e->type == type) return e;
    return nullptr;
}

const Effect* superScaleEffect(const Sequence& seq, const Clip& c) {
    return enabledEffect(seq, c, "super_scale");
}

// The last few Super Scale results, by what went in (sampled) and the size asked for: a paused or
// repainted frame is not run through the model again.
bool cachedSuperScale(const Image& in, int w, int h, double strength, Image& out) {
    uint64_t key = 1469598103934665603ULL;
    auto mix = [&](uint64_t v) { key = (key ^ v) * 1099511628211ULL; };
    mix(uint64_t(in.width)), mix(uint64_t(in.height)), mix(uint64_t(w)), mix(uint64_t(h)), mix(uint64_t(std::lround(strength * 1000)));
    const size_t step = std::max<size_t>(1, in.px.size() / 8192);
    for (size_t i = 0; i < in.px.size(); i += step) {
        uint32_t bits;
        std::memcpy(&bits, &in.px[i], 4);
        mix(bits);
    }
    static std::mutex m;
    static std::deque<std::pair<uint64_t, std::shared_ptr<const Image>>> cache;
    {
        std::lock_guard lock(m);
        for (const auto& [k, img] : cache)
            if (k == key) {
                out = *img;
                return true;
            }
    }
    Image result;
    if (!superScale(in, w, h, result, strength)) return false;
    auto shared = std::make_shared<const Image>(result);
    std::lock_guard lock(m);
    cache.emplace_front(key, shared);
    if (cache.size() > 2) cache.pop_back();
    out = std::move(result);
    return true;
}

// Motion Deblur's last results at full strength, by every pixel that went in (a strength change or a key mixes them again
// without the model), up to a few hundred megabytes. With `run` false only a result already made is given.
bool cachedDeblur(const Image& in, bool run, const std::atomic<bool>* cancel, Image& out, std::string* error) {
    const uint64_t key = std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(in.px.data()), in.px.size() * sizeof(float))) ^
                         (uint64_t(in.width) << 32 | uint64_t(in.height));
    static std::mutex m;
    static std::deque<std::pair<uint64_t, std::shared_ptr<const Image>>> cache;
    auto find = [&] {
        std::lock_guard lock(m);
        for (const auto& [k, img] : cache)
            if (k == key && img->width == in.width && img->height == in.height) {
                out = *img;
                return true;
            }
        return false;
    };
    if (find()) return true;
    if (!run) return false;
    // One run at a time, so two views asking for the same frame wait for the first rather than both running it.
    static std::mutex running;
    std::lock_guard one(running);
    if (find()) return true;
    Image result;
    if (!motionDeblur(in, result, 1.0, error, cancel)) return false;
    auto shared = std::make_shared<const Image>(result);
    std::lock_guard lock(m);
    cache.emplace_front(key, shared);
    size_t bytes = 0, keep = 0;
    for (const auto& [k, img] : cache) {
        bytes += img->px.size() * sizeof(float);
        if (keep >= 2 && bytes > (size_t(384) << 20)) break;
        ++keep;
    }
    cache.resize(keep);
    out = std::move(result);
    return true;
}

// Motion Deblur on a clip's source picture (render/MotionDeblur.h): in deliveries and previews rendered ahead the model
// runs; views that cannot wait (playback, scrubbing, thumbnails) take a result already made, else go without (noted as
// not final). A missing model leaves it out, which a delivery reports.
void applyMotionDeblur(const Effect& e, FrameTime lt, const RenderOptions& o, Image& src) {
    const double strength = std::clamp(e.p("strength", lt, 100) / 100, 0.0, 1.0);
    if (src.empty() || strength <= 0) return;
    if (!deblurAvailable() || !deblurModel().installed()) {
        if (o.issues && o.highQuality) o.issues->note("Motion Deblur needs its model: add the effect once in the app or run scripts/fetch-models.sh");
        return;
    }
    Image sharp;
    std::string why;
    if (!cachedDeblur(src, o.highQuality || o.slowEffects, o.cancel, sharp, &why)) {
        if (o.issues) o.issues->note(why.empty() ? "Motion Deblur is shown once the frames are rendered (Render In to Out)" : why);
        return;
    }
    if (strength < 1)
        for (size_t i = 0; i < sharp.px.size(); ++i) sharp.px[i] = src.px[i] + (sharp.px[i] - src.px[i]) * float(strength);
    src = std::move(sharp);
}

// A Grain Match on the clip set to Replace Grain (any of them, the first such).
const Effect* replacingGrain(const Sequence& seq, const Clip& c) {
    auto replaces = [](const Effect& e) { return e.type == "grain_match" && std::lround(e.p("mode", 0, 0)) == 1; };
    if (c.grade.empty()) {
        for (const Effect& e : c.effects)
            if (e.enabled && replaces(e)) return &e;
        return nullptr;
    }
    for (const Effect* e : liveEffects(seq, c))
        if (replaces(*e)) return e;
    return nullptr;
}

const Effect* denoiseEffect(const Sequence& seq, const Clip& c) {
    if (const Effect* e = enabledEffect(seq, c, "video_denoise")) return e;
    // Grain Match's Replace Grain: the plate's own grain taken out first, as Video Noise Reduction does by default.
    if (replacingGrain(seq, c)) {
        static const Effect standard = [] {
            Effect e = makeEffect("video_denoise", 0);
            e.params["frames"] = double(kReplaceGrainFrames);
            return e;
        }();
        return &standard;
    }
    return nullptr;
}

// Grain Match's Replace Grain, when it takes the plate's grain out (the clip has no Video Noise Reduction of its own).
const Effect* replaceGrainEffect(const Sequence& seq, const Clip& c) {
    if (enabledEffect(seq, c, "video_denoise")) return nullptr;
    return replacingGrain(seq, c);
}

// Lip Sync's sound: what its track (every track not muted, when none is named) plays over 30 s stretch `segment` from the
// clip's start, at 16 kHz, each clip over its own span.
std::vector<float> lipSyncSound(const Project& p, const Sequence& seq, const Clip& c, int track, int64_t segment) {
    const double from = double(c.start) + double(segment) * kLipSyncSegment / kLipSyncRate * seq.fpsValue();
    return trackSoundFrom(p, seq, track, from, kLipSyncSegment, kLipSyncRate);
}

uint64_t soundHash(const std::vector<float>& sound) {
    return std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(sound.data()), sound.size() * sizeof(float)));
}

// Whisper's encoding of a stretch of sound, kept by its content for the few stretches last used.
std::shared_ptr<const std::vector<float>> lipSyncFeatures(const std::vector<float>& sound, uint64_t key, std::string* error) {
    static std::mutex m;
    static std::deque<std::pair<uint64_t, std::shared_ptr<const std::vector<float>>>> cache;
    {
        std::lock_guard lock(m);
        for (const auto& [k, f] : cache)
            if (k == key) return f;
    }
    auto features = std::make_shared<std::vector<float>>();
    if (!lipSyncEncodeSound(sound, *features, error)) return nullptr;
    std::lock_guard lock(m);
    cache.emplace_front(key, features);
    if (cache.size() > 6) cache.pop_back();
    return features;
}

// Lip Sync on a clip's source picture (media/LipSync.h): the largest face's mouth (or every face's, each from its own
// track) drawn again to speak the chosen track's sound. Like Motion Deblur it takes seconds a frame, so it runs in
// deliveries and previews rendered ahead, and other views take a result already made (by the picture, the sound its
// window draws on, the frame and the settings) or go without. Smoothed, each face's mesh is steadied by its meshes on
// the source frames either side (`around(d)`: the source picture d frames on, empty where there is none).
void applyLipSync(const Project& p, const Sequence& seq, const Clip& c, const Effect& e, FrameTime lt, const RenderOptions& o, Image& src,
                  const std::function<Image(int)>& around = {}) {
    const double amount = std::clamp(e.p("amount", lt, 100) / 100, 0.0, 1.0);
    if (src.empty() || amount <= 0) return;
    const bool every = std::lround(e.p("faces", lt, 0)) == 1;
    // (each frame's window and those of the frames either side, the nearer weighing more)
    const int smooth = std::clamp(int(std::lround(e.p("smooth", lt, 0))), 0, 4);
    // Each face's track, by its order from the left (the first's for the rest).
    std::vector<int> tracks;
    for (int k = 0; k < (every ? 4 : 1); ++k) tracks.push_back(lipSyncTrack(seq, lipSyncTrackId(e, k)));
    // (every track deleted: nothing to speak; with Every Face, the faces whose tracks remain still speak)
    if (std::none_of(tracks.begin(), tracks.end(), [](int t) { return t >= 0; })) return;
    if (!lipSyncAvailable() || !lipSyncModel().installed() || !faceModel().installed() || !faceMeshModel().installed()) {
        if (o.issues && o.highQuality) o.issues->note("Lip Sync needs its models: add the effect once in the app or run scripts/fetch-models.sh --lipsync");
        return;
    }
    const double fps = std::max(1.0, seq.fpsValue());
    const bool run = o.highQuality || o.slowEffects;
    // The stretches of sound the frames' windows draw on (whisper hears each whole), for each track spoken.
    int64_t first = 0, last = 0, from = 0, to = 0;
    lipSyncSegments(smooth > 0 ? std::max<int64_t>(0, lt - smooth) : lt, fps, first, to);
    lipSyncSegments(lt + smooth, fps, from, last);
    std::vector<int> heard(tracks);
    std::sort(heard.begin(), heard.end());
    heard.erase(std::unique(heard.begin(), heard.end()), heard.end());
    std::erase_if(heard, [](int t) { return t < 0; });
    std::map<std::pair<int, int64_t>, std::pair<std::vector<float>, uint64_t>> sounds;
    uint64_t key = std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(src.px.data()), src.px.size() * sizeof(float)));
    for (int t : heard)
        for (int64_t s = first; s <= last; ++s) {
            std::vector<float> sound = lipSyncSound(p, seq, c, t, s);
            const uint64_t h = soundHash(sound);
            key = key * 1000003u ^ h;
            sounds.emplace(std::make_pair(t, s), std::make_pair(std::move(sound), h));
        }
    key = key * 1000003u ^ std::hash<int64_t>{}(lt);
    key = key * 1000003u ^ std::hash<double>{}(fps);
    key = key * 1000003u ^ std::hash<double>{}(amount) ^ (uint64_t(src.width) << 32 | uint64_t(src.height));
    if (every || smooth > 0) {
        key = key * 1000003u ^ uint64_t(smooth * 2 + int(every));
        for (int t : tracks) key = key * 1000003u ^ uint64_t(t + 1);
    }
    static std::mutex m;
    static std::deque<std::pair<uint64_t, std::shared_ptr<const Image>>> cache;
    auto find = [&] {
        std::lock_guard lock(m);
        for (const auto& [k, img] : cache)
            if (k == key && img->width == src.width && img->height == src.height) {
                src = *img;
                return true;
            }
        return false;
    };
    if (find()) return;
    if (!run) {
        if (o.issues) o.issues->note("Lip Sync is shown once the frames are rendered (Render In to Out)");
        return;
    }
    static std::mutex running;  // (one at a time: two views asking for a frame wait for the first)
    std::lock_guard one(running);
    if (find()) return;
    std::string why;
    std::map<std::pair<int, int64_t>, std::shared_ptr<const std::vector<float>>> segments;
    for (const auto& [at, sound] : sounds) {
        std::shared_ptr<const std::vector<float>> f = lipSyncFeatures(sound.first, sound.second, &why);
        if (!f) {
            if (o.issues) o.issues->note(why.empty() ? std::string("Lip Sync could not hear the sound") : why);
            return;
        }
        segments.emplace(at, std::move(f));
    }
    const int64_t perSegment = int64_t(kLipSyncSegment) / kLipSyncRate * kLipSyncFeatureRate;
    std::map<int, std::vector<float>> windows;
    for (int t : heard) {
        auto feature = [&](int64_t j) -> const float* {
            const auto it = segments.find({t, j / perSegment});
            return it == segments.end() ? nullptr : it->second->data() + size_t(j % perSegment) * kLipSyncLayers * kLipSyncWidth;
        };
        std::vector<float> window = lipSyncWindow(lt, fps, feature);
        if (smooth > 0) {
            double total = smooth + 1;
            for (float& v : window) v *= float(smooth + 1);
            for (int d = -smooth; d <= smooth; ++d) {
                if (d == 0 || lt + d < 0) continue;
                const std::vector<float> beside = lipSyncWindow(lt + d, fps, feature);
                const float w = float(smooth + 1 - std::abs(d));
                for (size_t i = 0; i < window.size() && i < beside.size(); ++i) window[i] += w * beside[i];
                total += w;
            }
            for (float& v : window) v = float(v / total);
        }
        windows.emplace(t, std::move(window));
    }
    if (o.cancel && o.cancel->load()) return;
    Image out = src;
    std::shared_ptr<const std::vector<FaceBox>> faces = cachedFaces(src);
    if (faces && !faces->empty())
        if (std::shared_ptr<const std::vector<FaceMesh>> meshes = cachedFaceMeshes(src, *faces)) {
            if (smooth > 0 && around) {
                std::vector<std::vector<FaceMesh>> frames;
                for (int d = -smooth; d <= smooth; ++d) {
                    if (d == 0) {
                        frames.push_back(*meshes);
                        continue;
                    }
                    const Image beside = around(d);
                    std::shared_ptr<const std::vector<FaceBox>> nf = beside.width == src.width && beside.height == src.height ? cachedFaces(beside) : nullptr;
                    std::shared_ptr<const std::vector<FaceMesh>> nm = nf && !nf->empty() ? cachedFaceMeshes(beside, *nf) : nullptr;
                    frames.push_back(nm ? *nm : std::vector<FaceMesh>{});
                }
                MeshSteadying steady;
                steady.radius = smooth;
                meshes = std::make_shared<const std::vector<FaceMesh>>(steadyFacesAt(frames, size_t(smooth), steady));
            }
            // The largest face (the one speaking, as a rule), or each from the left; one too small to draw counts as none.
            std::vector<LipSyncBox> boxes;
            for (const FaceMesh& f : *meshes) boxes.push_back(lipSyncBox(f, src.width, src.height));
            const std::vector<int> drawn = lipSyncFaces(boxes, every);
            for (size_t k = 0; k < drawn.size(); ++k) {
                const int t = tracks[k < tracks.size() ? k : 0];
                if (t < 0) continue;  // (that face's track deleted)
                if (!lipSyncFace(out, (*meshes)[size_t(drawn[k])], windows[t], amount, &why, o.cancel)) {
                    if (o.issues && !(o.cancel && o.cancel->load())) o.issues->note(why);
                    return;
                }
            }
        }
    if (o.cancel && o.cancel->load()) return;
    auto shared = std::make_shared<const Image>(out);
    {
        std::lock_guard lock(m);
        cache.emplace_front(key, shared);
        size_t bytes = 0, keep = 0;
        for (const auto& [k, img] : cache) {
            bytes += img->px.size() * sizeof(float);
            if (keep >= 2 && bytes > (size_t(384) << 20)) break;
            ++keep;
        }
        cache.resize(keep);
    }
    src = std::move(out);
}

// Deflicker's per-frame brightness, kept by media, size and frame: playing on needs one new frame's worth.
bool cachedTileStats(const std::string& key, TileStats& out, const std::function<bool(TileStats&)>& make) {
    static std::mutex m;
    static std::deque<std::pair<std::string, TileStats>> cache;
    {
        std::lock_guard lock(m);
        for (const auto& [k, v] : cache)
            if (k == key) {
                out = v;
                return true;
            }
    }
    if (!make(out)) return false;
    std::lock_guard lock(m);
    cache.emplace_front(key, out);
    if (cache.size() > 256) cache.pop_back();
    return true;
}

// Video Noise Reduction on the source frame, under the effect's mask if it has one.
void applyDenoise(const Effect& e, FrameTime lt, Image& src, const std::vector<Image>& around, const std::vector<MotionFn>& motion,
                  double pixelScale, double sourceSeconds) {
    DenoiseSettings ds;
    ds.motion = e.p("motion", lt, 1) > 0.5;
    ds.temporal = std::max(0.0, e.p("temporal", lt, 1));
    ds.spatialLuma = e.p("luma", lt, 0.25);
    ds.spatialChroma = e.p("chroma", lt, 0.6);
    ds.noise = std::max(0.0, e.p("noise", lt, 0)) / 100;
    ds.blend = e.p("blend", lt, 0);
    std::vector<const Image*> nb;
    for (const Image& im : around) nb.push_back(&im);
    if (!hasMask(e, lt)) {
        src = denoiseFrame(src, nb, ds, motion);
        return;
    }
    const std::vector<float> matte = effectMatte(e, lt, src, pixelScale, sourceSeconds);
    if (e.p("mask.show", lt) > 0.5) {
        for (size_t i = 0; i < matte.size(); ++i) {
            float* q = &src.px[i * 4];
            q[0] = q[1] = q[2] = matte[i] * q[3];
        }
        return;
    }
    const Image clean = denoiseFrame(src, nb, ds, motion);
    for (size_t i = 0; i < matte.size() && i * 4 < src.px.size(); ++i)
        for (int k = 0; k < 4; ++k) src.px[i * 4 + size_t(k)] += (clean.px[i * 4 + size_t(k)] - src.px[i * 4 + size_t(k)]) * matte[i];
}

// Replace Grain's taking the plate's grain out (render/GrainMatch removeGrain), within the Grain Match's mask when it has one.
// (`space` the picture's; `measured` the one its grain was measured in, the sequence's)
void applyRemoveGrain(const Effect& e, FrameTime lt, Image& src, const std::vector<const Image*>& around, const std::vector<MotionFn>& motion,
                      const ColorSpace& space, const ColorSpace& measured, double pixelScale, double sourceSeconds) {
    Image clean = removeGrain(src, around, motion, space, grainProfileIn(effectGrainProfile(e), measured, space));
    // (Detail kept: that much of what was taken out goes back; Grain Match puts back less grain for it.)
    if (const float detail = float(std::clamp(e.p("detail", lt, 0) / 100, 0.0, 1.0)); detail > 0)
        for (size_t i = 0; i < clean.px.size() && i < src.px.size(); ++i) clean.px[i] += (src.px[i] - clean.px[i]) * detail;
    if (!hasMask(e, lt)) {
        src = clean;
        return;
    }
    const std::vector<float> matte = effectMatte(e, lt, src, pixelScale, sourceSeconds);
    for (size_t i = 0; i < matte.size() && i * 4 < src.px.size(); ++i)
        for (int k = 0; k < 4; ++k) src.px[i * 4 + size_t(k)] += (clean.px[i * 4 + size_t(k)] - src.px[i * 4 + size_t(k)]) * matte[i];
}

// A transform's settings at clip-local frame lt (or, between frames, at `at`), as geometryFor reads them.
template <class Read>
Geometry geometryReading(const Read& P, double mw, double mh, int SW, int SH);

Geometry geometryFor(const Effect& motion, FrameTime lt, double mw, double mh, int SW, int SH) {
    return geometryReading([&](const char* n, double def) { return motion.p(n, lt, def); }, mw, mh, SW, SH);
}

template <class Read>
Geometry geometryReading(const Read& P, double mw, double mh, int SW, int SH) {
    Geometry g;
    g.mw = std::max(1.0, mw);
    g.mh = std::max(1.0, mh);
    int fit = int(P("fit", 0));
    double fx = 1, fy = 1;
    switch (fit) {
        case 0: fx = fy = std::min(SW / g.mw, SH / g.mh); break;
        case 1: fx = fy = std::max(SW / g.mw, SH / g.mh); break;
        case 2: fx = SW / g.mw; fy = SH / g.mh; break;
        default: break;
    }
    double s = P("scale", 100) / 100.0;
    g.sx = fx * s * P("scale_x", 100) / 100.0;
    g.sy = fy * s * P("scale_y", 100) / 100.0;
    if (P("flip_h", 0) > 0.5) g.sx = -g.sx;
    if (P("flip_v", 0) > 0.5) g.sy = -g.sy;
    g.rot = P("rotation", 0) * M_PI / 180.0;
    g.px = P("pos_x", 0);
    g.py = P("pos_y", 0);
    g.ax = P("anchor_x", 0);
    g.ay = P("anchor_y", 0);
    g.cl = std::clamp(P("crop_left", 0) / 100.0, 0.0, 1.0);
    g.cr = std::clamp(P("crop_right", 0) / 100.0, 0.0, 1.0);
    g.ct = std::clamp(P("crop_top", 0) / 100.0, 0.0, 1.0);
    g.cb = std::clamp(P("crop_bottom", 0) / 100.0, 0.0, 1.0);
    g.opacity = std::clamp(P("opacity", 100) / 100.0, 0.0, 1.0);
    return g;
}

// Its animation presets on top of transform `g` at clip-local time `at`.
void animated(const Clip& c, double at, double fps, int SW, int SH, Geometry& g) {
    if (hasClipAnimation(c)) {
        const AnimationPose a = clipAnimationPose(c, at, fps);
        g.px += a.dx * SW;
        g.py += a.dy * SH;
        g.sx *= a.scale;
        g.sy *= a.scale;
        g.rot += a.rotation * M_PI / 180.0;
        g.opacity = std::clamp(g.opacity * a.opacity, 0.0, 1.0);
    }
}

// The clip's transform at clip-local frame lt with its animation presets on top (core/ClipAnimation.h).
Geometry clipGeometry(const Clip& c, FrameTime lt, double mw, double mh, int SW, int SH, double fps) {
    Geometry g = geometryFor(c.motion, lt, mw, mh, SW, SH);
    animated(c, double(lt), fps, SW, SH, g);
    return g;
}

// The same between frames, at clip-local time `at` (exactly clipGeometry's at a whole frame).
Geometry clipGeometryAt(const Clip& c, double at, double mw, double mh, int SW, int SH, double fps) {
    if (at == std::floor(at) && std::fabs(at) < 9e15) return clipGeometry(c, FrameTime(at), mw, mh, SW, SH, fps);
    Geometry g = geometryReading([&](const char* n, double def) { return c.motion.pAt(n, at, def); }, mw, mh, SW, SH);
    animated(c, at, fps, SW, SH, g);
    return g;
}

// Layers placed by their transforms (each time through a transform's shutter counted), for tests.
std::atomic<uint64_t> gTransformDraws{0};
std::atomic<uint64_t> gTitleParts{0}, gLayerParts{0};

// The transforms a clip's layer is drawn at through its transform's shutter (Motion Blur on the transform), `g` being
// its transform at its frame lt (any offset the compositor gave it, as Stereo 3D's, kept at every time): none when its
// motion blur is off or it does not move or change while the shutter is open, so it is drawn once. The samples are its
// own number, or (adaptive) one for each output pixel the farthest-moving corner of the layer travels, 2 to 64.
std::vector<Geometry> shutterGeometries(const Sequence& seq, const Clip& c, FrameTime lt, const Geometry& g, double mw, double mh, double scale) {
    const Effect& m = c.motion;
    if (m.empty() || m.p("motion_blur", lt, 0) <= 0.5 || motionBlurOff()) return {};
    const double open = std::clamp(m.p("shutter", lt, 180), 0.0, 720.0) / 360;
    if (!(open > 0)) return {};
    const double phase = std::clamp(m.p("shutter_phase", lt, 0), -360.0, 360.0) / 360;
    const int SW = seq.width, SH = seq.height;
    const double fps = seq.fpsValue();
    const Geometry here = clipGeometry(c, lt, mw, mh, SW, SH, fps);
    auto at = [&](double f) {  // f across the shutter, 0 to 1
        Geometry x = clipGeometryAt(c, double(lt) + phase + open * (f - 0.5), mw, mh, SW, SH, fps);
        x.px += g.px - here.px, x.py += g.py - here.py;
        return x;
    };
    auto same = [](const Geometry& a, const Geometry& b) {
        return a.sx == b.sx && a.sy == b.sy && a.rot == b.rot && a.px == b.px && a.py == b.py && a.ax == b.ax && a.ay == b.ay && a.cl == b.cl &&
               a.cr == b.cr && a.ct == b.ct && a.cb == b.cb && a.opacity == b.opacity;
    };
    // Where the layer's corners go (output pixels), followed through the shutter.
    auto corners = [&](const Geometry& x, std::array<std::array<double, 2>, 4>& out) {
        const double us[2] = {x.mw * x.cl, x.mw * (1 - x.cr)}, vs[2] = {x.mh * x.ct, x.mh * (1 - x.cb)};
        const double cr = std::cos(x.rot), sr = std::sin(x.rot);
        for (int k = 0; k < 4; ++k) {
            const double rx = (us[k & 1] - x.mw / 2 - x.ax) * x.sx, ry = (vs[k >> 1] - x.mh / 2 - x.ay) * x.sy;
            out[size_t(k)] = {(SW / 2.0 + x.px + rx * cr - ry * sr) * scale, (SH / 2.0 + x.py + rx * sr + ry * cr) * scale};
        }
    };
    constexpr int probes = 16;
    bool moves = false;
    double far = 0;
    std::array<double, 4> travelled{0, 0, 0, 0};
    std::array<std::array<double, 2>, 4> last;
    for (int i = 0; i <= probes; ++i) {
        const Geometry x = at(double(i) / probes);
        moves = moves || !same(x, g);
        std::array<std::array<double, 2>, 4> now;
        corners(x, now);
        if (i > 0)
            for (size_t k = 0; k < 4; ++k) travelled[k] += std::hypot(now[k][0] - last[k][0], now[k][1] - last[k][1]);
        last = now;
    }
    if (!moves) return {};
    for (double d : travelled) far = std::max(far, d);
    const long fixed = std::lround(m.p("samples", lt, 0));
    const int n = fixed > 0 ? int(std::clamp<long>(fixed, 2, 64)) : std::clamp(int(std::ceil(far - 1e-6)), 2, 64);
    std::vector<Geometry> out;
    for (int i = 0; i < n; ++i) out.push_back(at((i + 0.5) / n));
    return out;
}

// True when the layer maps one source pixel to one output pixel, unmoved,
// filling the output exactly at full opacity: it can be used as it is.
bool identityLayer(int width, int height, const Geometry& g, int SW, int SH, double scale) {
    const int W = std::max(1, int(std::lround(SW * scale))), H = std::max(1, int(std::lround(SH * scale)));
    if (width != W || height != H || g.opacity < 1 || g.rot != 0 || g.sx <= 0 || g.sy <= 0) return false;
    if (g.cl != 0 || g.cr != 0 || g.ct != 0 || g.cb != 0) return false;
    const double kx = width / g.mw, ky = height / g.mh;
    const double pxX = g.sx * scale / kx, pxY = g.sy * scale / ky;
    const double ox = (SW / 2.0 + g.px - (g.mw / 2 + g.ax) * g.sx) * scale;
    const double oy = (SH / 2.0 + g.py - (g.mh / 2 + g.ay) * g.sy) * scale;
    return std::fabs(pxX - 1) < 1e-6 && std::fabs(pxY - 1) < 1e-6 && std::fabs(ox) < 1e-3 && std::fabs(oy) < 1e-3;
}
bool identityLayer(const Image& src, const Geometry& g, int SW, int SH, double scale) {
    return identityLayer(src.width, src.height, g, SW, SH, scale);
}

// The part of the W x H output that a layer placed by `g` reaches (empty: none of it).
QRect placedArea(const Geometry& g, int SW, int SH, double scale) {
    const int W = std::max(1, int(std::lround(SW * scale))), H = std::max(1, int(std::lround(SH * scale)));
    const double us[2] = {g.mw * g.cl, g.mw * (1 - g.cr)}, vs[2] = {g.mh * g.ct, g.mh * (1 - g.cb)};
    if (g.sx == 0 || g.sy == 0 || g.opacity <= 0 || us[1] <= us[0] || vs[1] <= vs[0]) return {};
    const double cosr = std::cos(g.rot), sinr = std::sin(g.rot);
    double x0 = 1e300, x1 = -1e300, y0 = 1e300, y1 = -1e300;
    for (int k = 0; k < 4; ++k) {
        const double rx = (us[k & 1] - g.mw / 2 - g.ax) * g.sx, ry = (vs[k >> 1] - g.mh / 2 - g.ay) * g.sy;
        const double x = (SW / 2.0 + g.px + rx * cosr - ry * sinr) * scale, y = (SH / 2.0 + g.py + rx * sinr + ry * cosr) * scale;
        if (!std::isfinite(x) || !std::isfinite(y)) return QRect(0, 0, W, H);
        x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
    }
    // (Its edges are soft for half a pixel; two, so that no rounding matters.)
    const int left = int(std::clamp(std::floor(x0) - 2, 0.0, double(W))), right = int(std::clamp(std::ceil(x1) + 2, 0.0, double(W)));
    const int top = int(std::clamp(std::floor(y0) - 2, 0.0, double(H))), bottom = int(std::clamp(std::ceil(y1) + 2, 0.0, double(H)));
    return QRect(left, top, right - left, bottom - top);
}

// Draws `src` (which depicts the media at any resolution) as `g` places it on the output of W x H (sequence size *
// scale), and gives that output's `area`.
Image transformLayer(const Image& src, const Geometry& g, int SW, int SH, double scale, const QRect& area) {
    Image out(std::max(0, area.width()), std::max(0, area.height()));
    if (out.empty() || src.empty() || g.sx == 0 || g.sy == 0 || g.opacity <= 0) return out;
    const int left = area.x(), top = area.y();
    const double kx = src.width / g.mw, ky = src.height / g.mh;  // media px -> image px
    const double cosr = std::cos(g.rot), sinr = std::sin(g.rot);
    const double cxs = SW / 2.0 + g.px, cys = SH / 2.0 + g.py;
    const double u0 = g.mw * g.cl, u1 = g.mw * (1 - g.cr), v0 = g.mh * g.ct, v1 = g.mh * (1 - g.cb);
    if (u1 <= u0 || v1 <= v0) return out;
    const float op = float(g.opacity);
    bool axis = std::fabs(sinr) < 1e-9 && cosr > 0 && g.sx > 0 && g.sy > 0;
    // Fast path: axis aligned, uncropped, one source pixel per output pixel at
    // an integer offset (the common "clip fills the frame" case): copy rows.
    if (axis && g.cl == 0 && g.cr == 0 && g.ct == 0 && g.cb == 0) {
        double pxX = g.sx * scale / kx, pxY = g.sy * scale / ky;  // output pixels per image pixel
        double ox = (cxs - (g.mw / 2 + g.ax) * g.sx) * scale, oy = (cys - (g.mh / 2 + g.ay) * g.sy) * scale;
        if (std::fabs(pxX - 1) < 1e-6 && std::fabs(pxY - 1) < 1e-6 && std::fabs(ox - std::round(ox)) < 1e-3 &&
            std::fabs(oy - std::round(oy)) < 1e-3) {
            if (std::fabs(ox) > 1e8 || std::fabs(oy) > 1e8) return out;  // (far outside the frame, and past counting in ints)
            int dx = int(std::lround(ox)), dy = int(std::lround(oy));
            int x0 = std::max(left, dx), x1 = std::min(left + out.width, dx + src.width);
            if (x1 > x0)
                parallelRows(out.height, [&](int y0, int y1) {
                    for (int row = y0; row < y1; ++row) {
                        int sy = top + row - dy;
                        if (sy < 0 || sy >= src.height) continue;
                        const float* in = src.at(x0 - dx, sy);
                        float* o = out.at(x0 - left, row);
                        if (op >= 1.0f) std::copy(in, in + size_t(x1 - x0) * 4, o);
                        else
                            for (int i = 0; i < (x1 - x0) * 4; ++i) o[i] = in[i] * op;
                    }
                });
            return out;
        }
    }
    // Where an output pixel falls along the source, and how much of it the layer's two edges leave (for anti-aliased crop
    // and frame edges); coverage 0: none. Bilinear samples, clamped to the edge (coverage handles the borders).
    struct Sample {
        double coverage = 0;
        int a = 0, b = 0;
        float f = 0;
    };
    const double pxPerMediaX = std::fabs(g.sx) * scale, pxPerMediaY = std::fabs(g.sy) * scale;
    auto along = [](double u, double from, double to, double perMedia, double k, int size) {
        Sample s;
        if (!(u >= from - 1 && u <= to + 1)) return s;
        s.coverage = std::clamp((u - from) * perMedia + 0.5, 0.0, 1.0) * std::clamp((to - u) * perMedia + 0.5, 0.0, 1.0);
        const double i = u * k - 0.5;
        const int at = int(std::floor(i));
        s.f = float(i - at), s.a = std::clamp(at, 0, size - 1), s.b = std::clamp(at + 1, 0, size - 1);
        return s;
    };
    auto across = [&](double rx) { return along(rx / g.sx + g.mw / 2 + g.ax, u0, u1, pxPerMediaX, kx, src.width); };
    auto down = [&](double ry) { return along(ry / g.sy + g.mh / 2 + g.ay, v0, v1, pxPerMediaY, ky, src.height); };
    auto draw = [&](const Sample& x, const Sample& y, float* o) {
        const double cov = x.coverage * y.coverage;
        if (!(cov > 0)) return;
        store4(o, between4(src.at(x.a, y.a), src.at(x.b, y.a), src.at(x.a, y.b), src.at(x.b, y.b), x.f, y.f) * (op * float(cov)));
    };
    std::vector<Sample> columns;  // (upright, each column is the same on every row)
    if (axis)
        for (int X = 0; X < out.width; ++X) columns.push_back(across((left + X + 0.5) / scale - cxs));
    parallelRows(out.height, [&](int y0, int y1) {
        for (int row = y0; row < y1; ++row) {
            float* o = out.row(row);
            const double pys = (top + row + 0.5) / scale - cys;
            if (axis) {
                const Sample y = down(pys);
                if (y.coverage > 0)
                    for (const Sample& x : columns) draw(x, y, o), o += 4;
                continue;
            }
            for (int X = 0; X < out.width; ++X, o += 4) {
                const double pxs = (left + X + 0.5) / scale - cxs;
                const Sample x = across(pxs * cosr + pys * sinr);
                if (x.coverage > 0) draw(x, down(-pxs * sinr + pys * cosr), o);
            }
        }
    });
    return out;
}
Image transformLayer(const Image& src, const Geometry& g, int SW, int SH, double scale) {
    return transformLayer(src, g, SW, SH, scale, QRect(0, 0, std::max(1, int(std::lround(SW * scale))), std::max(1, int(std::lround(SH * scale)))));
}

// Size in pixels to decode/generate the clip's source at, given its geometry.
void sourceSize(const Geometry& g, double scale, int nativeW, int nativeH, int& w, int& h) {
    double wantW = g.mw * std::fabs(g.sx) * scale, wantH = g.mh * std::fabs(g.sy) * scale;
    // Rotated content needs a little more resolution than its axis-aligned footprint.
    w = int(std::ceil(std::min<double>(nativeW, std::max(1.0, wantW))));
    h = int(std::ceil(std::min<double>(nativeH, std::max(1.0, wantH))));
}

// Where a clip's analysed depth (media/VideoDepth.h) comes from: the video file it shows (for the right eye of stereo
// footage, that eye's picture, analysed on its own: the eyes' disparity puts things elsewhere in it) at a media time,
// and, for a view reframed from 360°, the view: the analysis is of the whole sphere, and the view's depth is its part.
struct ClipDepthSource {
    std::string path;  // "" none
    double seconds = -1;
    bool sphere = false;
    double yaw = 0, pitch = 0, roll = 0, fov = 0, span = 360;
    SphereView view = SphereView::Flat;
    double aspect = 1;  // the view's height over its width
};
ClipDepthSource clipDepthSource(const MediaItem& m, const Sequence& seq, const Clip& c, FrameTime lt, int eye, double seconds);
// The analysed depth of the picture the clip shows (null where there is none).
std::shared_ptr<const DepthMap> analysedClipDepth(const ClipDepthSource& s);

// A nested sequence's depth as its clips' are composited: at each pixel of its frame (w x h), the depth of the clips
// with an analysis, premultiplied by how much of the pixel they cover, and that cover; where they do not cover it
// (clips without one, or nothing), the still model's depth of the flattened picture shows.
struct NestedDepth {
    int width = 0, height = 0;
    std::vector<float> depth, cover;
};
std::shared_ptr<const NestedDepth> sequenceDepth(const Project& p, const Sequence& seq, FrameTime t, const RenderOptions& o, int w, int h);
// Its depth over `base` (the still model's of the flattened picture, null for none: 0 there).
std::shared_ptr<const DepthMap> nestedDepthOver(const NestedDepth& n, const DepthMap* base);

// A clip's picture as it comes (decoded, generated or rendered, through the effects that run on the source and the
// input transform into the working space), where it goes, and what its effects need to know of it.
struct ClipSource {
    FrameTime t = 0, lt = 0;  // (Stop Motion holds frames)
    Image src;
    // Or, when asked to leave it (`deferFrame`), a Shape layer's paints for the GPU to draw (render/ShapeRaster) ...
    std::shared_ptr<const ShapeRaster> shapes;
    std::shared_ptr<const gpu::SplatLayer> splats;  // ... or a splat clip's capture, worked out for the GPU to sort and blend ...
    // ... or the decoded frame and the space it is in: nothing ran on it yet but its source stage, if it has one: Film
    // Negative and Faded Colour Restore, their settings measured from the frame on the CPU, drawn by the GPU (the
    // uniforms of gpucolor.frag's 27, in the picture's own curve) and the same on the CPU (for a model's view).
    Frame16Ptr frame;
    const ColorSpace* frameSpace = nullptr;
    std::shared_ptr<const std::vector<float>> sourceUniforms;
    std::function<void(Image&)> sourceStage;
    // The frame's adaptive HDR metadata (render/AdaptiveHdr.h) when it changes how the frame enters the sequence.
    const AdaptiveHdr* adaptive = nullptr;
    const Effect* sourceCdl = nullptr;  // a CDL applied in the media's own space, before the input transform
    const Effect* sourceRgc = nullptr;  // the ACES gamut compression, likewise
    std::vector<const Effect*> sourceLooks;  // CDLs and LUTs made on the camera's picture (an AMF's looks), likewise
    double mw = 0, mh = 0;
    Geometry g;
    double sourceSeconds = -1;  // media time of the frame, for effects that follow the footage
    uint64_t sourceMedia = 0;   // and its media, and whether it was reframed from 360° (or is a right eye), for analyses made from it
    bool reframed = false;
    std::string sourcePath;     // the video file, for its analysed depth (media/VideoDepth.h); "" for any other picture
    ClipDepthSource depth;      // where the picture's analysed depth comes from (the file's, its right eye's, the sphere's)
    std::shared_ptr<const NestedDepth> nestedDepth;  // a nested sequence's: its clips' depths composited (sequenceDepth)
    std::string exrFile;        // the OpenEXR file the frame was read from (its Cryptomattes), "" for any other
    ofx::FrameFetch ofxFetch;   // the clip's source at other clip frames, for OpenFX plugins that ask (render/Ofx.h)
    ofx::InputResolver ofxInputs;  // the pictures OpenFX plugins' further inputs are connected to
    bool displayReferred = false;  // graded scene-referred, it came in through the inverse output transform
};

// A picture in `from` into a sequence graded scene-referred: a scene-referred one exactly, a display-referred one
// (graphics, video made for a display) as it shows on the display the frame is for, back through that display's output
// transform (so it comes out as it went in); into the working space, or with `light` the linear light it is composited in.
void intoGrading(Image& img, const ColorSpace& from, const SceneGrading& sg, bool light = false) {
    const ColorSpace& to = light ? *sg.linear : *sg.working;
    if (from.sceneReferred) {
        convertExactly(img, from, to);
        return;
    }
    convertColor(img, from, *sg.display, sg.peakNits);
    inverseOutputTransform(img, *sg.display, to, sg.peakNits, sg.kind);
}

// A picture in `from` into the space the sequence's clips are graded in (render/ColorSpace.h workingColorSpace); true
// when it came in display-referred, through the inverse output transform.
bool intoWorking(Image& img, const ColorSpace& from, const Sequence& seq, bool light = false) {
    if (const SceneGrading* sg = currentSceneGrading()) {
        intoGrading(img, from, *sg, light);
        return !from.sceneReferred;
    }
    convertColor(img, from, sequenceColorSpace(seq), seq.hdrPeakNits);
    return false;
}

// The input transform: a picture in its media's space into the sequence's working space, by its adaptive HDR metadata
// when it has some that matters there (true as intoWorking says).
bool inputTransform(Image& img, const ColorSpace& from, const AdaptiveHdr* adaptive, const Sequence& seq) {
    if (!adaptive) return intoWorking(img, from, seq);
    convertColorAdaptive(img, from, *adaptive, sequenceColorSpace(seq), seq.hdrPeakNits);
    return false;
}

// Graded scene-referred, a layer in the light it is composited in (or a clip's picture in the working space, `from`) as
// the frame's display shows it (what mattes, depth maps and the models that find people, faces and depth are made to
// read); else as it is.
Image asShown(Image img, const ColorSpace* from = nullptr) {
    if (const SceneGrading* sg = currentSceneGrading())
        outputTransform(img, from ? *from : *sg->linear, *sg->display, sg->peakNits, sg->kind, sg->exact);
    return img;
}

// The display a frame of `seq` is for: the one a scene-referred grade renders it for, else its delivery space.
const ColorSpace& frameDisplay(const Sequence& seq) {
    const SceneGrading* sg = currentSceneGrading();
    return sg ? *sg->display : sequenceColorSpace(seq);
}

// The metadata of a media file's frame at `seconds` that changes how it enters `seq` (not its proxy's, nor when its
// colour is interpreted by hand). Past the part of the file read on import it is waited for when the frame is final
// (`wait`: exports and frames rendered ahead), as effects that take seconds are; else a stand-in is noted in `issues`.
const AdaptiveHdr* clipAdaptiveHdr(const MediaItem& m, const std::string& path, double seconds, const Sequence& seq, bool wait,
                                   RenderIssues* issues) {
    if (m.kind != MediaKind::Video || path != m.path || !m.colorOverride.empty() || sceneReferredWorking(seq)) return nullptr;
    bool standIn = false;
    const AdaptiveHdr* md = adaptiveHdrAt(m, seconds, wait ? nullptr : &standIn);
    if (standIn && issues) issues->note("The file's adaptive HDR metadata is still being read");
    return md && adaptiveConverts(*md, mediaColorSpace(m), sequenceColorSpace(seq), seq.hdrPeakNits) ? md : nullptr;
}

// Effects clipSource runs on the source frame before a camera look made on it can run.
bool ranOnSourceFirst(const std::string& type) {
    static const std::set<std::string> types = {"video_denoise", "super_scale", "motion_deblur", "reframe_360", "redact_faces",
                                                "stereo_3d",     "dirt_removal", "dust_spots",   "lip_sync",    "motion_blur",
                                                "deflicker",     "fade_restore", "film_negative", "perf_lock",  "frame_repair"};
    return types.count(type) > 0;
}

// Whether any of the clip's looks run on the camera's picture before the input transform (as clipSource runs them).
bool sourceStageLooks(const Clip& c, FrameTime lt, const ColorSpace& from, const MediaItem& m) {
    if (from.sceneReferred)
        for (const Effect& e : c.effects) {
            if (!e.enabled || ranOnSourceFirst(e.type)) continue;
            if (e.node != 0 || hasMask(e, lt)) break;
            if (e.type == "aces_gamut_compress" || sourceLookSpace(e)) return true;
            break;
        }
    for (const Effect& e : c.effects)
        if (e.enabled && e.node == 0 && ((e.type == "cdl" && e.s("space") == mediaColorSpace(m).label) ||
                                         (e.type == "aces_gamut_compress" && !hasMask(e, lt))))
            return true;
    return false;
}

Image clipLayer(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o, const Image* below = nullptr,
                bool* displayReferred = nullptr, PlacedPicture* part = nullptr);

// A track's picture at t for a 3D model's image-based light (render/ModelClip.h).
std::function<Image(int)> modelLightLayer(const Project& p, const Sequence& seq, FrameTime t, const RenderOptions& o) {
    return [&p, &seq, t, o](int track) {
        if (track < 0 || size_t(track) >= seq.videoTracks.size()) return Image();
        for (const Clip& lc : seq.videoTracks[size_t(track)].clips)
            if (lc.enabled && t >= lc.start && t < lc.end() && !(lc.isGenerator() && lc.generator.type == "model3d"))
                return clipLayer(p, seq, lc, t, o, nullptr);
        return Image();
    };
}

// The same at another frame (a picture projected onto a model, held at one frame).
std::function<Image(int, FrameTime)> modelLayerAt(const Project& p, const Sequence& seq, const RenderOptions& o) {
    return [&p, &seq, o](int track, FrameTime at) {
        if (track < 0 || size_t(track) >= seq.videoTracks.size()) return Image();
        for (const Clip& lc : seq.videoTracks[size_t(track)].clips)
            if (lc.enabled && at >= lc.start && at < lc.end() && !(lc.isGenerator() && lc.generator.type == "model3d"))
                return clipLayer(p, seq, lc, at, o, nullptr);
        return Image();
    };
}

// The picture an OpenFX plugin's further input on clip `c` is connected to (render/Ofx.h) at clip frame `at`, on the canvas.
bool ofxInputPicture(const Project& p, const Sequence& seq, const Clip& c, const RenderOptions& o, const std::string& connection, double at,
                     Image& pic);  // (below)

// The track an OpenFX plugin's input names ("track:<id>"), or -1.
int ofxInputTrack(const Sequence& seq, const std::string& connection) {
    if (connection.rfind("track:", 0) != 0) return -1;
    const Id id = Id(std::strtoull(connection.c_str() + 6, nullptr, 10));
    for (size_t m = 0; m < seq.videoTracks.size(); ++m)
        if (seq.videoTracks[m].id == id) return int(m);
    return -1;
}

}  // namespace

namespace {
// The clip a title's Path From Clip names (its id, or its name: of several so named, the one playing at sequence frame
// st, else the first in the sequence); null when it names none, or none is there.
const Clip* namedPathClip(const Sequence& seq, const Clip& title, FrameTime st) {
    const std::string name = title.generator.s("path_clip");
    if (name.empty()) return nullptr;
    const Clip* found = nullptr;
    bool digits = !name.empty() && name.size() < 20 && std::all_of(name.begin(), name.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
    const Id id = digits ? Id(std::strtoull(name.c_str(), nullptr, 10)) : 0;
    for (const Track& tr : seq.videoTracks)
        for (const Clip& k : tr.clips) {
            if (k.id == title.id) continue;
            if (id != 0 && k.id == id) return &k;
            if (k.name != name) continue;
            if (k.contains(st)) return &k;
            if (!found) found = &k;
        }
    return found;
}
}  // namespace

TitlePathFn titlePathSource(const Project& p, const Sequence& seq, const Clip& c, int w, int h) {
    const int shape = int(std::lround(c.generator.p("path_shape", 0)));
    const auto ps = c.generator.params.find("path_shape");
    if (shape != 4 && shape != 5 && (ps == c.generator.params.end() || ps->second.keys.empty())) return {};
    // The path at a frame of the clip.
    auto atFrame = [&p, &seq, &c, w, h](FrameTime lt) -> std::optional<TitlePathCurve> {
        const double t = double(lt);
        const int kind = int(std::lround(c.generator.pAt("path_shape", t)));
        const FrameTime st = c.start + lt;
        // Another clip's (named by Path From Clip), else the title's own.
        const Clip* named = namedPathClip(seq, c, st);
        if (!named && !c.generator.s("path_clip").empty()) return std::nullopt;
        using Seg = TitlePathCurve::Segment;
        TitlePathCurve out;
        auto cubic = [&](QPointF a, QPointF b, QPointF cc, QPointF d) {
            Seg g;
            g.kind = (a == b && cc == d) ? 0 : 1;
            if (g.kind == 0) g.p[0] = a, g.p[1] = d;
            else g.p[0] = a, g.p[1] = b, g.p[2] = cc, g.p[3] = d;
            out.segments.push_back(g);
        };
        // A path's points (anchors and handles) mapped through `to`, as its segments.
        auto pathSegments = [&](const std::vector<PathPoint>& pts, bool closed, const std::function<QPointF(double, double)>& to) {
            const size_t n = pts.size();
            for (size_t i = 0; i + 1 < n + (closed ? 1 : 0); ++i) {
                const PathPoint &a = pts[i], &b = pts[(i + 1) % n];
                cubic(to(a.x, a.y), to(a.x + a.ox, a.y + a.oy), to(b.x + b.ix, b.y + b.iy), to(b.x, b.y));
            }
            out.closed = closed;
        };
        if (kind == 4) {
            // The clip's effects' masks drawn as shapes (ellipses, rectangles, Bézier paths), the Mask Number-th; on
            // another clip, at its own time and carried through its transform into the title's frame.
            const Clip& src = named ? *named : c;
            const FrameTime olt = named ? std::clamp<FrameTime>(st - src.start, 0, std::max<FrameTime>(0, src.duration - 1)) : lt;
            const double ot = named ? double(olt) : t;
            // Its frame (u, v as fractions) to the title's (pixels).
            bool ok = true;
            auto frameTo = [&](double u, double v) {
                if (!named) return QPointF(u * w, v * h);
                double sx = 0, sy = 0, tu = 0, tv = 0;
                ok = ok && clipFrameToSequence(p, seq, src, st, u, v, sx, sy) && sequenceToClipFrame(p, seq, c, st, sx, sy, tu, tv);
                return QPointF(tu * w, tv * h);
            };
            // (the frame's shape, for a turned mask's box)
            double fw = w, fh = h;
            if (named && !clipFrameSize(p, seq, src, fw, fh)) return std::nullopt;
            const int want = std::max(1, int(std::lround(c.generator.pAt("path_mask", t, 1))));
            int k = 0;
            for (const Effect& e : src.effects) {
                const int ms = int(std::lround(e.p("mask.shape", olt)));
                if (!e.enabled || (ms != 1 && ms != 2 && ms != 5) || ++k != want) continue;  // (as the monitor shows them)
                const MaskBox b = maskBox(e, olt);
                auto to = [&](double bx, double by) {
                    double u = 0, v = 0;
                    boxToFrame(b, fw, fh, bx, by, u, v);
                    return frameTo(u, v);
                };
                if (ms == 1) {
                    // From the top, clockwise on screen (as the Circle path runs): its middle and the ends of its
                    // axes carried over (an ellipse still, the clip's transform being affine).
                    Seg g;
                    g.kind = 3;
                    g.p[0] = to(0, 0);
                    g.p[1] = to(0.5, 0) - g.p[0];
                    g.p[2] = to(0, 0.5) - g.p[0];
                    g.from = -M_PI / 2, g.to = 1.5 * M_PI;
                    out.segments.push_back(g);
                    out.closed = true;
                } else if (ms == 2) {
                    pathSegments({{-0.5, -0.5}, {0.5, -0.5}, {0.5, 0.5}, {-0.5, 0.5}}, true, to);
                } else if (maskPathCount(e) >= 2) {
                    pathSegments(maskPath(e, olt), e.p("mask.open", olt) <= 0.5, to);
                }
                if (out.segments.empty() || !ok) return std::nullopt;
                // Set off by the mask's expansion, and across its feather (centred on the expanded edge) as far as On
                // the Feather says: its pixels (as the clip's effects count them on its frame) as many of the title's
                // as the clip's frame takes of them there.
                const double feather = std::max(0.0, e.pAt("mask.feather", ot, 20)), expand = e.pAt("mask.expansion", ot);
                const double across = std::clamp(c.generator.pAt("path_feather", t), -100.0, 100.0) / 100;
                const double at = expand + across * feather / 2;
                double ew = seq.width, eh = seq.height;  // (the clip's effects' pixels)
                if (at != 0 && (!clipEffectFrameSize(p, seq, src, st, ew, eh) || ew <= 0 || eh <= 0)) ew = seq.width, eh = seq.height;
                if (at != 0) {
                    const QPointF o = frameTo(b.x, b.y), ux = frameTo(b.x + 1.0 / ew, b.y), uy = frameTo(b.x, b.y + 1.0 / eh);
                    const QPointF a = ux - o, d = uy - o;
                    out.offset = at * std::sqrt(std::abs(a.x() * d.y() - a.y() * d.x()));
                }
                return ok ? std::optional<TitlePathCurve>(out) : std::nullopt;
            }
            return std::nullopt;
        }
        if (kind != 5) return std::nullopt;
        // A shape layer under the title (on Shape Track, or the nearest below it; or the clip named) at this time, and
        // its path.
        const auto loc = edit::locate(seq, c.id);
        if (!loc || loc->track.kind != TrackKind::Video) return std::nullopt;
        const int track = int(std::lround(c.generator.pAt("path_track", t)));
        const Clip* layer = nullptr;
        if (named) {
            if (!named->isGenerator() || named->generator.type != "shape") return std::nullopt;
            layer = named;
        }
        for (int i = track > 0 ? track - 1 : loc->track.index - 1; !named && i >= 0 && i < int(seq.videoTracks.size()) && !layer; i = track > 0 ? -1 : i - 1)
            for (const Clip& k : seq.videoTracks[size_t(i)].clips)
                if (k.isGenerator() && k.generator.type == "shape" && k.contains(st) && k.id != c.id) {
                    layer = &k;
                    break;
                }
        if (!layer) return std::nullopt;
        const std::string id = shapePathItem(layer->generator, c.generator.s("path_item"));
        const FrameTime slt = std::clamp<FrameTime>(st - layer->start, 0, std::max<FrameTime>(0, layer->duration - 1));
        QTransform toFrame;
        if (id.empty() || !shapePathToFrame(layer->generator, id, slt, seq.width, seq.height, toFrame)) return std::nullopt;
        const std::vector<PathPoint> pts = shapePathPoints(layer->generator, id, slt);
        if (pts.size() < 2) return std::nullopt;
        const std::vector<ShapeItem> contents = shapeContents(layer->generator);  // (kept: the item points into it)
        const ShapeItem* item = findShapeItem(contents, id);
        const bool closed = !item || item->closed;
        // Its frame to the sequence through the layer's clip, then to the title's frame through the title's.
        bool ok = true;
        pathSegments(pts, closed, [&](double x, double y) {
            const QPointF f = toFrame.map(QPointF(x, y));
            double sx = 0, sy = 0, u = 0, v = 0;
            ok = ok && clipFrameToSequence(p, seq, *layer, layer->start + slt, f.x() / seq.width, f.y() / seq.height, sx, sy) &&
                 sequenceToClipFrame(p, seq, c, st, sx, sy, u, v);
            return QPointF(u * w, v * h);
        });
        if (!ok || out.segments.empty()) return std::nullopt;
        return out;
    };
    // Between frames (motion blur's samples), the paths of the frames either side mixed, as their keys run straight
    // between them; before the clip's first frame or after its last, the path there.
    return [atFrame, last = std::max<FrameTime>(0, c.duration - 1)](double t) -> std::optional<TitlePathCurve> {
        const double ct = std::clamp(t, 0.0, double(last));
        const FrameTime lt = FrameTime(std::floor(ct + 1e-9));
        std::optional<TitlePathCurve> a = atFrame(lt);
        const double f = ct - double(lt);
        if (!a || f < 1e-9 || lt >= last) return a;
        const std::optional<TitlePathCurve> b = atFrame(lt + 1);
        if (!b || b->segments.size() != a->segments.size() || b->closed != a->closed) return a;
        a->offset += (b->offset - a->offset) * f;
        for (size_t i = 0; i < a->segments.size(); ++i) {
            TitlePathCurve::Segment& sa = a->segments[i];
            const TitlePathCurve::Segment& sb = b->segments[i];
            if (sa.kind != sb.kind) return atFrame(lt);
            for (int k = 0; k < 4; ++k) sa.p[k] += (sb.p[k] - sa.p[k]) * f;
            sa.rotation += (sb.rotation - sa.rotation) * f;
            sa.from += (sb.from - sa.from) * f;
            sa.to += (sb.to - sa.to) * f;
        }
        return a;
    };
}

TitleLayerFn titleLayerSource(const Project& p, const Sequence& seq, const Clip& c, int w, int h) {
    const std::string id = c.generator.s("svg_layer");
    if (id.empty() || c.generator.s("svg_text").empty()) return {};
    const Id layerId = Id(std::strtoull(id.c_str(), nullptr, 10));
    // The layer's pixels (from its middle) to the title's at a frame: through the layer's own position and turn, its
    // clip's transform to the sequence, and back through the title's.
    auto atFrame = [&p, &seq, &c, w, h, layerId](FrameTime lt) -> std::optional<QTransform> {
        const Clip* layer = edit::clipById(seq, layerId);
        if (!layer || !layer->isGenerator() || layer->generator.type != "shape") return std::nullopt;
        const FrameTime st = c.start + lt, slt = std::clamp<FrameTime>(st - layer->start, 0, std::max<FrameTime>(0, layer->duration - 1));
        QTransform own;
        own.translate(seq.width / 2.0 + layer->generator.p("pos_x", slt), seq.height / 2.0 + layer->generator.p("pos_y", slt));
        own.rotate(layer->generator.p("rotation", slt));
        bool ok = true;
        auto to = [&](double x, double y) {
            const QPointF f = own.map(QPointF(x, y));
            double sx = 0, sy = 0, u = 0, v = 0;
            ok = ok && clipFrameToSequence(p, seq, *layer, layer->start + slt, f.x() / seq.width, f.y() / seq.height, sx, sy) &&
                 sequenceToClipFrame(p, seq, c, st, sx, sy, u, v);
            return QPointF(u * w, v * h);
        };
        const QPointF o = to(0, 0), a = to(100, 0), b = to(0, 100);
        if (!ok) return std::nullopt;
        return QTransform((a.x() - o.x()) / 100, (a.y() - o.y()) / 100, (b.x() - o.x()) / 100, (b.y() - o.y()) / 100, o.x(), o.y());
    };
    // Between frames (motion blur's samples) the frames either side mixed.
    return [atFrame, last = std::max<FrameTime>(0, c.duration - 1)](double t) -> std::optional<QTransform> {
        const double ct = std::clamp(t, 0.0, double(last));
        const FrameTime lt = FrameTime(std::floor(ct + 1e-9));
        const std::optional<QTransform> a = atFrame(lt);
        const double f = ct - double(lt);
        if (!a || f < 1e-9 || lt >= last) return a;
        const std::optional<QTransform> b = atFrame(lt + 1);
        if (!b) return a;
        auto mix = [f](double x, double y) { return x + (y - x) * f; };
        return QTransform(mix(a->m11(), b->m11()), mix(a->m12(), b->m12()), mix(a->m21(), b->m21()), mix(a->m22(), b->m22()), mix(a->dx(), b->dx()),
                          mix(a->dy(), b->dy()));
    };
}

namespace {
Image trackPicture(const Project& p, const Sequence& seq, size_t m, FrameTime t, const RenderOptions& o, int W, int H,
                   bool* displayReferred);  // (below)
thread_local int tTitle3DPictureDepth = 0;
// The pictures a 3D model's or title's open surface takes (render/SurfaceInputs.h) at t; none when it draws none.
SurfacePictures surfacePictures(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o);  // (below)
}  // namespace

// The tracks' pictures a 3D title's faces show (render/Title3D.h): never its own track's, and a step deep at most where
// such a picture holds a 3D title showing pictures in turn.
Title3DPictures title3dPictures(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o, int w, int h) {
    Title3DPictures out;
    if (tTitle3DPictureDepth >= 2) return out;
    struct Depth {
        Depth() { ++tTitle3DPictureDepth; }
        ~Depth() { --tTitle3DPictureDepth; }
    } depth;
    const Effect& g = c.generator;
    const FrameTime lt = t - c.start;
    const auto own = edit::locate(seq, c.id);
    auto picture = [&](const char* fill, long kind, const char* track, Image& into) {
        if (std::lround(g.p(fill, lt, 0)) != kind) return;
        const int m = int(std::lround(g.p(track, lt, 1))) - 1;
        if (m < 0 || m >= int(seq.videoTracks.size())) return;
        if (own && own->track.kind == TrackKind::Video && int(own->track.index) == m) return;
        into = trackPicture(p, seq, size_t(m), t, o, w, h, nullptr);
    };
    picture("face_fill", 2, "face_track", out.front);
    picture("side_fill", 2, "side_track", out.sides);
    picture("back_fill", 3, "back_track", out.back);
    return out;
}

namespace {

// False when the clip has no picture.
// Faded Colour Restore's levels: the frame's own (`here`, through the clip's Film Negative if any) with those of the
// shot's frames either side, measured small, as clipSource restores the print by them (and the GPU's source stage).
FadeLevels shotFadeLevels(const Sequence& seq, const Clip& c, const MediaItem* m, const std::string& path, const Effect* fade,
                          const Effect* negative, FrameTime lt, double sec, int w, int h, Transfer ownCurve, const FadeLevels& here) {
    std::vector<FadeLevels> levels = {here};
    const int r = std::clamp(int(std::lround(fade->p("frames", lt, 12))), 0, 24);
    if (m->kind == MediaKind::Video && m->fps.valid() && r > 0) {
        const double mf = m->fps.toDouble(), sf = seq.fpsValue();
        const int64_t base = int64_t(std::floor(sec * mf + 1e-6));
        // (Within the clip: a reel scanned as one file and cut into shots keeps each shot's own levels.)
        const double a0 = c.sourceFrameAt(c.start) / sf * mf, a1 = c.sourceFrameAt(c.start + std::max<FrameTime>(0, c.duration - 1)) / sf * mf;
        const int64_t first = int64_t(std::floor(std::min(a0, a1) + 1e-6)), last = int64_t(std::floor(std::max(a0, a1) + 1e-6));
        // Measured small (the levels need no more), as the frame is made: through the negative, if any.
        const int sw = std::min(w, 480), sh = std::max(1, int(std::lround(double(h) * sw / std::max(1, w))));
        std::ostringstream id;
        id.imbue(std::locale::classic());
        id << path << '@' << sw << 'x' << sh << "#fade";
        if (negative)
            for (const char* k : {"scan", "base_from", "base_r", "base_g", "base_b", "gamma", "exposure"}) id << ':' << negative->p(k, lt);
        const std::string key = id.str();
        for (int k = -r; k <= r; ++k) {
            const int64_t i = base + k;
            if (k == 0 || i < first || i > last) continue;
            TileStats st;
            if (!cachedTileStats(key + '#' + std::to_string(i), st, [&](TileStats& made) {
                    const double at = frameMoment(*m, path, double(i));
                    if (i < 0 || at >= m->duration) return false;
                    Frame16Ptr nf = MediaPool::instance().videoFrame(path, at, sw, sh, false);
                    if (!nf) return false;
                    Image f = toImage(*nf);
                    if (negative) applyFilmNegative(*negative, lt, f, ownCurve);
                    const FadeLevels l = fadeLevels(f);
                    for (int c3 = 0; c3 < 3; ++c3) made.mean.insert(made.mean.end(), {l.lo[c3], l.mid[c3], l.hi[c3]});
                    return true;
                }) ||
                st.mean.size() != 9)
                continue;
            FadeLevels f;
            for (int c3 = 0; c3 < 3; ++c3) f.lo[c3] = st.mean[size_t(c3) * 3], f.mid[c3] = st.mean[size_t(c3) * 3 + 1], f.hi[c3] = st.mean[size_t(c3) * 3 + 2];
            levels.push_back(f);
        }
    }
    return meanFadeLevels(levels);
}

bool clipSource(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o, const Image* below,
                bool deferFrame, ClipSource& out) {
    // (for OpenFX plugins whose further inputs are connected: the pictures there, made on demand)
    for (const Effect& e : c.effects) {
        if (!e.enabled || e.type != "ofx") continue;
        const bool connected = std::any_of(e.strings.begin(), e.strings.end(), [](const auto& kv) {
            return kv.first.rfind("input.", 0) == 0 && !kv.second.empty() && kv.second != "mask";
        });
        if (connected) {
            out.ofxInputs = [&p, &seq, &c, &o](const std::string& connection, double at, Image& pic) {
                return ofxInputPicture(p, seq, c, o, connection, at, pic);
            };
            break;
        }
    }
    // Stop Motion: the clip steps, each frame held for a few.
    for (const Effect& e : c.effects)
        if (e.enabled && e.type == "stop_motion") {
            const FrameTime hold = std::max<FrameTime>(1, FrameTime(std::lround(e.p("hold", t - c.start, 3))));
            t -= (t - c.start) % hold;
        }
    const FrameTime lt = t - c.start;
    out.t = t, out.lt = lt;
    const int SW = seq.width, SH = seq.height;
    Image& src = out.src;
    const Effect*& sourceCdl = out.sourceCdl;
    const Effect*& sourceRgc = out.sourceRgc;
    std::vector<const Effect*>& sourceLooks = out.sourceLooks;
    double& mw = out.mw;
    double& mh = out.mh;
    mw = SW, mh = SH;
    Geometry& g = out.g;
    double& sourceSeconds = out.sourceSeconds;
    uint64_t& sourceMedia = out.sourceMedia;
    bool& reframed = out.reframed;
    std::string& exrFile = out.exrFile;
    ofx::FrameFetch& ofxFetch = out.ofxFetch;
    if (c.isGenerator() && c.generator.type == "camera3d") return false;  // (a camera shows nothing itself)
    if (c.isGenerator() && c.generator.type == "adjustment") {
        // An adjustment layer's picture is the composite beneath it (already in the working space; or, graded
        // scene-referred, in the light layers are composited in).
        if (!below || below->empty()) return false;
        g = clipGeometry(c, lt, SW, SH, SW, SH, seq.fpsValue());
        src = *below;
        if (const SceneGrading* sg = currentSceneGrading()) convertExactly(src, *sg->linear, *sg->working);
    } else if (c.isGenerator()) {
        g = clipGeometry(c, lt, SW, SH, SW, SH, seq.fpsValue());
        int w, h;
        sourceSize(g, o.scale, int(SW * 4), int(SH * 4), w, h);
        std::string modelError;
        // A Shape layer the GPU draws itself (in Rec.709, the space graphics are made in, as the sequence is; within
        // the groups its shader keeps, and a table it takes).
        if (deferFrame && c.generator.type == "shape" && !currentSceneGrading() && sameColorSpace(rec709Space(), sequenceColorSpace(seq))) {
            ShapeRaster raster = shapeLayerRaster(c.generator, lt, w, h, double(w) / SW, seq.fpsValue());
            const int most = gpu::maxTextureSize();
            if (raster.depth <= kShapeGpuGroups && raster.table.size() / (size_t(kShapeTableWidth) * 4) <= size_t(most) && w <= most && h <= most &&
                kShapeTableWidth <= most) {
                out.shapes = std::make_shared<const ShapeRaster>(std::move(raster));
                return true;
            }
            src = drawShapeRaster(raster);
            return true;
        }
        // A splat clip the GPU sorts and blends itself (in the values its splats were trained on, the sequence's own when it
        // is Rec.709 graded display-referred), each splat worked out here as the CPU's renderer works it out.
        if (deferFrame && c.generator.type == "model3d" && std::lround(c.generator.p("shape", lt, 0)) == 0 && isSplatFile(c.generator.s("file"))) {
            std::string why;
            if (currentSceneGrading() || !sameColorSpace(rec709Space(), sequenceColorSpace(seq))) why = "the sequence is graded in another space than Rec.709";
            else if (std::max(w, h) > gpu::maxTextureSize()) why = "a picture larger than the GPU takes";
            if (why.empty() && gpu::takesSplats(&why)) {
                std::shared_ptr<const SplatCloud> cloud;
                Mat4 place;
                ModelCamera cam;
                SplatRenderOptions so;
                if (splatClipScene(p, seq, c, t, double(w) / SW, cloud, place, cam, so, nullptr, !o.highQuality)) {
                    auto layer = std::make_shared<gpu::SplatLayer>();
                    layer->width = std::max(1, w), layer->height = std::max(1, h);
                    layer->points = so.points, layer->linearColor = cloud->linearColor, layer->opacity = so.opacity;
                    splatsForBlending(*cloud, place, cam, layer->width, layer->height, so, layer->records, layer->depths, &layer->tiles);
                    out.splats = std::move(layer);
                    return true;
                }
                // (one that cannot be drawn is the CPU's, which says why)
            } else {
                gpu::countSplatsOnCpu(why);
            }
        }
        // (the pictures an open surface takes, made on demand)
        const SurfacePictureScope surfaceInputs(surfacePictures(p, seq, c, t, o));
        src = c.generator.type == "model3d"     ? renderModelClip(p, seq, c, t, w, h, double(w) / SW, modelLightLayer(p, seq, t, o), nullptr, &modelError,
                                                                      modelLayerAt(p, seq, o), !o.highQuality)
              : c.generator.type == "audio_viz" ? renderAudioVisualiser(p, seq, c, t, w, h)
              : c.generator.type == "ograf"   ? ografFrame(c.generator, lt, w, h, SW, SH, c.duration, seq.fpsValue())
              : c.generator.type == "particles" ? renderParticles(c.generator, lt, w, h, SW, SH, seq.fpsValue())
              : c.generator.type == "title" ? renderTitle(c.generator, lt, w, h, double(w) / SW, c.duration, seq.fpsValue(), titlePathSource(p, seq, c, w, h),
                                                          titleLayerSource(p, seq, c, w, h))
              : c.generator.type == "title3d" && usesSurface(c.generator, lt)
                  ? renderSurfaceTitle(c.generator, lt, w, h, double(w) / SW, c.duration, seq)
              : c.generator.type == "title3d"
                  ? [&] {
                        const Title3DPictures pictures = title3dPictures(p, seq, c, t, o, w, h);
                        return renderTitle3D(c.generator, lt, w, h, double(w) / SW, c.duration, seq.fpsValue(), &pictures);
                    }()
                  : renderGenerator(c.generator, lt, w, h, double(w) / SW, c.duration, seq.fpsValue());
        if (!modelError.empty() && o.issues) o.issues->note(modelError);
        // Titles and mattes are authored in SDR: graphics white sits at HDR reference white (graded scene-referred, back
        // through the output transform, so a white title stays white).
        out.displayReferred = intoWorking(src, rec709Space(), seq);
    } else {
        const MediaItem* m = p.findMedia(c.mediaId);
        if (!m) return false;
        if (m->kind == MediaKind::Sequence) {
            const Sequence* nested = p.findSequence(m->sequenceId);
            if (!nested || o.depth >= kMaxDepth || nested->id == seq.id) return false;
            // A graphic shows its own values for the fields its template publishes.
            Sequence filled;
            if (!nested->fields.empty() && !c.fields.empty()) {
                filled = withFieldValues(p, *nested, c.fields);
                nested = &filled;
            }
            mw = nested->width;
            mh = nested->height;
            g = clipGeometry(c, lt, mw, mh, SW, SH, seq.fpsValue());
            int w, h;
            sourceSize(g, o.scale, nested->width, nested->height, w, h);
            RenderOptions no = o;
            no.depth = o.depth + 1;
            no.scale = double(w) / nested->width;
            // Into a sequence graded scene-referred it comes in its working space; graded so itself, into another it
            // comes through its output transform for this sequence's space.
            const bool scene = currentSceneGrading() != nullptr, nestedScene = sceneReferredWorking(*nested);
            no.sceneLight = scene;
            no.outputSpace = !scene && nestedScene ? sequenceColorSpace(seq).id : std::string();
            no.outputPeak = seq.hdrPeakNits;
            const ColorSpace& nestedSpace = scene ? (nestedScene ? linearColorSpace(workingColorSpace(*nested).primaries) : sequenceColorSpace(*nested))
                                            : nestedScene ? sequenceColorSpace(seq) : sequenceColorSpace(*nested);
            if (nested->multicam) no.soloVideoTrack = std::clamp(c.angle, 0, std::max(0, int(nested->videoTracks.size()) - 1));
            FrameTime nf = FrameTime(std::floor(c.sourceFrameAt(t) * nested->fpsValue() / seq.fpsValue() + 1e-6));
            src = renderSequenceFrame(p, *nested, nf, no);
            // Its depth, for the depth effects on it: its own clips' depths composited as their pictures are (each its
            // analysis, or the still model's on its layer), rather than the still model's guess at the flattened picture.
            if (!src.empty()) {
                const std::vector<const Effect*> chain = gradeChain(seq, c);
                if (std::any_of(chain.begin(), chain.end(), [&](const Effect* e) { return needsDepth(*e, lt); }))
                    if (auto d = sequenceDepth(p, *nested, nf, no, src.width, src.height); d && !d->cover.empty()) out.nestedDepth = d;
            }
            if (const Effect* rg = replaceGrainEffect(seq, c); rg && !src.empty())
                applyRemoveGrain(*rg, lt, src, {}, {}, nestedSpace, sequenceColorSpace(seq), effectPixelScale(c, lt, g.sx, mw, src.width), -1);
            else if (const Effect* nr = denoiseEffect(seq, c); nr && !src.empty())
                applyDenoise(*nr, lt, src, {}, {}, effectPixelScale(c, lt, g.sx, mw, src.width), -1);
            if (const Effect* db = enabledEffect(seq, c, "motion_deblur")) applyMotionDeblur(*db, lt, o, src);
            if (const Effect* ls = enabledEffect(seq, c, "lip_sync")) applyLipSync(p, seq, c, *ls, lt, o, src);
            out.displayReferred = intoWorking(src, nestedSpace, seq);
        } else if (m->kind == MediaKind::Video || m->kind == MediaKind::Image) {
            if (!m->hasVideo && m->kind != MediaKind::Image) return false;
            std::string path = pictureSource(*m, o.useProxies, o.offlineProxies);  // (viewing: an offline file plays its proxy)
            // Stereoscopic footage: the eye being rendered (a clip's Stereo 3D effect can swap them). A proxy holds
            // the left eye alone (it is made through a flat sequence), so the right eye is read from the file (or,
            // with the file offline, both eyes show the proxy).
            if (!m->stereo.empty()) {
                int eye = o.eye;
                if (const Effect* s3d = enabledEffect(seq, c, "stereo_3d"); s3d && s3d->p("swap_eyes", lt, 0) > 0.5) eye = 1 - eye;
                if (eye && (path == m->path || fileOnline(m->path))) path = eyePath(m->path, 1);
                // Faces analysed in the left eye sit elsewhere in the right (the eyes' disparity): there they are found
                // in the picture itself, so Redact Faces never leaves one uncovered.
                if (eye) reframed = true;
            }
            // One layer (AOV) of a multi-layer OpenEXR, read from the file (a proxy holds the main picture alone).
            if (!c.layer.empty()) {
                const bool proxy = !m->proxyPath.empty() && path == m->proxyPath;
                if (!proxy || fileOnline(m->path)) path = layerPath(proxy ? m->path : path, c.layer);
            }
            // A gain-map JPEG in an SDR sequence: its own SDR picture, rather than its HDR rendition tone mapped.
            if (m->gainMap && path == m->path && m->colorOverride.empty() && !frameDisplay(seq).hdr()) path = gainMapPath(path, false);
            const bool original = m->proxyPath.empty() || path != m->proxyPath;  // the file itself, not its proxy
            mw = m->width > 0 ? m->width : SW;
            mh = m->height > 0 ? m->height : SH;
            // Reframe 360: the clip is a view, at the sequence's shape, out of the whole sphere.
            const Effect* vr = enabledEffect(seq, c, "reframe_360");
            if (vr) mw = std::max(1.0, std::round(mh * SW / std::max(1, SH)));
            g = clipGeometry(c, lt, mw, mh, SW, SH, seq.fpsValue());
            int w, h;
            sourceSize(g, o.scale, int(mw), int(mh), w, h);
            const int viewW = w, viewH = h;
            const double vrFov = vr ? vr->p("fov", lt, 100) : 0;
            const SphereView vrView = vr ? SphereView(std::clamp(wholeInt(vr->p("projection", lt, 0)), 0, 2)) : SphereView::Flat;
            if (vr) {
                // As much of the sphere as the view's pixels need: 360 / fov times its width (180 / fov for VR180), up
                // to the footage's own.
                const double across = vrView == SphereView::Flat ? std::clamp(vrFov, 20.0, 170.0) : 180.0;
                const int full = m->width > 0 ? m->width : viewW * 2;
                w = std::clamp(int(std::ceil(viewW * projectionSpan(m->projection) / across)), 2, full);
                h = std::max(1, int(std::lround(double(w) * (m->height > 0 ? m->height : full / 2) / full)));
            }
            // Super Scale: shown larger than it was shot, the frame is decoded at its own size and enlarged by
            // the model at the end (not on proxies, which are for speed).
            const Effect* ss = superScaleEffect(seq, c);
            // The size it is shown at (decoding stops at the media's own size), up to four times that.
            const int outW = int(std::ceil(std::clamp(g.mw * std::fabs(g.sx) * o.scale, 1.0, 4.0 * mw)));
            const int outH = int(std::ceil(std::clamp(g.mh * std::fabs(g.sy) * o.scale, 1.0, 4.0 * mh)));
            const bool upscale = ss && !vr && original && (outW > int(mw) + 1 || outH > int(mh) + 1) &&
                                 ss->p("strength", lt, 100) > 0 && upscalerAvailable() && upscaleModel().installed();
            if (upscale) {
                w = int(mw);
                h = int(mh);
            }
            double sec = 0;
            if (m->kind == MediaKind::Video) {
                sec = c.sourceFrameAt(t) / seq.fpsValue();
                double fd = m->fps.valid() ? 1.0 / m->fps.toDouble() : 1.0 / 30;
                sec = std::clamp(sec, 0.0, std::max(0.0, m->duration - fd * 0.5));
            }
            // Plugins and clean plates that read other frames of the clip.
            const bool fetchesFrames = m->kind == MediaKind::Video && std::any_of(c.effects.begin(), c.effects.end(), [lt](const Effect& e) {
                // (and clean plates made from several frames, render/CleanPlate.h)
                const bool plateFrames = (e.type == "clean_plate" || (e.type == "screen_key" && std::lround(e.p("clean_plate", lt, 0)) == 1)) &&
                                         std::lround(e.p("plate_frames", lt, 1)) > 1;
                return e.enabled && (e.type == "ofx" || plateFrames);
            });
            // Left as it was decoded, for the GPU (render/GpuCompositor.h), when nothing runs on it before the input
            // transform: as the decoder made it, Y′CbCr, where the GPU converts that.
            bool leave = false;
            if (deferFrame) {
                const int sampling = c.timing.empty() ? 0 : wholeInt(c.timing.p("sampling", lt, 0));
                leave = !fetchesFrames && !(sampling > 0 && m->kind == MediaKind::Video) && !denoiseEffect(seq, c) &&
                        !enabledEffect(seq, c, "motion_deblur") && !enabledEffect(seq, c, "motion_blur") && !enabledEffect(seq, c, "deflicker") &&
                        !enabledEffect(seq, c, "perf_lock") && (gpuTransfer(pictureColorSpace(*m, path)) >= 0 || (!enabledEffect(seq, c, "fade_restore") && !enabledEffect(seq, c, "film_negative"))) &&
                        !enabledEffect(seq, c, "frame_repair") && !enabledEffect(seq, c, "dirt_removal") && !enabledEffect(seq, c, "dust_spots") &&
                        !enabledEffect(seq, c, "lip_sync") && !upscale && !vr && !sourceStageLooks(c, lt, pictureColorSpace(*m, path), *m);
            }
            // (Planes only where the GPU takes the picture whole, and it is not shown at much less than its size, as
            // uploading it whole then costs more than the decoder's scaling it down.)
            const bool planes = leave && gpu::takesPlanes() && std::max(m->width, m->height) <= gpu::maxTextureSize() &&
                                (w <= 0 || 2 * w >= m->width) && (h <= 0 || 2 * h >= m->height);
            Frame16Ptr f = MediaPool::instance().videoFrame(path, pictureMoment(*m, path, sec), w, h, o.highQuality, planes);
            if (!f && original && isOffline(*m)) f = offlineSlate(w, h);
            if (!f) return false;
            if (m->kind == MediaKind::Video) sourceSeconds = sec;
            out.adaptive = clipAdaptiveHdr(*m, path, sec, seq, o.highQuality || o.slowEffects, o.issues);
            if (m->kind == MediaKind::Video && c.layer.empty()) out.sourcePath = m->path;
            if (m->kind == MediaKind::Video && c.layer.empty()) {
                int eye = 0;
                if (!m->stereo.empty() && path == eyePath(m->path, 1)) eye = 1;  // (the right eye's own picture, not the proxy's left)
                out.depth = clipDepthSource(*m, seq, c, lt, eye, sec);
            }
            sourceMedia = m->id;
            exrFile = exrFrameFile(m->path, sec);
            if (fetchesFrames) {
                const double duration = m->duration, frameSeconds = m->fps.valid() ? 1.0 / m->fps.toDouble() : 1.0 / 30, seqFps = seq.fpsValue();
                const bool hq = o.highQuality;
                const Clip clipCopy = c;
                // Neighbouring frames in the same working space as the frame the plugin is given.
                const ColorSpace* from = &pictureColorSpace(*m, path);
                const ColorSpace* to = &sequenceColorSpace(seq);
                const double peak = seq.hdrPeakNits;
                const std::optional<SceneGrading> grading = currentSceneGrading() ? std::optional(*currentSceneGrading()) : std::nullopt;
                MediaItem media;  // (what the neighbours' adaptive HDR metadata needs)
                media.kind = m->kind, media.path = m->path, media.colorSpace = m->colorSpace, media.colorOverride = m->colorOverride;
                media.fps = m->fps, media.adaptiveHdr = m->adaptiveHdr, media.proxyPath = m->proxyPath, media.frameLead = m->frameLead;
                ofxFetch = [path, w, h, hq, clipCopy, duration, frameSeconds, seqFps, from, to, peak, media, grading](double at, Image& out) {
                    const FrameTime local = FrameTime(std::floor(at + 1e-6));
                    if (local < 0 || local >= clipCopy.duration) return false;
                    const double s = std::clamp(clipCopy.sourceFrameAt(clipCopy.start + local) / seqFps, 0.0, std::max(0.0, duration - frameSeconds * 0.5));
                    Frame16Ptr frame = MediaPool::instance().videoFrame(path, pictureMoment(media, path, s), w, h, hq);
                    if (!frame) return false;
                    out = toImage(*frame);
                    const AdaptiveHdr* md = path == media.path && media.colorOverride.empty() ? adaptiveHdrAt(media, s) : nullptr;
                    if (grading) intoGrading(out, *from, *grading);
                    else if (md && adaptiveConverts(*md, *from, *to, peak)) convertColorAdaptive(out, *from, *md, *to, peak);
                    else convertColor(out, *from, *to, peak);
                    return true;
                };
            }
            if (leave && !f->half) {  // (half floats: the CPU keeps them)
                out.frame = f;
                out.frameSpace = &pictureColorSpace(*m, path);
                // The source stage: Film Negative, its base found in the frame, then Faded Colour Restore by the levels
                // of the frame through it and of the shot's frames around it, as below; for the GPU as the settings it
                // runs them by, in the frame's own curve (one the GPU has: else the CPU makes the source). (Measured on
                // the frame's pixels as the CPU has them, and on fadeLevels' samples of them alone.)
                const Effect* negative = enabledEffect(seq, c, "film_negative");
                const Effect* fade = enabledEffect(seq, c, "fade_restore");
                if (negative || fade) {
                    const Transfer ownCurve = out.frameSpace->transfer;
                    Image picture;
                    if (fade || filmBaseFound(*negative, lt)) picture = toImage(*f);
                    std::optional<NegativeSettings> ns;
                    if (negative) ns = filmNegativeSettings(*negative, lt, picture, ownCurve);
                    FadeLevels levels;
                    const double strength = fade ? fade->p("strength", lt, 100) / 100 : 0;
                    if (fade) {
                        Image samples = fadeSamples(picture);
                        if (ns) invertNegative(samples, *ns, ownCurve);
                        levels = shotFadeLevels(seq, c, m, path, fade, negative, lt, sec, w, h, ownCurve, fadeLevels(samples));
                    }
                    auto stage = [ns, fade = fade != nullptr, levels, strength, ownCurve](Image& img) {
                        if (ns) invertNegative(img, *ns, ownCurve);
                        if (fade) restoreFade(img, levels, strength);
                    };
                    auto q = std::make_shared<std::vector<float>>(64, 0.0f);
                    sourceStageUniforms(ns ? &*ns : nullptr, fade ? &levels : nullptr, strength, gpuTransfer(*out.frameSpace), q->data());
                    out.sourceUniforms = std::move(q);
                    out.sourceStage = stage;
                }
                return true;
            }
            src = toImage(*f);
            Image decoded;  // the source frame itself, when src is an in-between (and noise reduction needs it)
            bool between = false;  // src is an in-between
            // Frame Repair (render/FrameRepair.h) before anything: a broken source frame rebuilt from the good ones either side
            // (the frame itself, or both an in-between of slow motion is made from).
            const Effect* fr = m->kind == MediaKind::Video && m->fps.valid() ? enabledEffect(seq, c, "frame_repair") : nullptr;
            const std::map<int64_t, FrameDamage> damaged = fr ? damagedFramesFromString(fr->s("frames")) : std::map<int64_t, FrameDamage>();
            auto repair = [&](int64_t n, Image& img) {
                if (!damaged.count(n)) return false;
                auto fetch = [&](int64_t i, Image& into) {
                    const double at = frameMoment(*m, path, double(i));
                    if (i < 0 || at >= m->duration) return false;
                    Frame16Ptr nf = MediaPool::instance().videoFrame(path, at, w, h, o.highQuality);
                    if (nf) into = toImage(*nf);
                    return bool(nf);
                };
                return repairFrame(damaged, n, img, fetch, path + '@' + std::to_string(w) + 'x' + std::to_string(h), fr->p("show", lt, 0) > 0.5);
            };
            // Slow motion between two source frames: blend them or follow the motion.
            const int sampling = c.timing.empty() ? 0 : wholeInt(c.timing.p("sampling", lt, 0));
            if (sampling > 0 && m->kind == MediaKind::Video && m->fps.valid()) {
                const double mf = m->fps.toDouble(), pos = sec * mf, base = std::floor(pos + 1e-6), frac = pos - base;
                const double next = frameMoment(*m, path, base + 1);
                if (frac > 0.02 && frac < 0.98 && next < m->duration) {
                    Frame16Ptr fa = MediaPool::instance().videoFrame(path, frameMoment(*m, path, base), w, h, o.highQuality);
                    Frame16Ptr fb = MediaPool::instance().videoFrame(path, next, w, h, o.highQuality);
                    if (fa && fb) {
                        between = true;
                        if (denoiseEffect(seq, c)) decoded = src;
                        Image a = toImage(*fa), b = toImage(*fb);
                        const bool repairedA = repair(int64_t(base), a), repairedB = repair(int64_t(base) + 1, b);
                        const std::string pair = path + '#' + std::to_string(int64_t(base)) + '@' + std::to_string(w) + 'x' + std::to_string(h) +
                                                 (repairedA || repairedB ? "+repaired" : "");
                        // AI frames when RIFE is here, else optical flow.
                        Image ai;
                        if (sampling == 1) src = blendFrames(a, b, frac);
                        else if (sampling == 3 && rifeAvailable() && rifeModel().installed() && cachedRife(a, b, frac, pair, ai)) src = std::move(ai);
                        else src = interpolateFrames(a, b, frac, pair);
                    }
                }
            }
            if (fr && !between) repair(int64_t(std::floor(sec * m->fps.toDouble() + 1e-6)), src);
            // Steady on Perforations (render/FilmScan.h) first, so the frame is held still before anything else sees it.
            if (const Effect* pl = enabledEffect(seq, c, "perf_lock")) applyPerfLock(*pl, lt, src);
            // Dirt Removal and Dust Spot Removal (render/Restoration.h), each one on the clip in its order, from the source
            // frames either side followed along the motion; before noise reduction, which would spread a speck into its
            // neighbours. Whole source frames only: an in-between of slow motion is left as it is made.
            std::vector<const Effect*> restore;
            if (!between) {
                if (c.grade.empty()) {
                    for (const Effect& e : c.effects)
                        if (e.enabled && (e.type == "dirt_removal" || e.type == "dust_spots")) restore.push_back(&e);
                } else {
                    for (const Effect* e : liveEffects(seq, c))
                        if (e->type == "dirt_removal" || e->type == "dust_spots") restore.push_back(e);
                }
            }
            std::erase_if(restore, [lt](const Effect* e) { return e->type == "dust_spots" && !hasDustSpotAt(e->s("spots"), lt); });
            if (!restore.empty()) {
                const double ps = effectPixelScale(c, lt, g.sx, mw, src.width);
                Image prev, next, prev2, next2;
                bool hp = false, hn = false, hp2 = false, hn2 = false;
                std::vector<MotionFn> motion(4);
                if (m->kind == MediaKind::Video && m->fps.valid()) {
                    const double mf = m->fps.toDouble();
                    const int64_t base = int64_t(std::floor(sec * mf + 1e-6));
                    auto fetch = [&](int64_t i, Image& into) {
                        const double at = frameMoment(*m, path, double(i));
                        if (i < 0 || at >= m->duration) return false;
                        Frame16Ptr nf = MediaPool::instance().videoFrame(path, at, w, h, o.highQuality);
                        if (nf) into = toImage(*nf);
                        return bool(nf);
                    };
                    hp = fetch(base - 1, prev);
                    hn = fetch(base + 1, next);
                    // (Dirt Removal looks two frames away too, for dirt that lasts two frames.)
                    const bool two = std::any_of(restore.begin(), restore.end(), [](const Effect* e) { return e->type == "dirt_removal"; });
                    if (two && hp && hn) hp2 = fetch(base - 2, prev2), hn2 = fetch(base + 2, next2);
                    const Image& self = src;
                    motion = chainedMotion(path + '@' + std::to_string(w) + 'x' + std::to_string(h), base,
                                           hp2 && hn2 ? std::vector<int>{-1, 1, -2, 2} : std::vector<int>{-1, 1},
                                           [&](int64_t i) -> const Image* {
                                               if (i == base) return &self;
                                               if (i == base - 1) return hp ? &prev : nullptr;
                                               if (i == base + 1) return hn ? &next : nullptr;
                                               if (i == base - 2) return hp2 ? &prev2 : nullptr;
                                               if (i == base + 2) return hn2 ? &next2 : nullptr;
                                               return nullptr;
                                           });
                    motion.resize(4);
                    if (!hp) motion[0] = nullptr;
                    if (!hn) motion[1] = nullptr;
                }
                const double at = m->kind == MediaKind::Video ? sec : -1;
                const bool two = hp2 && hn2 && motion[2] && motion[3];
                for (const Effect* e : restore)
                    if (e->type == "dirt_removal")
                        applyDirtRemoval(*e, lt, src, hp ? &prev : nullptr, hn ? &next : nullptr, motion[0], motion[1], ps, at,
                                         two ? &prev2 : nullptr, two ? &next2 : nullptr, motion[2], motion[3]);
                    else
                        applyDustSpots(*e, lt, src, hp ? &prev : nullptr, hn ? &next : nullptr, motion[0], motion[1], ps, at);
            }
            // Noise reduction, on the source frames with the frames either side.
            if (const Effect* nr = denoiseEffect(seq, c)) {
                std::vector<Image> around;
                std::vector<int> offsets;
                std::vector<MotionFn> motion;
                const int r = std::clamp(int(std::lround(nr->p("frames", lt, 2))), 0, 3);
                if (m->kind == MediaKind::Video && m->fps.valid() && r > 0 && nr->p("temporal", lt, 1) > 0) {
                    const double mf = m->fps.toDouble();
                    const int64_t base = int64_t(std::floor(sec * mf + 1e-6));
                    for (int k = -r; k <= r; ++k) {
                        const double at = frameMoment(*m, path, double(base + k));
                        if (k == 0 || base + k < 0 || at >= m->duration) continue;
                        if (Frame16Ptr nf = MediaPool::instance().videoFrame(path, at, w, h, o.highQuality)) {
                            around.push_back(toImage(*nf));
                            offsets.push_back(k);
                        }
                    }
                    if (nr->p("motion", lt, 1) > 0.5) {
                        const Image* self = decoded.empty() ? &src : &decoded;
                        motion = chainedMotion(path + '@' + std::to_string(w) + 'x' + std::to_string(h), base, offsets,
                                               [&](int64_t i) -> const Image* {
                                                   if (i == base) return self;
                                                   for (size_t j = 0; j < offsets.size(); ++j)
                                                       if (base + offsets[j] == i) return &around[j];
                                                   return nullptr;
                                               });
                    }
                }
                if (const Effect* rg = replaceGrainEffect(seq, c)) {
                    std::vector<const Image*> nb;
                    for (const Image& im : around) nb.push_back(&im);
                    applyRemoveGrain(*rg, lt, src, nb, motion, mediaColorSpace(*m), sequenceColorSpace(seq), effectPixelScale(c, lt, g.sx, mw, src.width),
                                     m->kind == MediaKind::Video ? sec : -1);
                } else {
                    applyDenoise(*nr, lt, src, around, motion, effectPixelScale(c, lt, g.sx, mw, src.width),
                                 m->kind == MediaKind::Video ? sec : -1);
                }
            }
            // Motion Deblur, on the source frame as decoded (the size it is shown at); not on proxies, which are for speed.
            if (const Effect* db = enabledEffect(seq, c, "motion_deblur"); db && original) applyMotionDeblur(*db, lt, o, src);
            // Lip Sync, likewise (after the picture is cleaned up, before it is coloured).
            if (const Effect* ls = enabledEffect(seq, c, "lip_sync"); ls && original)
                applyLipSync(p, seq, c, *ls, lt, o, src, [&](int d) {
                    if (m->kind != MediaKind::Video || !m->fps.valid()) return Image();
                    const double i = std::floor(sec * m->fps.toDouble() + 1e-6) + d, at = frameMoment(*m, path, i);
                    if (i < 0 || at >= m->duration) return Image();
                    Frame16Ptr nf = MediaPool::instance().videoFrame(path, at, w, h, o.highQuality);
                    return nf ? toImage(*nf) : Image();
                });
            // Motion Blur and Deflicker, from the source frames either side.
            const Effect* blur = enabledEffect(seq, c, "motion_blur");
            const Effect* flicker = enabledEffect(seq, c, "deflicker");
            if ((blur || flicker) && m->kind == MediaKind::Video && m->fps.valid()) {
                const double mf = m->fps.toDouble();
                const int64_t base = int64_t(std::floor(sec * mf + 1e-6));
                const std::string key = path + '@' + std::to_string(w) + 'x' + std::to_string(h);
                auto fetch = [&](int64_t i, Image& into) {
                    const double at = frameMoment(*m, path, double(i));
                    if (i < 0 || at >= m->duration) return false;
                    Frame16Ptr nf = MediaPool::instance().videoFrame(path, at, w, h, o.highQuality);
                    if (nf) into = toImage(*nf);
                    return bool(nf);
                };
                // The shutter is open over a share of a sequence frame (centred on it): the source frames the clip
                // shows over that time, read from its speed and Time Remapping, are those the picture is blurred
                // through, so footage played fast is blurred over every source frame it passes and slow motion over
                // a part of one; a frame held is not blurred at all. Frames made in between (Frame Blending, Optical
                // Flow, AI frames) take the motion between the frames they are made from. (A Motion Blur saved before it
                // followed the edit, with no follow_edit, is blurred over its shutter in source frames, as it was.)
                const double open = blur && !motionBlurOff() ? std::clamp(blur->p("shutter", lt, 180), 0.0, 720.0) / 360 : 0;
                const bool follow = blur && blur->p("follow_edit", lt, 0) > 0.5;
                double from = -open / 2, to = open / 2;
                if (follow) {
                    const double perSeq = mf / seq.fpsValue();  // source frames a sequence frame of source position
                    const double local = double(t - c.start);
                    const double here = c.sourceAt(local);
                    from = (c.sourceAt(local - open / 2) - here) * perSeq, to = (c.sourceAt(local + open / 2) - here) * perSeq;
                    if (from > to) std::swap(from, to);  // (played backwards)
                    // (A path past kMotionBlurSpan source frames either side is cut to it.)
                    if (!std::isfinite(from) || !std::isfinite(to)) from = to = 0;
                    from = std::clamp(from, -kMotionBlurSpan, kMotionBlurSpan), to = std::clamp(to, -kMotionBlurSpan, kMotionBlurSpan);
                }
                const double at = follow && between ? std::clamp(sec * mf - double(base), 0.0, 1.0) : 0.0;
                if (open > 0 && to - from > 1e-9) {
                    const Image self = decoded.empty() ? src : decoded;
                    // The frames it runs over: as far as the shutter reaches, at least one either side, and no more
                    // than kMotionBlurReach (past them the path carries the last step on).
                    const std::vector<int> offsets = motionBlurOffsets(at, from, to);
                    const int k0 = offsets.front();
                    std::map<int64_t, Image> frames;
                    std::map<int64_t, bool> have;
                    const std::vector<MotionFn> motion = chainedMotion(key, base, offsets, [&](int64_t i) -> const Image* {
                        if (i == base) return &self;
                        auto h = have.find(i);
                        if (h == have.end()) h = have.emplace(i, fetch(i, frames[i])).first;
                        return h->second ? &frames[i] : nullptr;
                    });
                    const double old = blur->p("shutter", lt, 180) / 360;
                    if (at == 0 && std::fabs(from + old / 2) < 1e-9 && std::fabs(to - old / 2) < 1e-9) {
                        // (footage at its own speed and rate: as it was always blurred)
                        src = motionBlur(src, motion[size_t(-1 - k0)], motion[size_t(-k0)], old);
                    } else {
                        std::map<int, MotionFn> flows;
                        for (size_t i = 0; i < offsets.size() && i < motion.size(); ++i)
                            if (motion[i]) flows[offsets[i]] = motion[i];
                        src = motionBlurPath(src, flows, at, from, to);
                    }
                }
                if (flicker) {
                    const int r = std::clamp(int(std::lround(flicker->p("frames", lt, 3))), 1, 12);
                    const bool local = flicker->p("area", lt, 1) > 0.5;
                    const int gw = local ? 16 : 1, gh = local ? 9 : 1;
                    std::vector<TileStats> around;
                    std::vector<double> weights;
                    for (int k = -r; k <= r; ++k) {
                        if (k == 0) continue;
                        TileStats st;
                        const std::string id = key + '#' + std::to_string(base + k) + '#' + std::to_string(gw);
                        if (!cachedTileStats(id, st, [&](TileStats& made) {
                                Image f;
                                if (!fetch(base + k, f)) return false;
                                made = tileStats(f, gw, gh);
                                return true;
                            }))
                            continue;
                        around.push_back(std::move(st));
                        // Half weight at the ends, so flicker that alternates frame to frame cancels exactly.
                        weights.push_back(std::abs(k) == r ? 0.5 : 1.0);
                    }
                    deflicker(src, tileStats(src, gw, gh), 1.0, around, weights, flicker->p("strength", lt, 100) / 100);
                }
            }
            // Film Negative (render/FilmScan.h), in the picture's own curve, then Faded Colour Restore, which measures the
            // print: each channel's levels over the shot's frames either side (each kept as nine numbers), so the
            // restoration holds steady through the shot.
            const Effect* negative = enabledEffect(seq, c, "film_negative");
            const Transfer ownCurve = pictureColorSpace(*m, path).transfer;
            if (negative) applyFilmNegative(*negative, lt, src, ownCurve);
            if (const Effect* fade = enabledEffect(seq, c, "fade_restore"))
                restoreFade(src, shotFadeLevels(seq, c, m, path, fade, negative, lt, sec, w, h, ownCurve, fadeLevels(src)),
                            fade->p("strength", lt, 100) / 100);
            if (upscale) {
                Image big;
                src = cachedSuperScale(src, outW, outH, ss->p("strength", lt, 100) / 100, big) ? std::move(big)
                                                                                                : resizeImage(src, outW, outH);
            }
            if (vr) reframed = true;
            if (vr)
                src = reframeEquirect(src, vr->p("yaw", lt, 0), vr->p("pitch", lt, 0), vr->p("roll", lt, 0), vrFov, vrView, viewW, viewH,
                                      projectionSpan(m->projection));
            const ColorSpace& from = pictureColorSpace(*m, path);
            // Camera footage: the looks first in its chain made on the camera's picture (CDLs and LUTs applied in a
            // scene-referred space, the ACES gamut compression), in their order, on the picture as it comes and before
            // the input transform's display rendering, as an AMF's pipeline runs them.
            if (from.sceneReferred)
                for (const Effect& e : c.effects) {
                    if (!e.enabled || ranOnSourceFirst(e.type)) continue;  // (off, or run at the source already)
                    if (e.node != 0 || hasMask(e, lt)) break;
                    if (e.type == "aces_gamut_compress" && !sourceRgc) {
                        applyAcesGamutCompress(e, lt, from, src);
                        sourceRgc = &e;
                    } else if (sourceLookSpace(e)) {
                        applySourceLook(e, lt, from, src);
                        if (!sourceCdl && e.type == "cdl" && e.s("space") == mediaColorSpace(*m).label) sourceCdl = &e;
                    } else {
                        break;
                    }
                    sourceLooks.push_back(&e);
                }
            // A CDL made in the media's own space (an on-set grade on camera log) grades the picture as it comes, before the
            // input transform's display rendering.
            // (Not one in a grade node: it runs there, with the node's window, key and switch.)
            for (const Effect& e : c.effects)
                if (!sourceCdl && e.enabled && e.node == 0 && e.type == "cdl" && e.s("space") == mediaColorSpace(*m).label) {
                    sourceCdl = &e;
                    applyCdlValues(e, lt, src);
                }
            // The ACES gamut compression too: on the colours the camera saw, before the input transform clips what is outside
            // the working gamut (and as it comes after the camera's own transform in ACES, in AP1).
            for (const Effect& e : c.effects)
                if (!sourceRgc && e.enabled && e.node == 0 && e.type == "aces_gamut_compress" && !hasMask(e, lt)) {
                    sourceRgc = &e;
                    applyAcesGamutCompress(e, lt, from, src);
                }
            // Input transform: the media's space (or its proxy's) into the sequence's working space.
            out.displayReferred = inputTransform(src, from, out.adaptive, seq);
        } else {
            return false;
        }
    }
    return !src.empty();
}

// The models that read a clip's picture for its effects and masks, or what tests put in their place.
ModelStandIns gStandIns;
bool depthFindable() { return gStandIns.depth || (depthAvailable() && depthModel().installed()); }
std::shared_ptr<const DepthMap> depthIn(const Image& shown) { return gStandIns.depth ? gStandIns.depth(shown) : cachedDepth(shown); }
bool peopleFindable() { return gStandIns.people || (mattingAvailable() && mattingModel().installed()); }
std::shared_ptr<const ValueMap> peopleIn(const Image& shown) { return gStandIns.people ? gStandIns.people(shown) : cachedPersonMatte(shown); }
bool facesFindable() { return gStandIns.faces || (faceSearchAvailable() && faceModel().installed()); }
std::shared_ptr<const std::vector<FaceBox>> facesIn(const Image& shown) { return gStandIns.faces ? gStandIns.faces(shown) : cachedFaces(shown); }

// The rest of a clip's layer from its source: its effects (and grade graph), then its transform onto the canvas.
Image finishClipLayer(const Sequence& seq, const Clip& c, const RenderOptions& o, ClipSource& cs, PlacedPicture* part = nullptr) {
    const FrameTime lt = cs.lt;
    const int SW = seq.width;
    Image& src = cs.src;
    if (cs.frame) {  // (left as decoded)
        src = toImage(*cs.frame);
        if (cs.sourceStage) cs.sourceStage(src);
        cs.displayReferred = inputTransform(src, *cs.frameSpace, cs.adaptive, seq);
        cs.frame.reset();
    }
    const Effect* sourceCdl = cs.sourceCdl;
    const Effect* sourceRgc = cs.sourceRgc;
    const std::vector<const Effect*>& sourceLooks = cs.sourceLooks;
    const double mw = cs.mw;
    Geometry& g = cs.g;
    const double sourceSeconds = cs.sourceSeconds;
    const uint64_t sourceMedia = cs.sourceMedia;
    const bool reframed = cs.reframed;
    ofx::FrameFetch& ofxFetch = cs.ofxFetch;
    if (src.empty()) return {};
    // Filters run in source space (before the fixed transform), like most NLEs.
    const double pixelScale = effectPixelScale(c, lt, g.sx, mw, src.width);
    // Its colour group's pre-clip grade, its own effects, then the group's post-clip grade (core/ColorGroups.h).
    const std::vector<const Effect*> chain = gradeChain(seq, c);
    // (The models below read the picture as shown.)
    const SceneGrading* scene = currentSceneGrading();
    // The picture's depth, once, for the effects that work by distance.
    std::shared_ptr<const DepthMap> depth;
    // (The clip's analysed depth where it has one, steady through the shot: its file's, its right eye's, a 360° view's
    // from the sphere's; a nested sequence's, its clips' composited.)
    if (std::any_of(chain.begin(), chain.end(), [&](const Effect* e) { return needsDepth(*e, lt); })) {
        if (cs.nestedDepth) {
            // (the still model's under the clips without an analysis, where it is needed)
            const bool whole = std::all_of(cs.nestedDepth->cover.begin(), cs.nestedDepth->cover.end(), [](float a) { return a >= 1 - 1e-6f; });
            std::shared_ptr<const DepthMap> base = !whole && depthFindable() ? depthIn(scene ? asShown(src, scene->working) : src) : nullptr;
            depth = nestedDepthOver(*cs.nestedDepth, base.get());
        } else {
            depth = analysedClipDepth(cs.depth);
        }
        if (!depth && depthFindable()) depth = depthIn(scene ? asShown(src, scene->working) : src);
    }
    DepthScope depthScope(depth);
    // And the people in it, for Remove Background and People masks.
    std::shared_ptr<const ValueMap> people;
    if (std::any_of(chain.begin(), chain.end(), [&](const Effect* e) { return needsPersonMatte(*e, lt); }) && peopleFindable())
        people = peopleIn(scene ? asShown(src, scene->working) : src);
    PersonScope personScope(people);
    // And the OpenEXR file the frame came from, for Cryptomatte masks.
    CryptomatteScope cryptoScope(std::any_of(chain.begin(), chain.end(), [&](const Effect* e) { return needsCryptomatte(*e, lt); }) ? cs.exrFile : std::string());
    // And the faces, for Face Refinement, Blemish Remover and Redact Faces.
    TrackedSourceScope trackedSource(sourceMedia, reframed);
    std::shared_ptr<const std::vector<FaceBox>> faces;
    // (Redact Faces only where its analysis does not reach.)
    if (std::any_of(chain.begin(), chain.end(),
                    [&](const Effect* e) { return e->type == "redact_faces" ? redactNeedsLiveFaces(*e, sourceSeconds) : needsFaces(*e); }) &&
        facesFindable())
        faces = facesIn(scene ? asShown(src, scene->working) : src);
    FaceScope faceScope(faces);
    // And its surface track, for masks that bend with it and paint that follows it.
    SurfaceContext surface;
    for (const Effect* e : chain)
        if (e->enabled && e->type == "surface_track") {
            surface.track = cachedSurfaceTrack(*e);
            if (!surface.track) continue;  // (not tracked yet: a later one may be)
            surface.mediaSeconds = [&c, &seq](FrameTime f) {
                return c.sourceFrameAt(c.start + std::clamp<FrameTime>(f, 0, std::max<FrameTime>(0, c.duration - 1))) / seq.fpsValue();
            };
            break;
        }
    SurfaceScope surfaceScope(std::move(surface));
    SlowEffectsScope slowScope({o.highQuality || o.slowEffects, o.cancel, o.issues});
    ofx::FetchScope fetchScope(ofxFetch);
    ofx::InputScope inputScope(cs.ofxInputs);
    // Faces are covered first, where they are in the source, whatever moves the picture after (Stabilize, transforms).
    // (Its colour group's, and its own and its shared nodes' that take part.)
    std::vector<const Effect*> redactions;
    for (const ColorGroup* cg : colorGroupsOf(seq, c))
        for (const auto* v : {&cg->pre, &cg->post})
            for (const Effect& e : *v)
                if (e.enabled && e.type == "redact_faces") redactions.push_back(&e);
    for (const Effect* e : liveEffects(seq, c))
        if (e->type == "redact_faces") redactions.push_back(e);
    for (const Effect* e : redactions) applyVideoEffect(*e, lt, src, pixelScale, sourceSeconds);
    auto ranAlready = [&](const Effect& e) {
        return e.type == "video_denoise" || e.type == "super_scale" || e.type == "motion_deblur" || e.type == "reframe_360" || e.type == "redact_faces" ||
               e.type == "stereo_3d" || e.type == "dirt_removal" || e.type == "dust_spots" || e.type == "lip_sync" || &e == sourceCdl ||
               &e == sourceRgc ||
               std::find(sourceLooks.begin(), sourceLooks.end(), &e) != sourceLooks.end();  // those ran already (Stereo 3D is placed below)
    };
    // A node graph (core/GradeGraph.h) runs where its first node's effect is in its list (or after the list): the
    // clip's in its stack, between its groups' pre-clip grades (the outer group's first) and post-clip grades (the
    // inner group's first), each of which may be a graph too; the effects in its nodes, and its shared nodes', run in it.
    auto runList = [&](const std::vector<Effect>& list, const GradeGraph& graph, Id owner) {
        bool ran = false;
        auto runGraph = [&] {
            if (!graph.empty() && !ran) applyGradeGraph(seq, graph, list, owner, lt, src, pixelScale, sourceSeconds, ranAlready);
            ran = true;
        };
        for (const Effect& e : list) {
            if (!graph.empty() && e.node != 0) {
                runGraph();
                continue;
            }
            if (!ranAlready(e)) applyVideoEffect(e, lt, src, pixelScale, sourceSeconds);
        }
        runGraph();
    };
    const std::vector<const ColorGroup*> groups = colorGroupsOf(seq, c);
    for (const ColorGroup* g : groups) runList(g->pre, g->preGrade, g->id);
    runList(c.effects, c.grade, c.id);
    for (auto g = groups.rbegin(); g != groups.rend(); ++g) runList((*g)->post, (*g)->postGrade, (*g)->postId);
    // Stereo 3D: in a stereoscopic sequence the eyes are moved apart by the clip's depth (into the screen when
    // positive, out of it when negative); half the separation each way.
    if (seq.stereo3d && !(c.isGenerator() && c.generator.type == "adjustment"))
        if (const Effect* s3d = enabledEffect(seq, c, "stereo_3d")) {
            const double half = s3d->p("depth", lt, 0) / 100.0 * SW / 2;
            g.px += o.eye ? half : -half;
        }
    // Graded scene-referred, layers are composited in light (dissolves and blend modes mix light).
    if (const SceneGrading* sg = currentSceneGrading()) convertExactly(src, *sg->working, *sg->linear);
    // Its transform's motion blur: the layer drawn at its transform at each time through the shutter, and the mean kept.
    const int SH = seq.height;
    const std::vector<Geometry> through = shutterGeometries(seq, c, lt, g, cs.mw, cs.mh, o.scale);
    gTransformDraws.fetch_add(through.empty() ? 1 : through.size());
    if (through.empty() && identityLayer(src, g, SW, SH, o.scale)) return std::move(src);  // a full-frame clip: no copy
    QRect area(0, 0, std::max(1, int(std::lround(SW * o.scale))), std::max(1, int(std::lround(SH * o.scale))));
    if (part) {
        area = through.empty() ? placedArea(g, SW, SH, o.scale) : QRect();
        for (const Geometry& gs : through) area = area.united(placedArea(gs, SW, SH, o.scale));
        part->x = area.x(), part->y = area.y();
        if (area.isEmpty()) return {};
    }
    Image placed;
    if (through.empty()) placed = transformLayer(src, g, SW, SH, o.scale, area);
    for (const Geometry& gs : through) {
        Image one = transformLayer(src, gs, SW, SH, o.scale, area);
        if (placed.empty()) placed = std::move(one);
        else
            for (size_t i = 0; i < placed.px.size(); ++i) placed.px[i] += one.px[i];
    }
    if (!through.empty()) {
        const float k = 1.0f / float(through.size());
        for (float& v : placed.px) v *= k;
    }
    if (!part) return placed;
    part->picture = std::move(placed);
    return {};
}

const Clip* clipAt(const Track& track, FrameTime t);  // (below)

// The clips whose clean plate is being made on this thread (a plate track whose picture reads the keyed clip's own
// track, such as a 3D model's texture, would otherwise make it again without end).
thread_local std::vector<const Clip*> tMakingPlate;

// What the clip's effects need for a clean plate: the picture on its Keyer's plate track at t, as its source gives it
// (before its own effects), and the space the clip's effects start in.
CleanPlateContext cleanPlateFor(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o) {
    CleanPlateContext out;
    out.space = &currentWorkingSpace();
    out.clip = uint64_t(c.id), out.media = uint64_t(c.mediaId);
    const int m = cleanPlateTrack(seq, c, t);
    if (m < 0 || std::find(tMakingPlate.begin(), tMakingPlate.end(), &c) != tMakingPlate.end()) return out;
    const Clip* pc = clipAt(seq.videoTracks[size_t(m)], t);
    if (!pc) return out;
    tMakingPlate.push_back(&c);
    ClipSource ps;
    const bool made = clipSource(p, seq, *pc, t, o, nullptr, false, ps) && !ps.src.empty();
    tMakingPlate.pop_back();
    if (made) out.plate = std::make_shared<const Image>(std::move(ps.src));
    return out;
}

// The clean plate a compositing graph's Keyer `keyer` (Clean Plate: Track) of clip `c` keys against: the picture on its
// plate track at t as its source gives it (as cleanPlateFor makes a clip's), in `space` (the colours the clip's layers
// come in, where the graph is drawn).
CleanPlateContext graphPlateFor(const Project& p, const Sequence& seq, const Clip& c, const Effect& keyer, FrameTime t, const RenderOptions& o,
                                const ColorSpace* space) {
    CleanPlateContext out;
    out.space = space;
    out.clip = uint64_t(c.id), out.media = uint64_t(c.mediaId);
    const int m = compositePlateTrack(seq, c, keyer, t - c.start);
    if (m < 0 || std::find(tMakingPlate.begin(), tMakingPlate.end(), &c) != tMakingPlate.end()) return out;
    const Clip* pc = clipAt(seq.videoTracks[size_t(m)], t);
    if (!pc || !pc->enabled) return out;
    tMakingPlate.push_back(&c);
    ClipSource ps;
    const bool made = clipSource(p, seq, *pc, t, o, nullptr, false, ps) && !ps.src.empty();
    tMakingPlate.pop_back();
    if (made) out.plate = std::make_shared<const Image>(std::move(ps.src));
    return out;
}

// The clips whose volume masks' passes are being made on this thread (as tMakingPlate).
thread_local std::vector<Id> tMakingPass;

// What the volume masks of clip `c` read their positions from (render/VolumeMask.h): the picture on each pass track at
// t as its source gives it (before that clip's own effects, in the colours the sequence's clips come in), made when a
// mask first asks for it, once a track. (`c`, `p`, `seq` and `o` must outlive the scope it is set in.)
VolumePassContext volumePassesFor(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o) {
    VolumePassContext out;
    auto made = std::make_shared<std::map<int, std::shared_ptr<const Image>>>();
    out.pass = [&p, &seq, &c, t, &o, made](int v) -> std::shared_ptr<const Image> {
        const int m = volumePassTrack(seq, c, v);
        if (m < 0) return nullptr;
        if (auto it = made->find(m); it != made->end()) return it->second;
        std::shared_ptr<const Image>& kept = (*made)[m];
        const Clip* pc = clipAt(seq.videoTracks[size_t(m)], t);
        if (!pc || !pc->enabled || std::find(tMakingPass.begin(), tMakingPass.end(), c.id) != tMakingPass.end()) return kept;
        tMakingPass.push_back(c.id);
        ClipSource ps;
        const bool ok = clipSource(p, seq, *pc, t, o, nullptr, false, ps) && !ps.src.empty();
        tMakingPass.pop_back();
        if (ok) kept = std::make_shared<const Image>(std::move(ps.src));
        return kept;
    };
    return out;
}

// `below` is what the tracks under the clip have made so far, for adjustment layers; `displayReferred` is told whether
// the layer came in display-referred (graded scene-referred: graphics, a display-referred clip).
Image clipLayer(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o,
                const Image* below, bool* displayReferred, PlacedPicture* part) {
    if (compositeShown(c)) return compositeLayer(p, seq, c, t, o, displayReferred);  // (its graph's output)
    ExpressionScope expressions(&p, &seq, &c, o.cancel);  // (core/Expression.h)
    GradeProjectScope gradeProject(&p);  // (matte nodes read their media from it)
    ClipSource cs;
    if (!clipSource(p, seq, c, t, o, below, false, cs)) return {};
    CleanPlateScope plateScope(cleanPlateFor(p, seq, c, t, o));
    VolumePassScope passScope(volumePassesFor(p, seq, c, t, o));  // (its volume masks' depth or position passes)
    Image layer = finishClipLayer(seq, c, o, cs, part);
    if (displayReferred) *displayReferred = cs.displayReferred;
    return layer;
}

// A title over the canvas as its layer (clipLayer) would be put there, but only the part of the frame it reaches is made
// and mixed: at 4K most of a title's time went on the clear rest. For a title as it is, where it is, in a sequence graded
// as shown; false, and nothing done, for any other clip.
bool titleOnto(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o, Image& canvas) {
    if (!c.isGenerator() || c.generator.type != "title" || c.blendMode != "normal" || !c.effects.empty() || !c.grade.empty() || seq.stereo3d ||
        currentSceneGrading() || compositeShown(c) || !colorGroupsOf(seq, c).empty())
        return false;
    ExpressionScope expressions(&p, &seq, &c, o.cancel);
    const FrameTime lt = t - c.start;
    const int SW = seq.width, SH = seq.height;
    const Geometry g = clipGeometry(c, lt, SW, SH, SW, SH, seq.fpsValue());
    int w, h;
    sourceSize(g, o.scale, int(SW * 4), int(SH * 4), w, h);
    if (w != canvas.width || h != canvas.height || !identityLayer(w, h, g, SW, SH, o.scale) || !shutterGeometries(seq, c, lt, g, SW, SH, o.scale).empty())
        return false;
    PlacedPicture title;
    {
        const SurfacePictureScope surfaceInputs(surfacePictures(p, seq, c, t, o));
        if (!renderTitlePart(c.generator, lt, w, h, double(w) / SW, c.duration, seq.fpsValue(), titlePathSource(p, seq, c, w, h),
                             titleLayerSource(p, seq, c, w, h), title))
            return false;
    }
    intoWorking(title.picture, rec709Space(), seq);
    blendPartOnto(canvas, title.picture, title.x, title.y);
    gTransformDraws.fetch_add(1);
    gTitleParts.fetch_add(1);
    return true;
}

// Blend modes that mean the same on light of any brightness (the rest are made for values from 0 to 1).
bool blendsLight(const std::string& mode) {
    return mode == "normal" || mode == "add" || mode == "multiply" || mode == "subtract" || mode == "difference" ||
           mode == "darken" || mode == "lighten";
}

// A layer blended onto the canvas in a sequence graded scene-referred, both in the light layers are composited in. A
// display-referred layer (graphics, a display-referred clip) is mixed with what is beneath as the display shows them, so
// it fades, and its edges soften, as it was made to (in light its white, the top of the output transform's range, would
// outshine anything beneath until it was nearly gone); a scene layer is mixed in light, or for a blend mode made for
// values from 0 to 1 on the log values of the working primaries.
void blendGraded(Image& canvas, const Image& layer, const std::string& mode, bool displayReferred, const SceneGrading& sg) {
    if (!displayReferred && blendsLight(mode)) {
        blendOnto(canvas, layer, mode, 1.0f);
        return;
    }
    if (layer.width != canvas.width || layer.height != canvas.height) return;
    // Only where the layer is: the rest of the canvas is left as it was, and where it is solid (normal), it is the layer
    // as it came. The pixels that mix are gathered, mixed in the values they mix in and put back.
    const bool normal = mode == "normal";
    const size_t n = size_t(canvas.width) * size_t(canvas.height);
    std::vector<size_t> mixed;
    for (size_t i = 0; i < n; ++i) {
        const float a = layer.px[i * 4 + 3];
        if (!(a > 0)) continue;
        if (normal && a >= 1) std::copy_n(&layer.px[i * 4], 4, &canvas.px[i * 4]);
        else mixed.push_back(i);
    }
    if (mixed.empty()) return;
    const int w = int(std::min<size_t>(mixed.size(), 1024)), h = int((mixed.size() + size_t(w) - 1) / size_t(w));
    Image under(w, h), over(w, h);
    for (size_t k = 0; k < mixed.size(); ++k) {
        std::copy_n(&canvas.px[mixed[k] * 4], 4, &under.px[k * 4]);
        std::copy_n(&layer.px[mixed[k] * 4], 4, &over.px[k * 4]);
    }
    if (displayReferred) {
        // (Worked out exactly both ways, so the table's error is not magnified going back.)
        outputTransform(under, *sg.linear, *sg.display, sg.peakNits, sg.kind, true);
        outputTransform(over, *sg.linear, *sg.display, sg.peakNits, sg.kind, true);
        blendOnto(under, over, mode, 1.0f);
        inverseOutputTransform(under, *sg.display, *sg.linear, sg.peakNits, sg.kind);
    } else {
        const ColorSpace& log = logColorSpace(sg.linear->primaries);
        convertExactly(under, *sg.linear, log);
        convertExactly(over, *sg.linear, log);
        blendOnto(under, over, mode, 1.0f);
        convertExactly(under, log, *sg.linear);
    }
    for (size_t k = 0; k < mixed.size(); ++k) std::copy_n(&under.px[k * 4], 4, &canvas.px[mixed[k] * 4]);
}

const Clip* findClip(const Track& t, Id id) {
    if (!id) return nullptr;
    for (const auto& c : t.clips)
        if (c.id == id) return &c;
    return nullptr;
}

}  // namespace

namespace {

const Clip* clipAt(const Track& track, FrameTime t) {
    const auto it = std::partition_point(track.clips.begin(), track.clips.end(),
                                         [t](const Clip& c) { return c.end() <= t; });
    return (it != track.clips.end() && it->start <= t && it->enabled) ? &*it : nullptr;
}

const Effect* trackMatteOf(const Clip& c) {
    for (const Effect& e : c.effects)
        if (e.enabled && e.type == "track_matte") return &e;
    return nullptr;
}

// The track a clip on track `ti` takes its matte from, or -1.
int matteTrack(const Sequence& seq, size_t ti, const Clip& c, const Effect& e, FrameTime t) {
    const int v = int(std::lround(e.p("track", t - c.start, 0)));
    const int m = v <= 0 ? int(ti) + 1 : v - 1;
    return m >= 0 && m < int(seq.videoTracks.size()) && m != int(ti) ? m : -1;
}

// `layer` (premultiplied) shown through the matte's alpha or luma, or the reverse.
void applyTrackMatte(Image& layer, const Image& matte, bool luma, bool reverse) {
    parallelRows(layer.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < layer.width; ++x) {
                float m = 0;
                if (x < matte.width && y < matte.height) {
                    const float* q = matte.at(x, y);
                    m = luma ? std::clamp(0.2126f * q[0] + 0.7152f * q[1] + 0.0722f * q[2], 0.0f, 1.0f) : q[3];
                }
                if (reverse) m = 1 - m;
                float* p = layer.at(x, y);
                for (int k = 0; k < 4; ++k) p[k] *= m;
            }
    });
}

// A clip's Sky Replacement taking its sky from a track (as compositing finds it), or null.
const Effect* skyTrackEffect(const Sequence& seq, const Clip& c, FrameTime t) {
    const Effect* e = enabledEffect(seq, c, "sky_replace");
    return e && std::lround(e->p("source", t - c.start, 0)) == 0 ? e : nullptr;
}

}  // namespace

int cleanPlateTrack(const Sequence& seq, const Clip& c, FrameTime t, bool hiddenOnly) {
    const FrameTime lt = t - c.start;
    const Effect* key = nullptr;
    for (const Effect* e : gradeChain(seq, c))
        if (e->enabled && e->type == "screen_key" && std::lround(e->p("clean_plate", lt, 0)) == 2) {
            key = e;
            break;
        }
    if (!key || (hiddenOnly && key->p("plate_hide", lt, 1) <= 0.5)) return -1;
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti) {
        const auto& clips = seq.videoTracks[ti].clips;
        if (clips.empty() || &c < clips.data() || &c >= clips.data() + clips.size()) continue;
        const int v = int(std::lround(key->p("plate_track", lt, 0)));
        const int m = v <= 0 ? int(ti) + 1 : v - 1;
        return m >= 0 && m < int(seq.videoTracks.size()) && m != int(ti) ? m : -1;
    }
    return -1;
}

std::vector<bool> hiddenMatteTracks(const Sequence& seq, FrameTime t) {
    std::vector<bool> hidden(seq.videoTracks.size(), false);
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti)
        if (const Clip* c = clipAt(seq.videoTracks[ti], t)) {
            if (const Effect* e = trackMatteOf(*c); e && e->p("hide", t - c->start, 1) > 0.5)
                if (const int m = matteTrack(seq, ti, *c, *e, t); m >= 0) hidden[size_t(m)] = true;
            if (const Effect* e = skyTrackEffect(seq, *c, t); e && e->p("hide", t - c->start, 1) > 0.5)
                if (const int m = matteTrack(seq, ti, *c, *e, t); m >= 0) hidden[size_t(m)] = true;
            // A Displace by Layer's map.
            if (const Effect* e = enabledEffect(seq, *c, "displace_by_layer");
                e && std::lround(e->p("source", t - c->start, 0)) == 0 && e->p("hide", t - c->start, 1) > 0.5)
                if (const int m = matteTrack(seq, ti, *c, *e, t); m >= 0) hidden[size_t(m)] = true;
            // A Keyer's clean plate.
            if (const int m = cleanPlateTrack(seq, *c, t, true); m >= 0) hidden[size_t(m)] = true;
            // A volume mask's depth or position pass.
            for (int m : volumePassTracks(seq, *c, t, true)) hidden[size_t(m)] = true;
            // A compositing graph's Keyer's clean plate.
            for (int m : compositePlateTracks(seq, *c, t, true)) hidden[size_t(m)] = true;
            // A track an OpenFX plugin takes as an input (a matte, a second picture), as a track matte's is.
            for (const Effect& e : c->effects)
                if (e.enabled && e.type == "ofx")
                    for (const auto& [key, value] : e.strings)
                        if (key.rfind("input.", 0) == 0)
                            if (const int m = ofxInputTrack(seq, value); m >= 0 && m != int(ti)) hidden[size_t(m)] = true;
            // A depth map made into depth, and a deep holdout, when they are to be hidden.
            if (const Effect* e = enabledEffect(seq, *c, "make_deep"); e && std::lround(e->p("source", t - c->start, 0)) == 0 &&
                                                                     e->p("hide", t - c->start, 1) > 0.5)
                if (const int m = matteTrack(seq, ti, *c, *e, t); m >= 0) hidden[size_t(m)] = true;
            if (const Effect* e = enabledEffect(seq, *c, "deep_holdout"); e && e->p("hide", t - c->start, 0) > 0.5)
                if (const int m = matteTrack(seq, ti, *c, *e, t); m >= 0) hidden[size_t(m)] = true;
            // The picture lighting a 3D model.
            if (c->isGenerator() && c->generator.type == "model3d" && c->generator.p("env_hide", t - c->start, 1) > 0.5)
                if (const int m = modelLightTrack(seq, ti, *c, t); m >= 0) hidden[size_t(m)] = true;
            // The picture projected onto a 3D model.
            if (c->isGenerator() && c->generator.type == "model3d" && c->generator.p("proj_hide", t - c->start, 1) > 0.5)
                if (const int m = modelProjectionTrack(seq, ti, *c, t); m >= 0) hidden[size_t(m)] = true;
            // The picture on a 3D model's surface.
            if (c->isGenerator() && c->generator.type == "model3d" && c->generator.p("texture_hide", t - c->start, 1) > 0.5)
                if (const int m = modelTextureTrack(seq, ti, *c, t); m >= 0) hidden[size_t(m)] = true;
            // The tracks an open surface's inputs take their pictures from.
            if (c->isGenerator() && usesSurface(c->generator, t - c->start))
                for (const SurfaceSetting& in : surfaceSettings())
                    if (in.mapped)
                        if (const int m = ofxInputTrack(seq, c->generator.s(std::string("pbr_") + in.name + "_map")); m >= 0 && m != int(ti))
                            hidden[size_t(m)] = true;
        }
    return hidden;
}

namespace {

// The name Smooth Cut's flow is kept under (render/Retime's frameFlow): the transition, its pair, the frame's size and
// eye, and whether it is morphed as the display shows it.
std::string smoothCutKey(const Transition& tr, FrameTime from, FrameTime to, int W, int H, const RenderOptions& o, bool shown) {
    return "smooth#" + std::to_string(tr.id) + '@' + std::to_string(from) + '-' + std::to_string(to) + '#' + std::to_string(W) + 'x' +
           std::to_string(H) + (o.eye ? "#R" : "") + (shown ? "#shown" : "");
}

// A transition's picture at t (from to `to` on its track), on the CPU.
// (`finish`, when given, does what compositing does to each clip's layer at the time it shows: Sky Replacement)
// (`displayReferred`, when given, is told whether the picture is mixed as the display shows it: graded scene-referred,
// a transition from or to a display-referred clip is, as blendGraded mixes such layers)
Image transitionLayer(const Project& p, const Sequence& seq, const Track& track, const Transition& tr, FrameTime from, FrameTime to,
                      FrameTime t, const RenderOptions& o, const Image* below, int W, int H,
                      const std::function<void(const Clip&, FrameTime, Image&)>& finish = {}, bool* displayReferred = nullptr) {
    const Clip* A = findClip(track, tr.clipA);
    const Clip* B = findClip(track, tr.clipB);
    const double u = std::min(1.0, (double(t - from) + tr.phase) / double(std::max<FrameTime>(1, to - from)));
    bool shown = false;
    auto layerOf = [&](const Clip& c, FrameTime at) {
        bool display = false;
        Image l = clipLayer(p, seq, c, at, o, below, &display);
        if (finish) finish(c, at, l);
        // (a 3D Layer stays turned as it mixes: its card, flattened, in place of the flat picture)
        const bool model = c.isGenerator() && c.generator.type == "model3d";
        if (const Effect* l3 = model ? nullptr : enabledEffect(seq, c, "layer_3d"); l3 && !l.empty() && l.width == W && l.height == H) {
            Image card;
            std::string error;
            if (renderClipLayer3D(p, seq, c, *l3, at, l, double(W) / seq.width, card, nullptr, &error,
                                  [&](const Clip& k) { return clipLayer(p, seq, k, at, o, nullptr); }))
                l = std::move(card);
            else if (o.issues && !error.empty()) o.issues->note(error);
        }
        shown |= display;
        return l;
    };
    if (displayReferred) *displayReferred = false;
    if (tr.type == "smooth_cut" && A && A->enabled && B && B->enabled) {
        // The first frame of the transition morphs into its last along their optical flow
        // (the pair is the same throughout, so its flow is measured once).
        Image la = layerOf(*A, from), lb = layerOf(*B, to - 1);
        // (Graded scene-referred with a display-referred side, morphed as the display shows them, as below.)
        const SceneGrading* sg = shown ? currentSceneGrading() : nullptr;
        if (sg)
            for (Image* l : {&la, &lb}) outputTransform(*l, *sg->linear, *sg->display, sg->peakNits, sg->kind, true);
        Image mix = la.width == W && la.height == H && lb.width == W && lb.height == H
                        ? interpolateFrames(la, lb, u, smoothCutKey(tr, from, to, W, H, o, sg != nullptr))
                        : transitionMix("cross_dissolve", tr.params, la, lb, u, W, H);
        if (sg) {
            inverseOutputTransform(mix, *sg->display, *sg->linear, sg->peakNits, sg->kind);
            if (displayReferred) *displayReferred = true;
        }
        return mix;
    }
    Image la = (A && A->enabled) ? layerOf(*A, t) : Image();
    Image lb = (B && B->enabled) ? layerOf(*B, t) : Image();
    const SceneGrading* sg = currentSceneGrading();
    const double at = double(t - from), scale = double(W) / std::max(1, seq.width);  // (an OpenFX transition's frame and scale)
    if (!sg || !shown) return transitionMix(tr.type, tr.params, la, lb, u, W, H, at, scale);
    for (Image* l : {&la, &lb}) outputTransform(*l, *sg->linear, *sg->display, sg->peakNits, sg->kind, true);
    Image mix = transitionMix(tr.type, tr.params, la, lb, u, W, H, at, scale);
    inverseOutputTransform(mix, *sg->display, *sg->linear, sg->peakNits, sg->kind);
    if (displayReferred) *displayReferred = true;
    return mix;
}

const Transition* activeTransition(const Track& track, FrameTime t, FrameTime& from, FrameTime& to) {
    for (const auto& tr : track.transitions) {
        FrameTime a, b;
        if (edit::transitionRange(track, tr, a, b) && t >= a && t < b) {
            from = a;
            to = b;
            return &tr;
        }
    }
    return nullptr;
}

// What track `m` shows at t (a transition's mix while one runs), on the CPU.
// (`displayReferred`, when given, is told whether it is mixed as the display shows it.)
Image trackPicture(const Project& p, const Sequence& seq, size_t m, FrameTime t, const RenderOptions& o, int W, int H,
                   bool* displayReferred = nullptr) {
    ExpressionScope expressions(&p, &seq, nullptr, o.cancel);  // (core/Expression.h)
    if (displayReferred) *displayReferred = false;
    const Track& track = seq.videoTracks[m];
    FrameTime from = 0, to = 0;
    if (const Transition* tr = activeTransition(track, t, from, to))
        return transitionLayer(p, seq, track, *tr, from, to, t, o, nullptr, W, H, {}, displayReferred);
    if (const Clip* c = clipAt(track, t)) return clipLayer(p, seq, *c, t, o, nullptr, displayReferred);
    return {};
}

namespace {
thread_local int tOfxInputDepth = 0;
}

bool clipGeometry(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, Geometry& g);  // (below)

// What a picture on the canvas shows seen back through clip `c`'s transform at t: the part of it over each point of the
// clip's own frame, as a mask drawn on the clip lines up (unchanged when the clip has no frame there).
void canvasIntoFrame(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o, Image& canvas) {
    const int W = std::max(1, int(std::lround(seq.width * o.scale))), H = std::max(1, int(std::lround(seq.height * o.scale)));
    Geometry g;
    if (canvas.empty() || !clipGeometry(p, seq, c, t, g) || g.mw <= 0 || g.mh <= 0) return;
    const double cr = std::cos(g.rot), sn = std::sin(g.rot);
    const int pw = std::clamp(int(std::lround(g.mw * std::fabs(g.sx) * o.scale)), 1, 4 * W);
    const int ph = std::clamp(int(std::lround(g.mh * std::fabs(g.sy) * o.scale)), 1, 4 * H);
    Image frame(pw, ph);
    std::fill(frame.px.begin(), frame.px.end(), 0.0f);
    for (int j = 0; j < ph; ++j)
        for (int i = 0; i < pw; ++i) {
            const double rx = ((i + 0.5) / pw * g.mw - g.mw / 2 - g.ax) * g.sx, ry = ((j + 0.5) / ph * g.mh - g.mh / 2 - g.ay) * g.sy;
            const double X = (seq.width / 2.0 + g.px + rx * cr - ry * sn) * o.scale * canvas.width / W - 0.5;
            const double Y = (seq.height / 2.0 + g.py + rx * sn + ry * cr) * o.scale * canvas.height / H - 0.5;
            if (X < -0.5 || Y < -0.5 || X > canvas.width - 0.5 || Y > canvas.height - 0.5) continue;
            const int x0 = std::clamp(int(std::floor(X)), 0, canvas.width - 1), y0 = std::clamp(int(std::floor(Y)), 0, canvas.height - 1);
            const int x1 = std::min(x0 + 1, canvas.width - 1), y1 = std::min(y0 + 1, canvas.height - 1);
            const float fx = float(std::clamp(X - x0, 0.0, 1.0)), fy = float(std::clamp(Y - y0, 0.0, 1.0));
            float* d = frame.at(i, j);
            for (int k = 0; k < 4; ++k)
                d[k] = (canvas.at(x0, y0)[k] * (1 - fx) + canvas.at(x1, y0)[k] * fx) * (1 - fy) +
                       (canvas.at(x0, y1)[k] * (1 - fx) + canvas.at(x1, y1)[k] * fx) * fy;
        }
    canvas = std::move(frame);
}

bool ofxInputPicture(const Project& p, const Sequence& seq, const Clip& c, const RenderOptions& o, const std::string& connection, double at,
                     Image& pic) {
    // (an input whose picture runs a plug-in connected back here ends after a step)
    if (tOfxInputDepth >= 2) return false;
    struct Depth {
        Depth() { ++tOfxInputDepth; }
        ~Depth() { --tOfxInputDepth; }
    } depth;
    const FrameTime t = c.start + FrameTime(std::floor(at + 1e-6));
    const int W = std::max(1, int(std::lround(seq.width * o.scale))), H = std::max(1, int(std::lround(seq.height * o.scale)));
    // What the input shows on the canvas, seen back through the clip's transform (where the effect works).
    auto intoFrame = [&](Image& canvas) { canvasIntoFrame(p, seq, c, t, o, canvas); };
    if (const int m = ofxInputTrack(seq, connection); m >= 0) {
        // What the track shows (not the clip's own track).
        const auto own = edit::locate(seq, c.id);
        if (own && own->track.kind == TrackKind::Video && own->track.index == m) return false;
        pic = trackPicture(p, seq, size_t(m), t, o, W, H);
        intoFrame(pic);
        return !pic.empty();
    }
    if (connection.rfind("media:", 0) == 0) {
        // A bin item, placed as a new clip would be over this clip's span.
        const Id id = Id(std::strtoull(connection.c_str() + 6, nullptr, 10));
        const MediaItem* m = p.findMedia(id);
        if (!m) return false;
        Clip tc;
        tc.mediaId = id;
        tc.start = c.start;
        tc.duration = c.duration;
        tc.motion = makeEffect("transform", 0);
        tc.timing = makeEffect("time", 0);
        tc.audio = makeEffect("volume", 0);
        pic = clipLayer(p, seq, tc, t, o, nullptr);
        intoFrame(pic);
        return !pic.empty();
    }
    return false;
}

namespace {
thread_local int tSurfaceInputDepth = 0;
}

// A track's picture as it shows on the canvas (never the clip's own track's), a bin item's placed as a new clip would be
// over the clip's span and cut to its own frame; a step deep at most where such a picture holds an open surface taking
// pictures in turn.
SurfacePictures surfacePictures(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o) {
    if (!c.isGenerator() || !usesSurface(c.generator, t - c.start)) return {};
    return [&p, &seq, &c, &o, t](const std::string& connection) -> Image {
        if (tSurfaceInputDepth >= 2) return {};
        struct Depth {
            Depth() { ++tSurfaceInputDepth; }
            ~Depth() { --tSurfaceInputDepth; }
        } depth;
        if (const int m = ofxInputTrack(seq, connection); m >= 0) {
            const auto own = edit::locate(seq, c.id);
            if (own && own->track.kind == TrackKind::Video && int(own->track.index) == m) return {};
            const int W = std::max(1, int(std::lround(seq.width * o.scale))), H = std::max(1, int(std::lround(seq.height * o.scale)));
            return trackPicture(p, seq, size_t(m), t, o, W, H);
        }
        if (connection.rfind("media:", 0) == 0) {
            const Id id = Id(std::strtoull(connection.c_str() + 6, nullptr, 10));
            if (!p.findMedia(id)) return {};
            Clip tc;
            tc.mediaId = id;
            tc.start = c.start;
            tc.duration = c.duration;
            tc.motion = makeEffect("transform", 0);
            tc.timing = makeEffect("time", 0);
            tc.audio = makeEffect("volume", 0);
            Image pic = clipLayer(p, seq, tc, t, o, nullptr);
            canvasIntoFrame(p, seq, tc, t, o, pic);
            return pic;
        }
        return {};
    };
}

bool clipGeometry(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, Geometry& g);  // (below)

// Where canvas pixel (X, Y) of a layer at `scale` falls in the clip's own frame (fractions of it), through its
// transform; false beyond the frame.
bool canvasToFrame(const Sequence& seq, const Geometry& g, double scale, int X, int Y, double& u, double& v) {
    const double cr = std::cos(g.rot), sn = std::sin(g.rot);
    const double xs = (X + 0.5) / scale - seq.width / 2.0 - g.px, ys = (Y + 0.5) / scale - seq.height / 2.0 - g.py;
    const double rx = xs * cr + ys * sn, ry = -xs * sn + ys * cr;
    u = (rx / g.sx + g.mw / 2 + g.ax) / g.mw, v = (ry / g.sy + g.mh / 2 + g.ay) / g.mh;
    return u >= 0 && v >= 0 && u <= 1 && v <= 1;
}

ClipDepthSource clipDepthSource(const MediaItem& m, const Sequence& seq, const Clip& c, FrameTime lt, int eye, double seconds) {
    ClipDepthSource s;
    if (m.kind != MediaKind::Video || !c.layer.empty()) return s;
    s.path = eye ? eyePath(m.path, 1) : m.path;
    s.seconds = seconds;
    if (const Effect* vr = enabledEffect(seq, c, "reframe_360")) {
        s.sphere = true;
        s.yaw = vr->p("yaw", lt, 0), s.pitch = vr->p("pitch", lt, 0), s.roll = vr->p("roll", lt, 0), s.fov = vr->p("fov", lt, 100);
        s.view = SphereView(std::clamp(wholeInt(vr->p("projection", lt, 0)), 0, 2));
        s.span = projectionSpan(m.projection);
        s.aspect = double(std::max(1, seq.height)) / std::max(1, seq.width);  // (a view at the sequence's shape)
    }
    return s;
}

std::shared_ptr<const DepthMap> analysedClipDepth(const ClipDepthSource& s) {
    if (s.path.empty() || s.seconds < 0) return nullptr;
    std::shared_ptr<const DepthMap> d = analysedDepth(s.path, s.seconds);
    if (!d || !s.sphere) return d;
    // The view's part of the sphere's depth, at the analysis's own detail: as many pixels across as the view's share of
    // the sphere's longitude takes of the analysis.
    const double across = s.view == SphereView::Flat ? std::clamp(s.fov, 20.0, 170.0) : 180.0;
    const int w = std::clamp(int(std::lround(d->width * across / std::max(1.0, s.span))), 2, 2048);
    const int h = std::clamp(int(std::lround(w * s.aspect)), 1, 2048);
    // (the last few, for a paused or repainted frame)
    struct Kept {
        std::shared_ptr<const DepthMap> from;
        double yaw, pitch, roll, fov, span;
        SphereView view;
        int w, h;
        std::shared_ptr<const DepthMap> view_;
    };
    static std::mutex mutex;
    static std::deque<Kept> kept;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        for (const Kept& k : kept)
            if (k.from == d && k.yaw == s.yaw && k.pitch == s.pitch && k.roll == s.roll && k.fov == s.fov && k.span == s.span &&
                k.view == s.view && k.w == w && k.h == h)
                return k.view_;
    }
    auto out = std::make_shared<DepthMap>();
    static_cast<ValueMap&>(*out) = reframeEquirectValues(*d, s.yaw, s.pitch, s.roll, s.fov, s.view, w, h, s.span);
    if (out->empty()) return nullptr;
    const std::lock_guard<std::mutex> lock(mutex);
    kept.push_front({d, s.yaw, s.pitch, s.roll, s.fov, s.span, s.view, w, h, out});
    if (kept.size() > 4) kept.pop_back();
    return out;
}

// The analysed depth of what each visible clip of `seq` at `t` shows, composited bottom to top onto its frame (w x h)
// as the clips' pictures are: each clip's picture is drawn at this size (its effects, masks and keys, its transform and
// opacity, a track matte) and its depth goes over what is below by the picture's own alpha, so a keyed or masked clip's
// holes show the depth beneath. An analysed clip's depth goes over what is below; one without an analysis hides what is
// below (the still model's shows there); a nested sequence brings its own, made the same way. A transition mixes its
// two clips' depths as it mixes their pictures (a dissolve by its progress, a wipe or a push where each picture is), and
// a clip with a blend mode other than Normal gives its depth where the blend shows it: by how far the blended picture
// is from what was beneath against how far it is from the clip's own (a Lighten shows the clip where it is the
// lighter, a Screen of a dark picture leaves what is beneath).
bool compositeDepth(const Project& p, const Sequence& seq, FrameTime t, const RenderOptions& o, int w, int h, std::vector<float>& depth,
                    std::vector<float>& cover) {
    const size_t n = size_t(w) * size_t(h);
    depth.assign(n, 0.0f);
    cover.assign(n, 0.0f);
    if (o.depth > 8 || w <= 0 || h <= 0) return false;
    bool any = false;
    const double scale = double(w) / std::max(1, seq.width);
    RenderOptions lo = o;  // (the pictures at the depth's size)
    lo.scale = scale;
    lo.soloVideoTrack = -1;
    const int solo = o.soloVideoTrack;
    const std::vector<bool> hiddenMatte = hiddenMatteTracks(seq, t);
    Image canvas(w, h);  // the pictures so far, for the blend modes' shares
    auto sampled = [](const std::vector<float>& v, int W, int H, double u, double vv) {
        const double x = std::clamp(u * W - 0.5, 0.0, double(W - 1)), y = std::clamp(vv * H - 0.5, 0.0, double(H - 1));
        const int x0 = int(x), y0 = int(y), x1 = std::min(W - 1, x0 + 1), y1 = std::min(H - 1, y0 + 1);
        const float tx = float(x - x0), ty = float(y - y0);
        auto at = [&](int X, int Y) { return v[size_t(Y) * size_t(W) + size_t(X)]; };
        return (at(x0, y0) * (1 - tx) + at(x1, y0) * tx) * (1 - ty) + (at(x0, y1) * (1 - tx) + at(x1, y1) * tx) * ty;
    };
    // A clip's picture at the depth's size (resampled where rounding made it a pixel off) and, encoded as a picture, its
    // depth: (depth x known x alpha, known x alpha, 0, alpha), known 1 where it has an analysis (a nested one's cover).
    struct Layer {
        Image picture, coded;
        bool known = false;
    };
    auto layerOf = [&](const Clip& c, FrameTime at, size_t ti) {
        Layer out;
        Geometry g;
        if (!c.enabled || !clipGeometry(p, seq, c, at, g) || g.opacity <= 0) return out;
        Image pic = clipLayer(p, seq, c, at, lo, nullptr);
        if (pic.empty()) return out;
        if (pic.width != w || pic.height != h) pic = resizeImage(pic, w, h);
        if (const Effect* e = trackMatteOf(c))
            if (const int m = matteTrack(seq, ti, c, *e, at); m >= 0) {
                Image matte;
                if (const Clip* mc = clipAt(seq.videoTracks[size_t(m)], at)) matte = clipLayer(p, seq, *mc, at, lo, nullptr);
                if (!matte.empty() && (matte.width != w || matte.height != h)) matte = resizeImage(matte, w, h);
                applyTrackMatte(pic, matte, e->p("composite", at - c.start, 0) > 0.5, e->p("reverse", at - c.start, 0) > 0.5);
            }
        const FrameTime lt = at - c.start;
        const MediaItem* m = c.isGenerator() ? nullptr : p.findMedia(c.mediaId);
        // What the clip brings: a map over its frame and how much of it is known (1, or a nested one's own cover).
        std::shared_ptr<const DepthMap> analysed;
        std::vector<float> nd, nc;
        int nw = 0, nh = 0;
        if (m && m->kind == MediaKind::Sequence) {
            if (const Sequence* nested = p.findSequence(m->sequenceId); nested && nested != &seq) {
                RenderOptions no = o;
                no.depth = o.depth + 1;
                no.soloVideoTrack = nested->multicam ? std::clamp(c.angle, 0, std::max(0, int(nested->videoTracks.size()) - 1)) : -1;
                nw = std::clamp(int(std::lround(nested->width * std::min(1.0, 512.0 / std::max(1, std::max(nested->width, nested->height))))), 1, 512);
                nh = std::clamp(int(std::lround(double(nw) * nested->height / std::max(1, nested->width))), 1, 512);
                const FrameTime nf = FrameTime(std::floor(c.sourceFrameAt(at) * nested->fpsValue() / seq.fpsValue() + 1e-6));
                if (!compositeDepth(p, *nested, nf, no, nw, nh, nd, nc)) nd.clear(), nc.clear();
            }
        } else if (m && m->kind == MediaKind::Video && m->hasVideo) {
            const double fd = m->fps.valid() ? 1.0 / m->fps.toDouble() : 1.0 / 30;
            const double sec = std::clamp(c.sourceFrameAt(at) / seq.fpsValue(), 0.0, std::max(0.0, m->duration - fd * 0.5));
            int eye = 0;
            if (!m->stereo.empty()) {
                eye = o.eye;
                if (const Effect* s3d = enabledEffect(seq, c, "stereo_3d"); s3d && s3d->p("swap_eyes", lt, 0) > 0.5) eye = 1 - eye;
                if (eye && !fileOnline(m->path)) eye = 0;
            }
            analysed = analysedClipDepth(clipDepthSource(*m, seq, c, lt, eye, sec));
        }
        out.known = analysed || !nc.empty();
        out.coded = Image(w, h);
        for (int Y = 0; Y < h; ++Y)
            for (int X = 0; X < w; ++X) {
                const float a = pic.at(X, Y)[3];
                if (!(a > 0)) continue;
                float* q = out.coded.at(X, Y);
                q[3] = std::min(a, 1.0f);
                if (!out.known) continue;
                double u, v;
                canvasToFrame(seq, g, scale, X, Y, u, v);  // (beyond the frame, a glow or shadow, its edge's)
                u = std::clamp(u, 0.0, 1.0), v = std::clamp(v, 0.0, 1.0);
                float d = 0, k = 0;
                if (analysed) d = analysed->at(u, v), k = 1;
                else {
                    k = sampled(nc, nw, nh, u, v);
                    d = k > 1e-6f ? sampled(nd, nw, nh, u, v) / k : 0.0f;  // (the nested depth is premultiplied by its cover)
                }
                q[0] = d * k * q[3], q[1] = k * q[3];
            }
        out.picture = std::move(pic);
        return out;
    };
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti) {
        const Track& track = seq.videoTracks[ti];
        if (solo >= 0 ? int(ti) != solo : track.muted) continue;
        if (solo < 0 && hiddenMatte[ti]) continue;
        Layer layer;
        const Clip* top = nullptr;
        FrameTime from = 0, to = 0;
        if (const Transition* tr = activeTransition(track, t, from, to)) {
            const Clip* A = findClip(track, tr->clipA);
            const Clip* B = findClip(track, tr->clipB);
            top = B ? B : A;
            const double u = std::min(1.0, (double(t - from) + tr->phase) / double(std::max<FrameTime>(1, to - from)));
            // (a Smooth Cut's morph, and an OpenFX transition's own mix, taken as a dissolve)
            const std::string kind = tr->type == "smooth_cut" || tr->type == "ofx" ? "cross_dissolve" : tr->type;
            Layer a = A ? layerOf(*A, t, ti) : Layer(), b = B ? layerOf(*B, t, ti) : Layer();
            layer.known = a.known || b.known;
            layer.picture = transitionMix(kind, tr->params, a.picture, b.picture, u, w, h, double(t - from), scale);
            // The depths mixed as the pictures are, less what the mix brings of its own (a dip's colour: no depth).
            layer.coded = transitionMix(kind, tr->params, a.coded, b.coded, u, w, h, double(t - from), scale);
            const Image none = transitionMix(kind, tr->params, Image(), Image(), u, w, h, double(t - from), scale);
            for (size_t i = 0; i < n && !none.empty(); ++i)
                for (int k = 0; k < 2; ++k) layer.coded.px[i * 4 + size_t(k)] = std::max(0.0f, layer.coded.px[i * 4 + size_t(k)] - none.px[i * 4 + size_t(k)]);
        } else if (const Clip* c = clipAt(track, t)) {
            top = c;
            layer = layerOf(*c, t, ti);
        }
        if (layer.picture.empty() || layer.coded.empty()) continue;
        any = any || layer.known;
        const std::string& mode = top ? top->blendMode : std::string("normal");
        Image blended;
        if (mode != "normal") {
            blended = canvas;
            blendOnto(blended, layer.picture, mode, 1.0f);
        }
        for (size_t i = 0; i < n; ++i) {
            const float* q = &layer.coded.px[i * 4];
            float a = std::clamp(q[3], 0.0f, 1.0f), d = q[0], k = q[1];
            if (!(a > 0)) continue;
            if (!blended.empty()) {
                // How much of the blend is the clip's: how far the result is from what was beneath, against how far it
                // is from the clip's own colour (straight colours, weighted as their luma).
                const float* under = &canvas.px[i * 4];
                const float* own = &layer.picture.px[i * 4];
                const float* got = &blended.px[i * 4];
                const float wt[3] = {0.2126f, 0.7152f, 0.0722f};
                float fromUnder = 0, fromOwn = 0;
                for (int c = 0; c < 3; ++c) {
                    const float cu = under[3] > 1e-6f ? under[c] / under[3] : 0.0f, co = own[3] > 1e-6f ? own[c] / own[3] : 0.0f;
                    const float cg = got[3] > 1e-6f ? got[c] / got[3] : 0.0f;
                    fromUnder += wt[c] * std::fabs(cg - cu), fromOwn += wt[c] * std::fabs(cg - co);
                }
                const float share = under[3] <= 1e-6f ? 1.0f : fromUnder + fromOwn > 1e-6f ? fromUnder / (fromUnder + fromOwn) : 0.5f;
                a *= share, d *= share, k *= share;
            }
            depth[i] = depth[i] * (1 - a) + d;
            cover[i] = cover[i] * (1 - a) + k;
        }
        if (!blended.empty()) canvas = std::move(blended);
        else blendOnto(canvas, layer.picture, "normal", 1.0f);
    }
    return any;
}

std::shared_ptr<const NestedDepth> sequenceDepth(const Project& p, const Sequence& seq, FrameTime t, const RenderOptions& o, int w, int h) {
    if (w <= 0 || h <= 0) return nullptr;
    // (at the depth models' detail, not the picture's)
    const double k = std::min(1.0, 1024.0 / std::max(w, h));
    auto out = std::make_shared<NestedDepth>();
    out->width = std::max(1, int(std::lround(w * k))), out->height = std::max(1, int(std::lround(h * k)));
    if (!compositeDepth(p, seq, t, o, out->width, out->height, out->depth, out->cover)) return nullptr;
    return out;
}

std::shared_ptr<const DepthMap> nestedDepthOver(const NestedDepth& n, const DepthMap* base) {
    auto out = std::make_shared<DepthMap>();
    out->width = n.width, out->height = n.height;
    out->values.resize(n.depth.size());
    for (int y = 0; y < n.height; ++y)
        for (int x = 0; x < n.width; ++x) {
            const size_t i = size_t(y) * size_t(n.width) + size_t(x);
            const float under = base && !base->empty() ? base->at((x + 0.5) / n.width, (y + 0.5) / n.height) : 0.0f;
            out->values[i] = n.depth[i] + (1 - n.cover[i]) * under;
        }
    return out;
}

// A clip effect's mask (empty: none) drawn over the clip's own frame and carried onto the canvas, for the effects run
// where tracks are composited: `layer` (null for a mask that does not look at the picture, maskSeesPicture's false)
// on a canvas LW by LH pixels.
std::vector<float> effectMaskOnCanvas(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o,
                                      const Effect& e, const Image* layer, int LW, int LH) {
    const FrameTime lt = t - c.start;
    std::vector<float> mask;
    // A mask on the effect is drawn over the clip's own frame, as every effect's is: made there, from the layer seen
    // back through the clip's transform, and carried onto the canvas the same way (so a moved, turned or keyed picture
    // keeps it in place).
    Geometry g;
    if (hasMask(e, lt) && clipGeometry(p, seq, c, t, g)) {
        const double cr = std::cos(g.rot), sn = std::sin(g.rot);
        const int pw = std::clamp(int(std::lround(g.mw * std::fabs(g.sx) * o.scale)), 1, 4 * LW);
        const int ph = std::clamp(int(std::lround(g.mh * std::fabs(g.sy) * o.scale)), 1, 4 * LH);
        Image pic(pw, ph);
        for (int j = 0; j < ph; ++j)
            for (int i = 0; i < pw; ++i) {
                const double rx = ((i + 0.5) / pw * g.mw - g.mw / 2 - g.ax) * g.sx, ry = ((j + 0.5) / ph * g.mh - g.mh / 2 - g.ay) * g.sy;
                const int X = int(std::floor((seq.width / 2.0 + g.px + rx * cr - ry * sn) * o.scale));
                const int Y = int(std::floor((seq.height / 2.0 + g.py + rx * sn + ry * cr) * o.scale));
                if (layer && X >= 0 && Y >= 0 && X < LW && Y < LH) std::copy(layer->at(X, Y), layer->at(X, Y) + 4, pic.at(i, j));
            }
        const std::vector<float> m = effectMatte(e, lt, pic, effectPixelScale(c, lt, g.sx, g.mw, pw), c.sourceFrameAt(t) / seq.fpsValue());
        if (m.size() == size_t(pw) * size_t(ph)) {
            mask.assign(size_t(LW) * size_t(LH), 0.0f);
            for (int Y = 0; Y < LH; ++Y)
                for (int X = 0; X < LW; ++X) {
                    double u, v;
                    if (!canvasToFrame(seq, g, o.scale, X, Y, u, v)) continue;
                    u = u * pw - 0.5, v = v * ph - 0.5;
                    const int i0 = std::clamp(int(std::floor(u)), 0, pw - 1), j0 = std::clamp(int(std::floor(v)), 0, ph - 1);
                    const int i1 = std::min(i0 + 1, pw - 1), j1 = std::min(j0 + 1, ph - 1);
                    const float fu = float(std::clamp(u - i0, 0.0, 1.0)), fv = float(std::clamp(v - j0, 0.0, 1.0));
                    auto at = [&](int i, int j) { return m[size_t(j) * size_t(pw) + size_t(i)]; };
                    mask[size_t(Y) * size_t(LW) + size_t(X)] =
                        (at(i0, j0) * (1 - fu) + at(i1, j0) * fu) * (1 - fv) + (at(i0, j1) * (1 - fu) + at(i1, j1) * fu) * fv;
                }
        }
    }
    return mask;
}

// Whether an effect's mask at a clip's time lt is made from the picture or what is known of the frame, not drawn from
// its shape alone: its edge settled on the picture's (Refine Edges), its colours qualified, an object's, the people's
// or a Cryptomatte's, bent with a surface's track, or the frame's depths ranged.
bool maskSeesPicture(const Effect& e, FrameTime lt) {
    const int shape = int(std::lround(e.p("mask.shape", lt)));
    if (shape == 3 || shape == 4 || shape == 7 || (shape > 0 && shape != 6 && e.p("mask.refine", lt) > 0)) return true;  // (maskRefine's)
    if ((shape == 1 || shape == 2 || shape == 5) && e.p("mask.surface", lt) > 0.5) return true;
    return e.p("mask.qualify", lt) > 0.5 || e.p("mask.depth", lt) > 0.5 || hasVolumeMask(e, lt);
}

// Displace by Layer's settings on clip `c` at t, with the edges of the clip's picture on a W x H canvas: false when
// none of it is there to move.
bool displaceGeometry(const Project& p, const Sequence& seq, const Clip& c, const Effect& e, FrameTime t, const RenderOptions& o, int W, int H,
                      DisplaceSettings& ds) {
    ds = displaceSettings(e, t - c.start, o.scale);
    // The edges are the clip's picture's (scaled, moved, letterboxed, cropped, turned): where it lies square on the
    // canvas (at quarter turns), the pixels whose centres it covers; turned at any other angle, the parallelogram its
    // corners make.
    if (Geometry g; clipGeometry(p, seq, c, t, g) && g.sx != 0 && g.sy != 0) {
        const double cr = std::cos(g.rot), sn = std::sin(g.rot);
        const double u0 = g.mw * g.cl, u1 = g.mw * (1 - g.cr), v0 = g.mh * g.ct, v1 = g.mh * (1 - g.cb);
        if (u1 <= u0 || v1 <= v0) return false;  // (cropped away)
        // (a point of the picture, on the canvas in the layer's pixels)
        auto canvas = [&](double u, double v, double& X, double& Y) {
            const double rx = (u - g.mw / 2 - g.ax) * g.sx, ry = (v - g.mh / 2 - g.ay) * g.sy;
            X = (seq.width / 2.0 + g.px + rx * cr - ry * sn) * o.scale, Y = (seq.height / 2.0 + g.py + rx * sn + ry * cr) * o.scale;
        };
        if (std::min(std::fabs(cr), std::fabs(sn)) < 1e-9) {
            double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
            for (double u : {u0, u1})
                for (double v : {v0, v1}) {
                    double X, Y;
                    canvas(u, v, X, Y);
                    x0 = std::min(x0, X), x1 = std::max(x1, X), y0 = std::min(y0, Y), y1 = std::max(y1, Y);
                }
            auto edge = [](double at, int n) { return int(std::clamp(std::ceil(at - 0.5 - 1e-6), 0.0, double(n))); };
            ds.left = edge(x0, W), ds.right = edge(x1, W);
            ds.top = edge(y0, H), ds.bottom = edge(y1, H);
            if (ds.right <= ds.left || ds.bottom <= ds.top) return false;  // (none of its picture on the canvas)
        } else {
            double X, Y;
            ds.turned = true;
            canvas(u0, v0, ds.origin[0], ds.origin[1]);
            canvas(u1, v0, X, Y);
            ds.across[0] = X - ds.origin[0], ds.across[1] = Y - ds.origin[1];
            canvas(u0, v1, X, Y);
            ds.down[0] = X - ds.origin[0], ds.down[1] = Y - ds.origin[1];
        }
    }
    return true;
}

// Displace by Layer on clip `c` (on track `ti`) at t: its layer's pixels moved by a channel of another track's picture
// or of the layer itself (render/PaintFx.h), the map's values as shown. Amounts are in the sequence's pixels.
void displaceLayer(const Project& p, const Sequence& seq, size_t ti, const Clip& c, FrameTime t, const RenderOptions& o, Image& layer, int W,
                   int H) {
    const Effect* e = enabledEffect(seq, c, "displace_by_layer");
    if (!e || layer.empty()) return;
    const FrameTime lt = t - c.start;
    Image map;
    if (std::lround(e->p("source", lt, 0)) == 0) {
        const int m = matteTrack(seq, ti, c, *e, t);
        if (m < 0) return;  // (no track to take it from: nothing moves)
        map = trackPicture(p, seq, size_t(m), t, o, W, H);
        if (map.empty()) return;  // (nothing on the map's track now)
    } else {
        map = layer;
    }
    if (map.width != layer.width || map.height != layer.height) return;
    if (const SceneGrading* sg = currentSceneGrading()) outputTransform(map, *sg->linear, *sg->display, sg->peakNits, sg->kind, true);
    // (a mask on the effect: moved within it, as it was outside)
    const std::vector<float> mask = effectMaskOnCanvas(p, seq, c, t, o, *e, &layer, layer.width, layer.height);
    const Image before = mask.empty() ? Image() : layer;
    DisplaceSettings ds;
    if (!displaceGeometry(p, seq, c, *e, t, o, layer.width, layer.height, ds)) return;
    displaceByMap(layer, map, ds);
    if (mask.size() == size_t(layer.width) * size_t(layer.height))
        for (size_t i = 0; i < mask.size(); ++i)
            for (size_t k = 0; k < 4; ++k) layer.px[i * 4 + k] = before.px[i * 4 + k] + (layer.px[i * 4 + k] - before.px[i * 4 + k]) * mask[i];
}

// Sky Replacement on clip `c` (on track `ti`) at t: the sky found in its layer and another put in its place
// (render/SkyReplace.h).
void replaceSky(const Project& p, const Sequence& seq, size_t ti, const Clip& c, FrameTime t, const RenderOptions& o, Image& layer, int W,
                int H) {
    const Effect* sr = enabledEffect(seq, c, "sky_replace");
    if (!sr || layer.empty()) return;
    const FrameTime lt = t - c.start;
    Image sky;
    if (std::lround(sr->p("source", lt, 0)) == 0)
        if (const int m = matteTrack(seq, ti, c, *sr, t); m >= 0) sky = trackPicture(p, seq, size_t(m), t, o, W, H);
    // Graded scene-referred, the sky is found and matched on the pictures as shown, and the layer taken back into light
    // (as the effects made for display values are).
    const SceneGrading* sg = currentSceneGrading();
    auto shown = [sg](Image& img) {
        if (sg && !img.empty()) outputTransform(img, *sg->linear, *sg->display, sg->peakNits, sg->kind, true);
    };
    shown(layer);
    shown(sky);
    // A mask on the effect is drawn over the clip's own frame, as every effect's is (so a moved, turned or keyed
    // picture keeps it in place).
    const std::vector<float> mask = effectMaskOnCanvas(p, seq, c, t, o, *sr, &layer, layer.width, layer.height);
    // The clip's analysed depth carried onto the layer (null: found in the layer, if at all), and the frames either side
    // for a steady sky.
    auto analysedOnLayer = [&](FrameTime at, int w, int h) -> std::shared_ptr<const ValueMap> {
        const MediaItem* m = c.isGenerator() ? nullptr : p.findMedia(c.mediaId);
        if (!m || m->kind != MediaKind::Video || !c.layer.empty()) return nullptr;
        const double fd = m->fps.valid() ? 1.0 / m->fps.toDouble() : 1.0 / 30;
        const double sec = std::clamp(c.sourceFrameAt(at) / seq.fpsValue(), 0.0, std::max(0.0, m->duration - fd * 0.5));
        // (the eye shown's own, a 360° view's part of the sphere's)
        int eye = 0;
        if (!m->stereo.empty()) {
            eye = o.eye;
            if (const Effect* s3d = enabledEffect(seq, c, "stereo_3d"); s3d && s3d->p("swap_eyes", at - c.start, 0) > 0.5) eye = 1 - eye;
            if (eye && !fileOnline(m->path)) eye = 0;
        }
        std::shared_ptr<const DepthMap> d = analysedClipDepth(clipDepthSource(*m, seq, c, at - c.start, eye, sec));
        Geometry ag;
        if (!d || !clipGeometry(p, seq, c, at, ag)) return nullptr;
        auto out = std::make_shared<ValueMap>();
        out->width = w, out->height = h;
        out->values.assign(size_t(w) * size_t(h), 0.0f);
        parallelRows(h, [&](int y0, int y1) {
            for (int Y = y0; Y < y1; ++Y)
                for (int X = 0; X < w; ++X)
                    if (double u, v; canvasToFrame(seq, ag, o.scale, X, Y, u, v)) out->values[size_t(Y) * size_t(w) + size_t(X)] = d->at(u, v);
        });
        return out;
    };
    const std::shared_ptr<const ValueMap> depth = sr->p("use_depth", lt, 1) > 0.5 ? analysedOnLayer(t, layer.width, layer.height) : nullptr;
    SkyShot shot;
    if (!(c.isGenerator() && c.generator.type == "adjustment")) {
        auto inClip = [&](int offset) { return t + offset >= c.start && t + offset < c.start + c.duration; };
        shot.frame = [&, inClip](int offset, Image& other, std::shared_ptr<const ValueMap>& otherDepth) {
            if (!inClip(offset)) return false;
            other = clipLayer(p, seq, c, t + offset, o);
            shown(other);
            if (other.width != layer.width || other.height != layer.height) return false;
            if (sr->p("use_depth", lt, 1) > 0.5) otherDepth = analysedOnLayer(t + offset, other.width, other.height);
            return true;
        };
        // (what decides the clip's layer then, its depth analysis included: render/RenderCache.h)
        shot.key = [&, inClip](int offset) {
            if (!inClip(offset)) return std::string();
            return std::to_string(c.id) + "|" + clipLayerKey(p, seq, c, t + offset, o).toStdString();
        };
    }
    applySkyReplacement(seq, c, *sr, lt, layer, &sky, o.scale, c.sourceFrameAt(t) / seq.fpsValue(), mask.empty() ? nullptr : &mask, depth.get(),
                        shot);
    if (sg) inverseOutputTransform(layer, *sg->display, *sg->linear, sg->peakNits, sg->kind);
}

}  // namespace

namespace {

// ---- Deep layers (media/DeepImage.h) -------------------------------------------------------------------------------

// The deep OpenEXR file a clip shows at t ("" when its picture is not deep), and its media. Whether a sequence is
// deep is told by its first frame, so flat EXR sequences are not opened again frame by frame.
std::string clipDeepFile(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const MediaItem** media = nullptr) {
    if (c.isGenerator() || !c.layer.empty() || !exrAvailable()) return {};
    const MediaItem* m = p.findMedia(c.mediaId);
    if (!m || (m->kind != MediaKind::Video && m->kind != MediaKind::Image)) return {};
    const std::string first = exrFrameFile(m->path, 0);
    if (first.empty()) return {};
    const std::shared_ptr<const ExrInfo> info = cachedExrInfo(first);
    if (!info || !info->deep) return {};
    double sec = 0;
    if (m->kind == MediaKind::Video) {
        const double fd = m->fps.valid() ? 1.0 / m->fps.toDouble() : 1.0 / 30;
        sec = std::clamp(c.sourceFrameAt(t) / seq.fpsValue(), 0.0, std::max(0.0, m->duration - fd * 0.5));
    }
    if (media) *media = m;
    return exrFrameFile(m->path, sec);
}

// Whether a clip's picture takes part in the depth merge (or is flattened on its own, `flattened`).
bool isDeepClip(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, bool* flattened = nullptr) {
    if (flattened) *flattened = false;
    if (compositeShown(c)) return false;  // (a graph's output is flat; its inputs may be deep)
    const bool model = c.isGenerator() && c.generator.type == "model3d";  // (already in 3D: a 3D Layer does nothing to it)
    const bool deep = enabledEffect(seq, c, "make_deep") || (!model && enabledEffect(seq, c, "layer_3d")) ||
                      (c.isGenerator() && c.generator.type == "model3d" && c.generator.p("depth_merge", t - c.start, 0) > 0.5) ||
                      !clipDeepFile(p, seq, c, t).empty() || title3dInScene(seq, c, t);
    if (flattened) *flattened = deep && enabledEffect(seq, c, "flatten_deep");
    return deep;
}

// Samples' colours from a picture's space into the sequence's working space (straight, a million at a time); graded
// scene-referred, into the light layers are composited in.
void deepIntoWorkingSpace(DeepFrame& f, const ColorSpace& from, const Sequence& seq) {
    const SceneGrading* sg = currentSceneGrading();
    const ColorSpace& to = sg ? *sg->linear : sequenceColorSpace(seq);
    if (&from == &to) return;
    constexpr size_t chunk = size_t(1) << 20;
    for (size_t at = 0; at < f.samples.size(); at += chunk) {
        const size_t n = std::min(chunk, f.samples.size() - at);
        Image img(1024, int((n + 1023) / 1024));  // (rows, so the conversion runs on every core)
        for (size_t i = 0; i < n; ++i) {
            const DeepSample& s = f.samples[at + i];
            const float k = s.a > 1e-6f ? 1 / s.a : 1;
            float* q = img.px.data() + i * 4;
            q[0] = s.r * k, q[1] = s.g * k, q[2] = s.b * k, q[3] = 1;
        }
        intoWorking(img, from, seq, true);
        for (size_t i = 0; i < n; ++i) {
            DeepSample& s = f.samples[at + i];
            const float k = s.a > 1e-6f ? s.a : 1;
            const float* q = img.px.data() + i * 4;
            s.r = q[0] * k, s.g = q[1] * k, s.b = q[2] * k;
        }
    }
}

float lumaOf(const float* q) {
    const float y = 0.2126f * q[0] + 0.7152f * q[1] + 0.0722f * q[2];
    return q[3] > 1e-6f ? y / q[3] : y;
}

// A clip's picture at t as deep samples on the W x H frame: a deep OpenEXR frame through the clip's transform (nearest
// pixels) and opacity, or its flat picture made deep (Make Deep from Depth Map); then its depth slices and grades.
DeepFrame clipDeepFrame(const Project& p, const Sequence& seq, size_t ti, const Clip& c, FrameTime t, const RenderOptions& o, int W, int H) {
    ExpressionScope expressions(&p, &seq, &c, o.cancel);  // (core/Expression.h)
    const FrameTime lt = t - c.start;
    DeepFrame f;
    // The clip's transform as sequence pixels to its own frame's (0..1), for `resampleDeep`.
    auto throughTransform = [&](const DeepFrame& src, double opacity) {
        double u0, v0, u1, v1, u2, v2;
        sequenceToClipFrame(p, seq, c, t, 0, 0, u0, v0);
        sequenceToClipFrame(p, seq, c, t, 1, 0, u1, v1);
        sequenceToClipFrame(p, seq, c, t, 0, 1, u2, v2);
        const double s = o.scale > 0 ? o.scale : 1;
        const int sw = src.width, sh = src.height;
        return resampleDeep(src, W, H, [&](double x, double y, double& u, double& v) {
            const double X = x / s, Y = y / s;
            u = (u0 + (u1 - u0) * X + (u2 - u0) * Y) * sw;
            v = (v0 + (v1 - v0) * X + (v2 - v0) * Y) * sh;
        }, float(opacity));
    };
    if (c.isGenerator() && c.generator.type == "model3d" && !enabledEffect(seq, c, "make_deep")) {
        // A 3D model at its own depths, through the clip's transform and opacity.
        std::vector<float> depth;
        std::string error;
        Geometry g;
        if (!clipGeometry(p, seq, c, t, g)) return DeepFrame::blank(W, H);
        const SurfacePictureScope surfaceInputs(surfacePictures(p, seq, c, t, o));
        Image layer = renderModelClip(p, seq, c, t, W, H, double(W) / seq.width, modelLightLayer(p, seq, t, o), &depth, &error,
                                      modelLayerAt(p, seq, o), !o.highQuality);
        if (!error.empty() && o.issues) o.issues->note(error);
        if (layer.width != W || layer.height != H) return DeepFrame::blank(W, H);
        intoWorking(layer, rec709Space(), seq, true);
        f = throughTransform(deepFromFlat(layer.px.data(), W, H, depth.data(), 0), g.opacity);
    } else if (c.isGenerator() && c.generator.type == "title3d" && !enabledEffect(seq, c, "make_deep") && title3dInScene(seq, c, t)) {
        // A 3D title standing in the 3D layers' scene: its letters at their depths, through the clip's transform and
        // opacity.
        std::vector<float> depth;
        Geometry g;
        if (!clipGeometry(p, seq, c, t, g)) return DeepFrame::blank(W, H);
        const Title3DPictures pictures = title3dPictures(p, seq, c, t, o, W, H);
        const SurfacePictureScope surfaceInputs(surfacePictures(p, seq, c, t, o));
        Image layer = renderTitle3DInScene(p, seq, c, t, W, H, double(W) / seq.width, &depth, &pictures);
        if (layer.width != W || layer.height != H) return DeepFrame::blank(W, H);
        // (into Rec.709 as a model's picture is, straight then premultiplied again, then into the working space)
        parallelRows(layer.height, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < layer.width; ++x) {
                    float* q = layer.at(x, y);
                    if (q[3] <= 0) continue;
                    for (int k = 0; k < 3; ++k) q[k] = float(fromLinear(Transfer::Bt1886, std::max(0.0, double(q[k] / q[3])))) * q[3];
                }
        });
        intoWorking(layer, rec709Space(), seq, true);
        f = throughTransform(deepFromFlat(layer.px.data(), W, H, depth.data(), 0), g.opacity);
    } else if (const Effect* l3 = enabledEffect(seq, c, "layer_3d")) {
        // A card in 3D: the clip's picture on its plane, seen through the camera, at the depths there.
        Image layer = clipLayer(p, seq, c, t, o, nullptr);
        if (layer.empty() || layer.width != W || layer.height != H) return DeepFrame::blank(W, H);
        Image card;
        std::vector<float> depth;
        std::string error;
        if (!renderClipLayer3D(p, seq, c, *l3, t, layer, double(W) / seq.width, card, &depth, &error,
                               [&](const Clip& k) { return clipLayer(p, seq, k, t, o, nullptr); })) {
            if (o.issues && !error.empty()) o.issues->note(error);
            return DeepFrame::blank(W, H);
        }
        f = deepFromFlat(card.px.data(), W, H, depth.data(), 0);
    } else if (const Effect* md = enabledEffect(seq, c, "make_deep")) {
        Image layer = clipLayer(p, seq, c, t, o, nullptr);
        if (layer.empty() || layer.width != W || layer.height != H) return DeepFrame::blank(W, H);
        const int source = int(std::lround(md->p("source", lt, 0)));
        const int map = int(std::lround(md->p("map", lt, 0)));
        const float near = float(md->p("near", lt, 1)), far = float(md->p("far", lt, 10));
        std::vector<float> depth(size_t(W) * size_t(H), float(md->p("depth", lt, 5)));
        auto toDepth = [&](float v) {
            return map == 2 ? v : map == 1 ? near + (far - near) * std::clamp(v, 0.0f, 1.0f) : far + (near - far) * std::clamp(v, 0.0f, 1.0f);
        };
        if (source == 0) {
            const int m = matteTrack(seq, ti, c, *md, t);
            const Clip* mc = m >= 0 ? clipAt(seq.videoTracks[size_t(m)], t) : nullptr;
            const Image dm = mc ? asShown(clipLayer(p, seq, *mc, t, o, nullptr)) : Image();
            if (dm.width != W || dm.height != H) return DeepFrame::blank(W, H);  // no depth map now: nothing
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x) depth[size_t(y) * size_t(W) + size_t(x)] = toDepth(lumaOf(dm.at(x, y)));
        } else if (source == 1) {
            const std::shared_ptr<const DepthMap> d = depthAvailable() && depthModel().installed() ? cachedDepth(asShown(layer)) : nullptr;
            if (!d) {
                if (o.issues) o.issues->note("Make Deep from Depth Map needs the depth model");
                return DeepFrame::blank(W, H);
            }
            const std::vector<float> v = d->resized(W, H);
            for (size_t i = 0; i < depth.size(); ++i) depth[i] = toDepth(v[i]);
        }
        f = deepFromFlat(layer.px.data(), W, H, depth.data(), float(md->p("thickness", lt, 0)));
    } else {
        const MediaItem* m = nullptr;
        const std::string file = clipDeepFile(p, seq, c, t, &m);
        const std::shared_ptr<const DeepFrame> src = file.empty() ? nullptr : cachedDeepExr(file);
        Geometry g;
        if (!src || !clipGeometry(p, seq, c, t, g)) return DeepFrame::blank(W, H);
        f = throughTransform(*src, g.opacity);
        deepIntoWorkingSpace(f, pictureColorSpace(*m, m->path), seq);
    }
    for (const Effect* e : liveEffects(seq, c)) {
        if (e->type == "deep_slice") {
            sliceDeep(f, float(e->p("near", lt, 0)), float(e->p("far", lt, 10)));
        } else if (e->type == "deep_grade") {
            const float gain = float(std::exp2(e->p("exposure", lt, 0)));
            const float gr = float(e->p("gain.r", lt, 1)) * gain, gg = float(e->p("gain.g", lt, 1)) * gain, gb = float(e->p("gain.b", lt, 1)) * gain;
            const float sat = float(e->p("saturation", lt, 100) / 100);
            gradeDeep(f, float(e->p("near", lt, 0)), float(e->p("far", lt, 10)), float(e->p("soft", lt, 0)), [&](float* rgb, float w) {
                float q[3] = {rgb[0] * gr, rgb[1] * gg, rgb[2] * gb};
                const float y = 0.2126f * q[0] + 0.7152f * q[1] + 0.0722f * q[2];
                for (int k = 0; k < 3; ++k) rgb[k] += (y + (q[k] - y) * sat - rgb[k]) * w;
            });
        }
    }
    return f;
}

// A flattened deep frame as a layer (premultiplied).
Image deepLayer(const DeepFrame& f) {
    Image img(f.width, f.height, Image::Uninitialized{});
    const std::vector<float> rgba = flattenDeep(f);
    std::copy(rgba.begin(), rgba.end(), img.px.begin());
    return img;
}

// The Camera clip whose lens blurs track ti's deep frame at t (render/Layer3D.h lensCamera): a card's or a 3D model's
// drawn at its depths (a model made deep from its flat picture was blurred as it was drawn).
const Clip* deepLensCamera(const Sequence& seq, size_t ti, FrameTime t) {
    const Clip* c = ti < seq.videoTracks.size() ? clipAt(seq.videoTracks[ti], t) : nullptr;
    if (!c) return nullptr;
    if (c->isGenerator() && c->generator.type == "model3d")
        return enabledEffect(seq, *c, "make_deep") ? nullptr : lensCamera(seq, *c, c->generator, t);
    const Effect* l3 = enabledEffect(seq, *c, "layer_3d");
    return l3 ? lensCamera(seq, *c, *l3, t) : nullptr;
}

// `img`, flattened from deep frames (with the Camera clip each is seen through with its depth of field on, or null),
// blurred by each of those cameras' lenses by the depth of each pixel's nearest sample: where that sample is from a
// frame seen through it (the rest kept in focus).
void deepLensBlur(const Project& p, const Sequence& seq, FrameTime t, const std::vector<std::pair<const DeepFrame*, const Clip*>>& frames,
                  Image& img) {
    std::vector<const Clip*> cameras;
    for (const auto& [f, cam] : frames)
        if (cam && std::find(cameras.begin(), cameras.end(), cam) == cameras.end()) cameras.push_back(cam);
    const int W = img.width, H = img.height;
    if (cameras.empty() || W <= 0 || H <= 0) return;
    const size_t N = size_t(W) * size_t(H);
    std::vector<float> nearest(N, 0.0f);
    std::vector<int> from(N, -1);
    for (size_t i = 0; i < frames.size(); ++i) {
        const DeepFrame& f = *frames[i].first;
        if (f.width != W || f.height != H) continue;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const size_t at = size_t(y) * size_t(W) + size_t(x);
                const DeepSample* smp = f.at(x, y);
                for (size_t k = 0; k < f.count(x, y); ++k)
                    if (smp[k].a > 0 && smp[k].z > 0 && (nearest[at] <= 0 || smp[k].z < nearest[at])) nearest[at] = smp[k].z, from[at] = int(i);
            }
    }
    for (const Clip* cam : cameras) {
        std::vector<float> depth = nearest;
        std::vector<char> sharp(N, 0);
        for (size_t at = 0; at < N; ++at) sharp[at] = from[at] >= 0 && frames[size_t(from[at])].second != cam;
        cameraDepthOfField(p, seq, *cam, t, double(W) / seq.width, img, depth, &sharp);
    }
}

// The deep layers on screen at t: every deep clip's frame (held out where asked), the merge of those not flattened on
// their own, and the lowest track among them.
struct DeepLayers {
    std::map<size_t, DeepFrame> frames;  // by track
    std::map<size_t, bool> flattened;
    Image merged;
    int lowest = -1;
};
DeepLayers deepLayers(const Project& p, const Sequence& seq, FrameTime t, const RenderOptions& o, int W, int H, int solo,
                      const std::vector<bool>& hidden) {
    DeepLayers out;
    auto on = [&](size_t ti) {
        const Track& track = seq.videoTracks[ti];
        return !(solo >= 0 ? int(ti) != solo : track.muted);
    };
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti) {
        if (!on(ti) || (solo < 0 && hidden[ti])) continue;
        const Track& track = seq.videoTracks[ti];
        FrameTime a, b;
        if (std::any_of(track.transitions.begin(), track.transitions.end(),
                        [&](const Transition& tr) { return edit::transitionRange(track, tr, a, b) && t >= a && t < b; }))
            continue;  // (a transition shows its clips flat)
        const Clip* c = clipAt(track, t);
        bool flat = false;
        if (!c || !isDeepClip(p, seq, *c, t, &flat)) continue;
        out.frames[ti] = clipDeepFrame(p, seq, ti, *c, t, o, W, H);
        out.flattened[ti] = flat;
    }
    if (out.frames.empty()) return out;
    // Holdouts: by another track's deep picture (made even when that track is hidden or off), each by the pictures as
    // they were before any was held out. One merged with the clip already hides it where it is in front, so it is
    // held out only when either of them is flattened on its own or the holdout is not shown.
    std::vector<std::pair<size_t, DeepFrame>> held;
    for (const auto& [ti, f] : out.frames) {
        const Clip* c = clipAt(seq.videoTracks[ti], t);
        const Effect* e = c ? enabledEffect(seq, *c, "deep_holdout") : nullptr;
        if (!e) continue;
        const int m = matteTrack(seq, ti, *c, *e, t);
        if (m < 0) continue;
        const auto it = out.frames.find(size_t(m));
        if (it != out.frames.end() && !out.flattened[ti] && !out.flattened[size_t(m)]) continue;
        DeepFrame other;
        if (it == out.frames.end())
            if (const Clip* hc = clipAt(seq.videoTracks[size_t(m)], t); hc && isDeepClip(p, seq, *hc, t))
                other = clipDeepFrame(p, seq, size_t(m), *hc, t, o, W, H);
        const DeepFrame& by = it != out.frames.end() ? it->second : other;
        if (by.empty()) continue;
        DeepFrame g = f;
        holdOutDeep(g, by);
        held.emplace_back(ti, std::move(g));
    }
    for (auto& [ti, g] : held) out.frames[ti] = std::move(g);
    std::vector<const DeepFrame*> merge;
    for (const auto& [ti, f] : out.frames)
        if (!out.flattened[ti]) {
            merge.push_back(&f);
            if (out.lowest < 0) out.lowest = int(ti);
        }
    if (!merge.empty()) {
        out.merged = deepLayer(mergeDeep(merge));
        // Through the Camera clips the cards and models look through with their lenses' depth of field on: the merged
        // scene blurred by them.
        std::vector<std::pair<const DeepFrame*, const Clip*>> lensed;
        for (const auto& [ti, f] : out.frames)
            if (!out.flattened[ti]) lensed.push_back({&f, deepLensCamera(seq, ti, t)});
        deepLensBlur(p, seq, t, lensed, out.merged);
    }
    return out;
}

// A clip's compositing graph drawn (render/CompositeRender.h), the compositor drawing its inputs.
Image compositeLayer(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o, bool* displayReferred) {
    ExpressionScope expressions(&p, &seq, &c, o.cancel);  // (core/Expression.h)
    GradeProjectScope gradeProject(&p);  // (matte nodes read their media from it)
    struct Inside {
        explicit Inside(Id id) { tCompositing.push_back(id); }
        ~Inside() { tCompositing.pop_back(); }
    } inside(c.id);
    const int SW = seq.width, SH = seq.height;
    const int W = std::max(1, int(std::lround(SW * o.scale))), H = std::max(1, int(std::lround(SH * o.scale)));
    size_t own = 0;  // (its track, for what a deep input reads from the tracks)
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti)
        for (const Clip& x : seq.videoTracks[ti].clips)
            if (x.id == c.id) own = ti;
    CompositeHost host;
    host.layer = [&](const Clip& x, bool* shown) { return clipLayer(p, seq, x, t, o, nullptr, shown); };
    host.track = [&](int track, bool* shown) {
        return track >= 0 && size_t(track) < seq.videoTracks.size() ? trackPicture(p, seq, size_t(track), t, o, W, H, shown) : Image();
    };
    host.isDeep = [&](const Clip& x) { return isDeepClip(p, seq, x, t); };
    host.deep = [&](const Clip& x) { return clipDeepFrame(p, seq, own, x, t, o, W, H); };
    host.transform = [&](const Image& img, const Effect& e, FrameTime lt) {
        return transformLayer(img, geometryFor(e, lt, SW, SH, SW, SH), SW, SH, o.scale);
    };
    host.move = [&](const Image& img, const CanvasMove& m) {
        Geometry g;
        g.mw = SW, g.mh = SH;
        g.sx = m.sx, g.sy = m.sy, g.rot = m.rot;
        g.px = m.px, g.py = m.py, g.ax = m.ax, g.ay = m.ay;
        g.opacity = m.opacity;
        return transformLayer(img, g, SW, SH, o.scale);
    };
    host.placement = [&](const Clip& x, FrameTime at, CanvasMove& out) {
        Geometry g;
        if (!clipGeometry(p, seq, x, at, g)) return false;
        out.sx = g.sx, out.sy = g.sy, out.rot = g.rot, out.px = g.px, out.py = g.py, out.opacity = g.opacity;
        return true;
    };
    host.blend = [&](Image& canvas, const Image& layer, const std::string& mode, float opacity, bool shown) {
        const SceneGrading* sg = currentSceneGrading();
        if (!sg) {
            blendOnto(canvas, layer, mode, opacity);
            return;
        }
        if (opacity >= 1) {
            blendGraded(canvas, layer, mode, shown, *sg);
            return;
        }
        Image faded = layer;
        for (float& v : faded.px) v *= opacity;
        blendGraded(canvas, faded, mode, shown, *sg);
    };
    host.shown = [](const Image& img) { return asShown(img); };
    host.drawing = [](Id id) { return std::find(tCompositing.begin(), tCompositing.end(), id) != tCompositing.end(); };
    host.plate = [&, space = &currentWorkingSpace()](const Effect& keyer) { return graphPlateFor(p, seq, c, keyer, t, o, space); };
    VolumePassScope passScope(volumePassesFor(p, seq, c, t, o));  // (its nodes' volume masks' passes, by the clip's track)
    return renderCompositeGraph(p, seq, c, t, o, host, displayReferred);
}

}  // namespace

Image renderSequenceFrame(const Project& p, const Sequence& seq, FrameTime t, const RenderOptions& opts) {
    clearWideRegisters();
    ExpressionScope expressions(&p, &seq, nullptr, opts.cancel);  // (core/Expression.h)
    const MotionBlurOffScope blurOff(!opts.motionBlur);
    // Graded scene-referred (render/ColorSpace.h): clips graded in the working space, layers composited in its light,
    // the frame made for one display (the one asked for, the one a sequence it is in is made for, else its delivery
    // space) and delivered through that display's output transform.
    const bool scene = sceneReferredWorking(seq);
    const SceneGrading* outer = currentSceneGrading();
    const ColorSpace* asked = opts.outputSpace.empty() ? nullptr : findColorSpace(opts.outputSpace);
    SceneGrading grading;
    if (scene) {
        grading.working = &workingColorSpace(seq);
        grading.linear = &linearColorSpace(grading.working->primaries);
        grading.kind = outputTransformKind(seq);
        grading.exact = opts.highQuality;
        grading.delivery = &sequenceColorSpace(seq);
        if (asked && !asked->sceneReferred) {
            grading.display = asked;
            grading.peakNits = opts.outputPeak > 0 ? opts.outputPeak : seq.hdrPeakNits;
        } else if (outer && !asked) {
            grading.display = outer->display, grading.peakNits = outer->peakNits, grading.kind = outer->kind;
        } else {
            grading.display = &sequenceColorSpace(seq);
            grading.peakNits = seq.hdrPeakNits;
        }
    }
    const SceneGradingScope gradingScope(scene ? &grading : nullptr);
    const WorkingSpaceScope working(scene ? grading.working : &sequenceColorSpace(seq));  // effects that work in light know whose
    const int solo = opts.soloVideoTrack;
    RenderOptions o = opts;
    o.soloVideoTrack = -1;
    int W = std::max(1, int(std::lround(seq.width * o.scale))), H = std::max(1, int(std::lround(seq.height * o.scale)));
    Image canvas;  // (made once something has to be drawn onto it: clearing a large one takes as long as an effect)
    const std::vector<bool> hiddenMatte = hiddenMatteTracks(seq, t);
    // The cards' and models' scenes of shadows, made once for this frame (render/Layer3D.h).
    const SceneShadowScope shadows(
        p, seq, [&p, &seq, o](const Clip& k, FrameTime at) { return clipLayer(p, seq, k, at, o, nullptr); },
        [&p, &seq, o](int track, FrameTime at) { return modelLayerAt(p, seq, o)(track, at); });
    bool canvasEmpty = true;  // nothing drawn yet: the first normal layer can be moved in
    auto composite = [&](Image&& layer, const std::string& mode, bool displayReferred = false) {
        if (layer.empty()) return;
        if (canvasEmpty && mode == "normal" && layer.width == W && layer.height == H) canvas = std::move(layer);
        else if (scene && !canvasEmpty) blendGraded(canvas, layer, mode, displayReferred, grading);
        else {
            if (canvasEmpty) canvas = Image(W, H);
            blendOnto(canvas, layer, mode, 1.0f);
        }
        canvasEmpty = false;
    };
    // Deep layers: merged by depth, whatever their tracks' order, and flattened in where the lowest of them is.
    DeepLayers deep = deepLayers(p, seq, t, o, W, H, solo, hiddenMatte);
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti) {
        const Track& track = seq.videoTracks[ti];
        if (solo >= 0 ? int(ti) != solo : track.muted) continue;  // an angle shows even if its track is hidden
        if (solo < 0 && hiddenMatte[ti]) continue;
        if (auto it = deep.frames.find(ti); it != deep.frames.end()) {
            if (deep.flattened[ti]) {
                const Clip* c = clipAt(track, t);
                Image flat = deepLayer(it->second);
                deepLensBlur(p, seq, t, {{&it->second, deepLensCamera(seq, ti, t)}}, flat);  // (on its own, by its own camera's lens)
                composite(std::move(flat), c ? c->blendMode : "normal");
            } else if (int(ti) == deep.lowest) {
                composite(std::move(deep.merged), "normal");
            }
            continue;
        }
        const Transition* active = nullptr;
        FrameTime from = 0, to = 0;
        for (const auto& tr : track.transitions) {
            FrameTime a, b;
            if (edit::transitionRange(track, tr, a, b) && t >= a && t < b) {
                active = &tr;
                from = a;
                to = b;
                break;
            }
        }
        if (active) {
            const Clip* A = findClip(track, active->clipA);
            const Clip* B = findClip(track, active->clipB);
            const Clip* top = B ? B : A;
            bool shown = false;
            Image mix = transitionLayer(p, seq, track, *active, from, to, t, o, canvasEmpty ? nullptr : &canvas, W, H,
                                        [&](const Clip& c, FrameTime at, Image& l) {
                                            displaceLayer(p, seq, ti, c, at, o, l, W, H);
                                            replaceSky(p, seq, ti, c, at, o, l, W, H);
                                        },
                                        &shown);
            composite(std::move(mix), top ? top->blendMode : "normal", shown);
            continue;
        }
        if (const Clip* c = clipAt(track, t)) {
            if (!canvasEmpty && canvas.width == W && canvas.height == H && titleOnto(p, seq, *c, t, o, canvas)) continue;
            bool shown = false;
            // A layer placed on the canvas as it is, with nothing more done to it there, is made and mixed only where it
            // reaches (a smaller picture over another leaves most of the frame alone).
            const bool asPlaced = !scene && !canvasEmpty && canvas.width == W && canvas.height == H && !trackMatteOf(*c) &&
                                  !enabledEffect(seq, *c, "displace_by_layer") && !enabledEffect(seq, *c, "sky_replace") &&
                                  !enabledEffect(seq, *c, "behind_people");
            PlacedPicture part;
            Image layer = clipLayer(p, seq, *c, t, o, canvasEmpty ? nullptr : &canvas, &shown, asPlaced ? &part : nullptr);
            if (!part.picture.empty()) {
                blendPartOnto(canvas, part.picture, part.x, part.y, c->blendMode);
                gLayerParts.fetch_add(1);
                continue;
            }
            displaceLayer(p, seq, ti, *c, t, o, layer, W, H);
            if (const Effect* e = trackMatteOf(*c); e && !layer.empty()) {
                // With no track to use the key does nothing; with nothing on that track now, the matte is empty.
                if (const int m = matteTrack(seq, ti, *c, *e, t); m >= 0) {
                    const FrameTime lt = t - c->start;
                    Image matte;
                    if (const Clip* mc = clipAt(seq.videoTracks[size_t(m)], t)) matte = asShown(clipLayer(p, seq, *mc, t, o, nullptr));
                    applyTrackMatte(layer, matte, e->p("composite", lt, 0) > 0.5, e->p("reverse", lt, 0) > 0.5);
                }
            }
            replaceSky(p, seq, ti, *c, t, o, layer, W, H);
            // Behind People: the layer goes behind whoever is in the picture beneath it.
            if (const Effect* bp = enabledEffect(seq, *c, "behind_people"); bp && !layer.empty() && !canvasEmpty && mattingAvailable() &&
                                                                        mattingModel().installed())
                if (std::shared_ptr<const ValueMap> people = cachedPersonMatte(scene ? asShown(canvas) : canvas)) {
                    const FrameTime lt = t - c->start;
                    std::vector<float> m = people->resized(layer.width, layer.height);
                    const double soften = bp->p("soften", lt, 1) * o.scale;
                    refineMatte(m, layer.width, layer.height, bp->p("shift", lt, 1) * o.scale, soften, soften);
                    const float amount = float(std::clamp(bp->p("amount", lt, 100) / 100, 0.0, 1.0));
                    for (size_t i = 0; i < m.size() && i * 4 < layer.px.size(); ++i)
                        for (int k = 0; k < 4; ++k) layer.px[i * 4 + size_t(k)] *= 1 - m[i] * amount;
                }
            composite(std::move(layer), c->blendMode, shown);
        }
    }
    if (canvasEmpty) canvas = Image(W, H);
    if (scene) {
        if (opts.sceneLight) {
        } else if (asked && asked->sceneReferred) convertExactly(canvas, *grading.linear, *asked);
        else outputTransform(canvas, *grading.linear, *grading.display, grading.peakNits, grading.kind, grading.exact);
    }
    return canvas;
}

namespace {

// How a clip's layer is drawn on the GPU (render/GpuCompositor.h).
enum class GpuLayerResult { Drawn, Nothing, Unsupported };

// A picture w by h placed as transformLayer places it (worked out here in double); false for a transparent placement.
bool gpuPlacement(const Geometry& g, int w, int h, int SW, int SH, double scale, gpu::Placement& pl) {
    const double u0 = g.mw * g.cl, u1 = g.mw * (1 - g.cr), v0 = g.mh * g.ct, v1 = g.mh * (1 - g.cb);
    if (g.sx == 0 || g.sy == 0 || g.opacity <= 0 || u1 <= u0 || v1 <= v0) return false;
    const double cosr = std::cos(g.rot), sinr = std::sin(g.rot);
    pl.scale = float(scale);
    pl.opacity = float(g.opacity);
    pl.axis = std::fabs(sinr) < 1e-9 && cosr > 0 && g.sx > 0 && g.sy > 0;
    pl.cx = float(SW / 2.0 + g.px), pl.cy = float(SH / 2.0 + g.py), pl.cosr = float(cosr), pl.sinr = float(sinr);
    pl.sx = float(g.sx), pl.sy = float(g.sy), pl.au = float(g.mw / 2 + g.ax), pl.av = float(g.mh / 2 + g.ay);
    pl.u0 = float(u0), pl.u1 = float(u1), pl.v0 = float(v0), pl.v1 = float(v1);
    pl.kx = float(w / g.mw), pl.ky = float(h / g.mh);
    pl.px = float(std::fabs(g.sx) * scale), pl.py = float(std::fabs(g.sy) * scale);
    return true;
}

// Any grade graph's steps on the GPU, as applyGradeGraph takes them: each node's picture and key kept in slots (slot 0
// the picture coming in; a key of -1 is everywhere), correctors through their keys, mixers pass by pass.
bool gpuGraphOps(const Sequence& seq, const Clip& c, FrameTime lt, const std::function<bool(const Effect&)>& ranAlready,
                 std::vector<gpu::ColorOp>& ops, int w, int h, double pixelScale) {
    using Op = gpu::ColorOp;
    const GradeGraph& g = c.grade;
    struct Out {
        int pic = -1, key = -1;  // (no picture: a key mixer's)
    };
    std::map<int, Out> outs;
    int nextSlot = 1;
    auto store = [&](int slot) {
        Op o;
        o.kind = Op::Store;
        o.slot = slot;
        ops.push_back(std::move(o));
    };
    auto load = [&](int slot) {
        Op o;
        o.kind = Op::Load;
        o.slot = slot;
        ops.push_back(std::move(o));
    };
    auto pass = [&](int mode, int src, int table, int mask, std::initializer_list<float> params) {
        Op o;
        o.kind = Op::Pass;
        o.passMode = mode;
        o.in[0] = src, o.in[1] = table, o.in[2] = mask;
        std::copy(params.begin(), params.end(), o.params);
        o.out = nextSlot++;
        ops.push_back(std::move(o));
        return o.out;
    };
    auto pictureFrom = [&](int from) {
        auto it = from ? outs.find(from) : outs.end();
        return it != outs.end() && it->second.pic >= 0 ? it->second.pic : 0;
    };
    auto keyFrom = [&](int from) {
        auto it = from ? outs.find(from) : outs.end();
        return it == outs.end() ? -1 : it->second.key;
    };
    auto inputsOf = [&](int key) {
        std::vector<const GradeLink*> ins;
        for (const GradeLink& l : g.links)
            if (l.to == key) ins.push_back(&l);
        std::sort(ins.begin(), ins.end(), [](const GradeLink* a, const GradeLink* b) { return a->input < b->input; });
        return ins;
    };
    store(0);
    for (int key : gradeOrder(g)) {
        const GradeNode* n = findGradeNode(g, key);
        if (!n) continue;
        Out st;
        if (n->kind == "corrector") {
            const GradeLink* in = gradeLinkInto(g, key, 0);
            const int inPic = pictureFrom(in ? in->from : 0);
            st.pic = inPic;
            if (!n->enabled) {
                outs[key] = st;
                continue;
            }
            const Effect* settings = gradeNodeSettings(c, key);
            const bool on = settings && settings->enabled;
            const bool own = on && hasMask(*settings, lt);
            const GradeLink* kl = gradeLinkInto(g, key, 1);
            const double mix = on ? std::clamp(settings->p("mix", lt, 100) / 100, 0.0, 1.0) : 1.0;
            int m = -1;
            if (own || kl || mix < 1) {
                const int kin = kl ? keyFrom(kl->from) : -1;
                const float gain = on ? float(std::clamp(settings->p("key_gain", lt, 100) / 100, 0.0, 1.0)) : 1.0f;
                const float invert = on && settings->p("key_invert", lt) > 0.5 ? 1 : 0;
                const float join = on ? float(std::lround(settings->p("key_mode", lt))) : 0;
                m = pass(11, inPic, kin, -1, {0, own ? 1.0f : 0.0f, kl ? 1.0f : 0.0f, invert, gain, join, float(mix), kin >= 0 ? 1.0f : 0.0f});
                if (own && !gpuMask(*settings, lt, ops.back(), w, h, pixelScale, true)) return false;
            }
            if (on && settings->p("mask.show", lt) > 0.5) {
                st.pic = pass(13, inPic, -1, m, {m >= 0 ? 1.0f : 0.0f});
                st.key = m;
                outs[key] = st;
                continue;
            }
            const size_t before = ops.size();
            load(inPic);
            for (const Effect* e : gradeNodeEffects(seq, c, key))
                if (e->enabled && !ranAlready(*e) && !gpuColorOps(*e, lt, ops, w, h, pixelScale)) return false;
            if (ops.size() == before + 1) {
                ops.pop_back();  // (nothing changes it)
            } else {
                const int made = nextSlot++;
                store(made);
                st.pic = m < 0 ? made : pass(12, inPic, made, m, {});
            }
            st.key = m;
        } else if (n->kind == "key_mixer") {
            // Its keys added; none: everywhere.
            int k = -1;
            for (const GradeLink* l : inputsOf(key)) {
                const int in = keyFrom(l->from);
                k = pass(14, -1, k, in, {k >= 0 ? 1.0f : 0.0f, in >= 0 ? 1.0f : 0.0f, 1, 1});
            }
            st.key = k;
        } else {
            const std::vector<const GradeLink*> ins = inputsOf(key);
            if (ins.empty() || !n->enabled) {
                const GradeLink* first = ins.empty() ? nullptr : ins.front();
                st.pic = pictureFrom(first ? first->from : 0);
                if (first && first->from) st.key = keyFrom(first->from);
                outs[key] = st;
                continue;
            }
            std::vector<int> pics, keys;
            bool everywhere = false;
            for (const GradeLink* l : ins) {
                pics.push_back(pictureFrom(l->from));
                keys.push_back(keyFrom(l->from));
                everywhere = everywhere || (l->from && keys.back() < 0);
            }
            if (!everywhere) {
                // Where any input's key is (an input from the clip's picture adds none).
                int k = pass(14, -1, -1, -1, {0, 0, 1, 0});
                for (size_t j = 0; j < ins.size(); ++j)
                    if (ins[j]->from) k = pass(14, -1, k, keys[j], {1, 1, 1, 0});
                st.key = k;
            }
            if (n->kind == "parallel") {
                int sum = -1, plain = -1, weight = -1;
                for (size_t j = 0; j < pics.size(); ++j) {
                    sum = pass(15, pics[j], sum, keys[j], {sum >= 0 ? 1.0f : 0.0f, keys[j] >= 0 ? 1.0f : 0.0f});
                    plain = pass(15, pics[j], plain, -1, {plain >= 0 ? 1.0f : 0.0f, 0});
                    weight = pass(14, -1, weight, keys[j], {weight >= 0 ? 1.0f : 0.0f, keys[j] >= 0 ? 1.0f : 0.0f, 0, 1});
                }
                st.pic = pass(16, sum, plain, weight, {float(pics.size())});
            } else {
                st.pic = pics.front();
                for (size_t j = 1; j < pics.size(); ++j) {
                    const int mode = blendModeIndex(j - 1 < n->blend.size() ? n->blend[j - 1] : "normal");
                    st.pic = pass(17, st.pic, pics[j], keys[j], {float(mode), keys[j] >= 0 ? 1.0f : 0.0f});
                }
            }
        }
        outs[key] = st;
    }
    const GradeLink* last = gradeLinkInto(g, 0, 0);
    load(last && last->from ? pictureFrom(last->from) : 0);
    return true;
}

// A grade graph's steps on the GPU. A chain of correctors (no keys passed, none showing its key): each node's effects
// in turn, through its mask and mix (marked before and mixed after); any other graph through gpuGraphOps.
bool gpuGradeOps(const Sequence& seq, const Clip& c, FrameTime lt, const std::function<bool(const Effect&)>& ranAlready,
                 std::vector<gpu::ColorOp>& ops, int w, int h, double pixelScale) {
    const GradeGraph& g = c.grade;
    if (!validGrade(g)) return true;  // (the CPU leaves the picture as it is)
    if (!gpuDrawnGrade(g, c.effects)) return false;  // (splitters, compounds, mattes, an alpha output, a node's own space)
    bool chain = serialGrade(g);
    for (const GradeNode& n : g.nodes) {
        const Effect* st = gradeNodeSettings(c, n.key);
        if (n.enabled && (gradeLinkInto(g, n.key, 1) || (st && st->enabled && st->p("mask.show", lt) > 0.5))) chain = false;
    }
    if (!chain) return gpuGraphOps(seq, c, lt, ranAlready, ops, w, h, pixelScale);
    for (int key : gradeOrder(g)) {
        const GradeNode* n = findGradeNode(g, key);
        if (!n || !n->enabled) continue;
        if (n->kind != "corrector") return false;
        const Effect* settings = gradeNodeSettings(c, key);
        const bool on = settings && settings->enabled;
        gpu::ColorOp mix;  // the node's matte, as applyGradeGraph makes it: its mask, by its mix
        mix.kind = gpu::ColorOp::Mix;
        if (on && hasMask(*settings, lt) && !gpuMask(*settings, lt, mix, w, h, pixelScale)) return false;
        if (const double m = on ? std::clamp(settings->p("mix", lt, 100) / 100, 0.0, 1.0) : 1.0; m < 1) {
            if (!mix.masked) mix.masked = true, mix.maskParams[3] = 1;
            mix.maskParams[3] *= float(m);
        }
        if (mix.masked) {
            gpu::ColorOp mark;
            mark.kind = gpu::ColorOp::Mark;
            ops.push_back(std::move(mark));
        }
        for (const Effect* e : gradeNodeEffects(seq, c, key))
            if (e->enabled && !ranAlready(*e) && !gpuColorOps(*e, lt, ops, w, h, pixelScale)) return false;
        if (mix.masked) ops.push_back(std::move(mix));
    }
    return true;
}

// The clip's colour steps on the GPU in finishClipLayer's order (its grade graph where its nodes are in the stack);
// false when one is only the CPU's. `ranAlready`: those run on the source.
bool gpuChainOps(const Sequence& seq, const Clip& c, FrameTime lt, const std::function<bool(const Effect&)>& ranAlready,
                 std::vector<gpu::ColorOp>& ops, int w, int h, double pixelScale) {
    const bool graph = !c.grade.empty();
    bool graphRan = false, ok = true;
    auto in = [](const Effect* e, const std::vector<Effect>& v) { return !v.empty() && e >= v.data() && e < v.data() + v.size(); };
    const std::vector<const ColorGroup*> groups = colorGroupsOf(seq, c);
    // (a group's pre- or post-clip graph is drawn on the CPU)
    for (const ColorGroup* g : groups)
        if (!g->preGrade.empty() || !g->postGrade.empty()) return false;
    auto inGroups = [&](const Effect* e, bool post) {
        return std::any_of(groups.begin(), groups.end(), [&](const ColorGroup* g) { return in(e, post ? g->post : g->pre); });
    };
    auto runGraph = [&] {
        if (graph && !graphRan) ok = ok && gpuGradeOps(seq, c, lt, ranAlready, ops, w, h, pixelScale);
        graphRan = true;
    };
    for (const Effect* e : gradeChain(seq, c)) {
        const bool pre = inGroups(e, false), post = inGroups(e, true), mine = in(e, c.effects);
        if (graph) {
            if (post) runGraph();
            if (!pre && !post && !mine) continue;
            if (mine && e->node != 0) {
                runGraph();
                continue;
            }
        }
        if (!ranAlready(*e) && !gpuColorOps(*e, lt, ops, w, h, pixelScale)) return false;
    }
    runGraph();
    return ok;
}

// Effects finishClipLayer leaves alone, having run on the source (Redact Faces is not: it runs there).
bool runOnSource(const Effect& e) {
    return e.type == "video_denoise" || e.type == "super_scale" || e.type == "motion_deblur" || e.type == "reframe_360" ||
           e.type == "stereo_3d" || e.type == "dirt_removal" || e.type == "dust_spots" || e.type == "lip_sync";
}

// Film Negative and Faded Colour Restore: run at the source, before the input transform (clipSource: on the CPU's
// picture, or as the GPU's source stage), so the effect chain leaves them alone on either path.
bool ranAtSourceStage(const Effect& e) { return e.type == "film_negative" || e.type == "fade_restore"; }

// Why a clip's effects keep it on the CPU: the first the GPU has no form for, by name.
std::string cpuEffectReason(const Clip& c, FrameTime lt) {
    for (const Effect& e : c.effects) {
        std::vector<gpu::ColorOp> ops;
        if (e.enabled && !runOnSource(e) && !ranAtSourceStage(e) && !gpuColorOps(e, lt, ops, 0, 0, 1)) {
            // (an OpenFX effect by its plug-in's name)
            if (ofx::PluginDesc d; e.type == "ofx" && ofx::Registry::instance().lookUp(e, d) && !d.label.empty()) return "its effect " + d.label;
            const EffectInfo* info = findEffectInfo(e.type);
            return "its effect " + (info ? info->displayName : e.type);
        }
    }
    return !c.grade.empty() ? "its grade" : "its effects";
}

GpuLayerResult gpuGraphLayer(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o, gpu::Layer& out,
                             std::string* why);  // (below)

GpuLayerResult gpuClipLayer(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o, gpu::Layer& out,
                            std::string* why) {
    ExpressionScope expressions(&p, &seq, &c, o.cancel);  // (core/Expression.h)
    auto cpu = [&](const std::string& reason) {
        if (why) *why = reason;
        out = {};
        return GpuLayerResult::Unsupported;
    };
    if (compositeShown(c)) return gpuGraphLayer(p, seq, c, t, o, out, why);
    // An adjustment layer: the canvas beneath it, as drawn on the GPU so far, through its effects.
    const bool adjustment = c.isGenerator() && c.generator.type == "adjustment";
    // Its colour steps, each one the GPU draws (the ones on the source, such as noise reduction, are not). Those the
    // GPU has no form for go to the CPU before anything is decoded, unless they may run on the camera's picture.
    const FrameTime lt = t - c.start;
    {
        std::vector<gpu::ColorOp> unused;
        if (!gpuChainOps(seq, c, lt, [](const Effect& e) { return runOnSource(e) || ranAtSourceStage(e) || e.type == "aces_gamut_compress"; }, unused, 0, 0, 1))
            return cpu(cpuEffectReason(c, lt));
    }
    const int SW = seq.width, SH = seq.height;
    const int W = std::max(1, int(std::lround(SW * o.scale))), H = std::max(1, int(std::lround(SH * o.scale)));
    ClipSource cs;
    Image canvasSize;  // (an adjustment layer's source: the canvas's size alone, its picture is the GPU's)
    canvasSize.width = W, canvasSize.height = H;
    if (!clipSource(p, seq, c, t, o, adjustment ? &canvasSize : nullptr, true, cs)) return GpuLayerResult::Nothing;
    CleanPlateScope plateScope(cleanPlateFor(p, seq, c, t, o));  // (a Keyer's plate track, made here as clipLayer makes it)
    VolumePassScope passScope(volumePassesFor(p, seq, c, t, o));  // (its volume masks' passes, as clipLayer has them)
    // What the models find in the clip's picture, for the effects and masks that work from it, as finishClipLayer has
    // them: the source's picture is made on the CPU for a model to read (once, and only when one is asked), while the
    // GPU draws from the decoded frame. An adjustment layer's picture and a Shape layer's are the GPU's alone: theirs
    // stay on the CPU when a model must read them.
    const std::vector<const Effect*> chain = gradeChain(seq, c);
    const bool readable = !adjustment && !cs.shapes && (cs.frame || !cs.src.empty());
    Image modelPicture;
    auto shown = [&]() -> const Image& {
        if (modelPicture.empty()) {
            if (cs.frame) {
                modelPicture = toImage(*cs.frame);
                if (cs.sourceStage) cs.sourceStage(modelPicture);
                inputTransform(modelPicture, *cs.frameSpace, cs.adaptive, seq);
            } else {
                modelPicture = cs.src;
            }
            if (const SceneGrading* scene = currentSceneGrading()) modelPicture = asShown(std::move(modelPicture), scene->working);
        }
        return modelPicture;
    };
    // The clip's analysed depth, for the depth effects and masks (as clipLayer finds it), else the still model's, and
    // the media time, for object masks.
    std::shared_ptr<const DepthMap> depth;
    if (std::any_of(chain.begin(), chain.end(), [&](const Effect* e) { return needsDepth(*e, cs.lt); })) {
        if (cs.nestedDepth) {
            std::shared_ptr<const DepthMap> base;
            if (!std::all_of(cs.nestedDepth->cover.begin(), cs.nestedDepth->cover.end(), [](float a) { return a >= 1 - 1e-6f; }) && depthFindable()) {
                if (!readable) return cpu("its depth, worked out from the picture");
                base = depthIn(shown());
            }
            depth = nestedDepthOver(*cs.nestedDepth, base.get());
        } else {
            depth = analysedClipDepth(cs.depth);
        }
        if (!depth && depthFindable()) {
            if (!readable) return cpu("its depth, worked out from the picture");
            depth = depthIn(shown());
        }
    }
    DepthScope depthScope(depth);
    SourceSecondsScope sourceTime(cs.sourceSeconds);
    // The people in it, for People masks.
    std::shared_ptr<const ValueMap> people;
    if (std::any_of(chain.begin(), chain.end(), [&](const Effect* e) { return needsPersonMatte(*e, cs.lt); }) && peopleFindable()) {
        if (!readable) return cpu("the people in its picture, found on the CPU");
        people = peopleIn(shown());
    }
    PersonScope personScope(people);
    // The OpenEXR file the frame came from, for Cryptomatte masks.
    CryptomatteScope cryptoScope(std::any_of(chain.begin(), chain.end(), [&](const Effect* e) { return needsCryptomatte(*e, cs.lt); }) ? cs.exrFile
                                                                                                                                       : std::string());
    // The faces, for a Lens Blur focused on the nearest one.
    TrackedSourceScope trackedSource(cs.sourceMedia, cs.reframed);
    std::shared_ptr<const std::vector<FaceBox>> faces;
    if (std::any_of(chain.begin(), chain.end(), [&](const Effect* e) { return needsFaces(*e); }) && facesFindable()) {
        if (!readable) return cpu("the faces in its picture, found on the CPU");
        faces = facesIn(shown());
    }
    FaceScope faceScope(faces);
    // Its surface track, for masks that bend with it.
    SurfaceContext surface;
    for (const Effect* e : chain)
        if (e->enabled && e->type == "surface_track") {
            surface.track = cachedSurfaceTrack(*e);
            if (!surface.track) continue;  // (not tracked yet: a later one may be)
            surface.mediaSeconds = [&c, &seq](FrameTime f) {
                return c.sourceFrameAt(c.start + std::clamp<FrameTime>(f, 0, std::max<FrameTime>(0, c.duration - 1))) / seq.fpsValue();
            };
            break;
        }
    SurfaceScope surfaceScope(std::move(surface));
    modelPicture = {};  // (read; the layer is the GPU's from here)
    int w = 0, h = 0;
    if (adjustment) {
        out.canvas = true;
        w = W, h = H;
    } else if (cs.frame) {
        out.frame = cs.frame;
        out.sourceUniforms = cs.sourceUniforms;
        out.input = cs.adaptive ? adaptiveConversionLut(*cs.frameSpace, *cs.adaptive, sequenceColorSpace(seq), seq.hdrPeakNits)
                                : conversionLut(*cs.frameSpace, sequenceColorSpace(seq), seq.hdrPeakNits);
        w = cs.frame->width, h = cs.frame->height;
    } else if (cs.shapes) {
        out.shapes = cs.shapes;
        w = cs.shapes->width, h = cs.shapes->height;
    } else if (cs.splats) {
        out.splats = cs.splats;
        w = cs.splats->width, h = cs.splats->height;
    } else {
        out.image = std::move(cs.src);
        w = out.image.width, h = out.image.height;
    }
    // Without the looks made on the camera's picture already (an AMF's CDLs and LUTs, the gamut compression); masks
    // drawn at the picture's size, as finishClipLayer's effects see it, at the time the source was made for.
    const double pixelScale = effectPixelScale(c, cs.lt, cs.g.sx, cs.mw, w);
    auto ranAlready = [&](const Effect& e) {
        return runOnSource(e) || ranAtSourceStage(e) || &e == cs.sourceCdl || &e == cs.sourceRgc ||
               std::find(cs.sourceLooks.begin(), cs.sourceLooks.end(), &e) != cs.sourceLooks.end();
    };
    // (An OpenFX plug-in drawn there takes the clip's other frames as clipLayer gives them.)
    ofx::FetchScope fetchScope(cs.ofxFetch);
    if (!gpuChainOps(seq, c, cs.lt, ranAlready, out.ops, w, h, pixelScale)) return cpu(cpuEffectReason(c, cs.lt));
    // A picture wider or taller than the GPU takes is made on the CPU at the canvas's size instead.
    const int maxSize = gpu::maxTextureSize();
    const YcbcrPlanes* planes = cs.frame ? cs.frame->planes.get() : nullptr;
    if ((planes ? std::max(planes->width, w) : cs.frame ? w * 2 : w) > maxSize || std::max(planes ? planes->height : 0, h) > maxSize)
        return cpu("a picture larger than the GPU takes");
    if (why) {
        if (adjustment)
            *why = "an adjustment layer, on the canvas drawn so far";
        else if (planes)
            *why = "Y′CbCr " + std::string(planes->log2ChromaH ? "4:2:0" : planes->log2ChromaW ? "4:2:2" : "4:4:4") + " " +
                   std::to_string(planes->bits) + "-bit" + (planes->hw ? std::string(" in ") + planes->hwType + "'s memory" : std::string()) +
                   ", converted there" + (w != planes->width || h != planes->height ? " and resampled" : "");
        else if (cs.frame) *why = "16-bit RGBA from the decoder";
        else if (cs.shapes) *why = "a Shape layer, drawn there";
        else if (cs.splats) *why = std::to_string(cs.splats->depths.size()) + " splats, sorted and blended there";
        else *why = "a picture made on the CPU before its effects";
    }
    auto placement = [&](const Geometry& g, gpu::Placement& pl) { return gpuPlacement(g, w, h, SW, SH, o.scale, pl); };
    // A transform moving through its shutter: the picture placed at each time and the mean kept there (a time at
    // which it is transparent placed at nothing: it adds nothing to the mean). An adjustment layer's picture is the
    // canvas beneath it through its effects, placed so too.
    if (const std::vector<Geometry> through = shutterGeometries(seq, c, cs.lt, cs.g, cs.mw, cs.mh, o.scale); !through.empty()) {
        out.through.clear();
        for (const Geometry& gs : through) {
            gpu::Placement pl;
            if (!placement(gs, pl)) pl.opacity = 0, pl.u0 = pl.v0 = 1, pl.u1 = pl.v1 = 0;  // (covering nothing)
            out.through.push_back(pl);
        }
        if (why) *why += ", its transform's motion blur through " + std::to_string(through.size()) + " times there";
        return GpuLayerResult::Drawn;
    }
    const Geometry& g = cs.g;
    gpu::Placement& pl = out.place;
    Image probe;  // (identityLayer reads the size alone)
    probe.width = w, probe.height = h;
    if (identityLayer(probe, g, SW, SH, o.scale)) {
        pl.full = w == W && h == H;
        return GpuLayerResult::Drawn;
    }
    if (!placement(g, pl)) {  // (a transparent layer)
        out.canvas = false;
        out.frame.reset();
        out.shapes.reset();
        out.image = Image();
        out.ops.clear();
        return GpuLayerResult::Drawn;
    }
    return GpuLayerResult::Drawn;
}

// A layer made on the CPU, the canvas's size, for the GPU to blend.
gpu::Layer cpuLayer(Image&& img) {
    gpu::Layer l;
    l.image = std::move(img);
    l.place.full = true;
    return l;
}

// A clip's compositing graph (core/CompositeGraph.h) drawn on the GPU, each node as renderCompositeGraph draws it
// (render/CompositeRender): a node's picture is a layer the frame's size, its inputs' pictures blended as items of its
// own (a merge's layers, a mask's matte), placed (a transform, a track) and through its effects as colour steps. An
// input the GPU cannot draw is made on the CPU and uploaded (counted so); a merge by depth, a deep or 3D input, and a
// node's effect or mask that finds depth, people or faces in the node's picture keep the whole graph on the CPU.
struct GpuGraph {
    const Project& p;
    const Sequence& seq;
    const Clip& c;
    FrameTime t, lt;
    const RenderOptions& o;
    int SW, SH, W, H;
    std::string why;  // (why the graph is the CPU's)
    std::map<int, std::optional<gpu::Layer>> done;
    std::set<int> rendering;
    int nodes = 0, inputsOnCpu = 0;

    bool refuse(const std::string& reason) {
        if (why.empty()) why = reason;
        return false;
    }
    // A transparent picture the frame's size (the CPU's blank()).
    static gpu::Layer blank() {
        gpu::Layer l;
        l.items = std::make_shared<const std::vector<gpu::Item>>();
        l.place.full = true;
        return l;
    }
    static bool isBlank(const gpu::Layer& l) { return l.items && l.items->empty() && l.ops.empty(); }
    // A layer as a picture the frame's size, drawn as it is (its own items around it where it is placed otherwise).
    static gpu::Layer whole(gpu::Layer l) {
        if (l.place.full && l.place.opacity >= 1 && l.through.empty()) return l;
        gpu::Item it;
        it.a = std::move(l);
        gpu::Layer w;
        w.items = std::make_shared<const std::vector<gpu::Item>>(std::vector<gpu::Item>{std::move(it)});
        w.place.full = true;
        return w;
    }
    // Colour steps run on a picture the frame's size.
    static gpu::Layer withOps(gpu::Layer l, std::vector<gpu::ColorOp>&& ops) {
        if (ops.empty()) return l;
        l = whole(std::move(l));
        for (gpu::ColorOp& op : ops) l.ops.push_back(std::move(op));
        return l;
    }
    // A picture the frame's size moved as transformLayer moves it by `g` (its media the frame).
    gpu::Layer moved(gpu::Layer l, const Geometry& g) const {
        Image probe;  // (identityLayer reads the size alone)
        probe.width = W, probe.height = H;
        if (identityLayer(probe, g, SW, SH, o.scale)) return l;
        gpu::Placement pl;
        if (!gpuPlacement(g, W, H, SW, SH, o.scale, pl)) return blank();
        l = whole(std::move(l));
        l.place = pl;
        return whole(std::move(l));
    }
    // Whether an effect works from the surface track (CompositeRender's seesSurface).
    bool seesSurface(const Effect& e) const {
        return e.enabled && (e.type == "surface_track" || e.p("mask.surface", lt) > 0.5 || (e.type == "paint" && e.p("surface", lt) > 0.5));
    }
    // The clip's media time at clip frame f (-1: it has no media), as the CPU's graph gives it to those effects.
    double mediaSeconds(FrameTime f) const {
        if (!c.mediaId) return -1;
        return c.sourceFrameAt(c.start + std::clamp<FrameTime>(f, 0, std::max<FrameTime>(0, c.duration - 1))) / seq.fpsValue();
    }
    // The node's effects (from `from`) as colour steps, as runEffects runs them on its picture: a Keyer's clean plate
    // from its plate track, and the surface track for those that follow it, as there.
    bool effects(const std::vector<Effect>& fx, size_t from, std::vector<gpu::ColorOp>& ops, const CompositeNode* node = nullptr) {
        SurfaceContext surface;
        for (size_t i = from; i < fx.size() && !surface.track; ++i)
            if (seesSurface(fx[i])) surface.track = compositeSurfaceTrack(seq, c, node);
        if (surface.track) surface.mediaSeconds = [this](FrameTime f) { return mediaSeconds(f); };
        const double seconds = surface.track ? mediaSeconds(lt) : -1;
        SurfaceScope surfaceScope(std::move(surface));
        for (size_t i = from; i < fx.size(); ++i) {
            const Effect& e = fx[i];
            if (!e.enabled) continue;
            if (needsDepth(e, lt) || needsPersonMatte(e, lt) || needsFaces(e)) return refuse("a node's effect that finds depth, people or faces in its picture");
            std::optional<CleanPlateScope> plate;
            if (compositePlateTrack(seq, c, e, lt) >= 0) plate.emplace(graphPlateFor(p, seq, c, e, t, o, &currentWorkingSpace()));
            const SourceSecondsScope time(seesSurface(e) ? seconds : -1);
            if (!gpuColorOps(e, lt, ops, W, H, o.scale)) {
                const EffectInfo* info = findEffectInfo(e.type);
                return refuse("a node's effect " + (info ? info->displayName : e.type));
            }
        }
        return true;
    }
    // An input node's picture, its own effects run on it whatever its source (a track's too, as the CPU runs them).
    bool input(const CompositeNode& n, gpu::Layer& out) {
        if (!inputPicture(n, out)) return false;
        std::vector<gpu::ColorOp> ops;
        if (!effects(n.effects, 0, ops, &n)) return false;
        if (!ops.empty()) out = withOps(std::move(out), std::move(ops));
        return true;
    }
    // An input node's picture before its effects.
    bool inputPicture(const CompositeNode& n, gpu::Layer& out) {
        out = blank();
        const MediaItem* media = n.source == "media" ? p.findMedia(n.media) : nullptr;
        if (n.source == "track") {
            if (n.track < 0 || n.track >= int(seq.videoTracks.size())) return true;
            const Track& track = seq.videoTracks[size_t(n.track)];
            FrameTime from = 0, to = 0;
            if (activeTransition(track, t, from, to)) {
                // (a transition's mix on that track: made on the CPU, as the track shows it)
                Image img = trackPicture(p, seq, size_t(n.track), t, o, W, H, nullptr);
                if (img.width == W && img.height == H) {
                    out = cpuLayer(std::move(img));
                    ++inputsOnCpu;
                    gpu::countLayer(false, "a compositing graph's input: a transition on track " + std::to_string(n.track + 1));
                }
                return true;
            }
            const Clip* shown = clipAt(track, t);
            if (!shown) return true;
            return clip(*shown, out);
        }
        if (n.source == "media" && n.offset < 0 && double(lt) < -n.offset && media && media->kind != MediaKind::Image) return true;
        const Clip tc = n.source == "clip" ? Clip() : compositeInputClip(c, n);
        return clip(n.source == "clip" ? c : tc, out);
    }
    // A clip's layer as its track would draw it, the frame's size.
    bool clip(const Clip& shown, gpu::Layer& out) {
        out = blank();
        const bool model = shown.isGenerator() && shown.generator.type == "model3d";
        if (model || isDeepClip(p, seq, shown, t)) return refuse("a deep or 3D input");
        if (shown.isGenerator() && shown.generator.type == "adjustment") return true;  // (nothing beneath it here)
        gpu::Layer l;
        std::string how;
        const GpuLayerResult r = gpuClipLayer(p, seq, shown, t, o, l, &how);
        if (r == GpuLayerResult::Nothing) return true;
        if (r == GpuLayerResult::Drawn) {
            gpu::countLayer(true, "\"" + shown.name + "\" in a compositing graph: " + how);
            out = whole(std::move(l));
            return true;
        }
        Image img = clipLayer(p, seq, shown, t, o, nullptr);
        if (img.width == W && img.height == H) {
            out = cpuLayer(std::move(img));
            ++inputsOnCpu;
            gpu::countLayer(false, "\"" + shown.name + "\" in a compositing graph: " + how);
        }
        return true;
    }
    bool render(int key, std::optional<gpu::Layer>& out) {
        out.reset();
        if (auto it = done.find(key); it != done.end()) {
            out = it->second;
            return true;
        }
        const CompositeNode* n = findCompositeNode(c.composite, key);
        if (!n || rendering.count(key)) return true;  // (no picture: the CPU's missing input)
        ++nodes;
        std::vector<std::pair<int, std::optional<gpu::Layer>>> in;
        rendering.insert(key);
        std::vector<const CompositeLink*> links;
        for (const CompositeLink& l : c.composite.links)
            if (l.to == key) links.push_back(&l);
        std::sort(links.begin(), links.end(), [](const CompositeLink* a, const CompositeLink* b) { return a->input < b->input; });
        for (const CompositeLink* l : links) {
            std::optional<gpu::Layer> x;
            if (!render(l->from, x)) return false;
            in.emplace_back(l->input, std::move(x));
        }
        rendering.erase(key);
        auto inputAt = [&](int input) -> const gpu::Layer* {
            for (const auto& [i, x] : in)
                if (i == input) return x ? &*x : nullptr;
            return nullptr;
        };
        gpu::Layer made;
        const gpu::Layer* first = inputAt(0);
        const Effect* settings = compositeSettings(*n);
        if (!n->enabled) {
            made = first ? *first : blank();
        } else if (n->kind == "input") {
            if (!input(*n, made)) return false;
        } else if (n->kind == "merge") {
            if (n->blend == "depth") return refuse("a merge by depth");
            const float opacity = float(std::clamp((settings ? settings->p("opacity", lt, 100) : 100) / 100.0, 0.0, 1.0));
            std::vector<gpu::Item> items;
            const bool background = !in.empty() && in.front().first == 0 && in.front().second;
            if (background && !isBlank(*in.front().second)) {
                gpu::Item it;
                it.a = whole(*in.front().second);
                items.push_back(std::move(it));
            }
            for (const auto& [input, x] : in) {
                if (input <= 0 || !x || opacity <= 0 || isBlank(*x)) continue;
                gpu::Item it;
                it.a = whole(*x);
                it.a.place.opacity = opacity;
                it.blendMode = blendModeIndex(n->blend);
                items.push_back(std::move(it));
            }
            made.items = std::make_shared<const std::vector<gpu::Item>>(std::move(items));
            made.place.full = true;
        } else if (n->kind == "mask") {
            made = first ? *first : blank();
            const gpu::Layer* matte = inputAt(1);
            if (settings && settings->enabled && hasMask(*settings, lt)) {
                if (needsDepth(*settings, lt) || needsPersonMatte(*settings, lt)) return refuse("a mask node's depth or people, found in its picture");
                gpu::ColorOp cut;
                cut.kind = gpu::ColorOp::Cut;
                // (bent with the surface track when asked, as the CPU's mask node is)
                SurfaceContext surface;
                if (seesSurface(*settings)) surface.track = compositeSurfaceTrack(seq, c, n);
                if (surface.track) surface.mediaSeconds = [this](FrameTime f) { return mediaSeconds(f); };
                const SourceSecondsScope time(surface.track ? mediaSeconds(lt) : -1);
                SurfaceScope surfaceScope(std::move(surface));
                if (!gpuMask(*settings, lt, cut, W, H, o.scale, true, true)) return refuse("a mask node's mask");
                std::vector<gpu::ColorOp> ops;
                ops.push_back(std::move(cut));
                made = withOps(std::move(made), std::move(ops));
            }
            if (matte) {
                const int how = settings ? int(std::lround(settings->p("matte", lt, 0))) : 0;
                gpu::Item it;
                it.a = whole(std::move(made));
                it.matte = whole(*matte);
                it.matteLuma = how == 1 || how == 3, it.matteReverse = how >= 2, it.matteClamped = true;
                made = gpu::Layer();
                made.items = std::make_shared<const std::vector<gpu::Item>>(std::vector<gpu::Item>{std::move(it)});
                made.place.full = true;
            }
        } else if (n->kind == "track") {
            made = first ? *first : blank();
            const Clip* f = edit::clipById(seq, n->follow);
            if (f && settings) {
                const int follow = int(std::lround(settings->p("follow", lt, 2)));
                if (follow == 4) return refuse("a track node following a surface track");
                if (follow == 3) {
                    // (through the followed clip's Corner Pin, at that clip's own time)
                    for (const Effect& cp : f->effects)
                        if (cp.enabled && cp.type == "corner_pin") {
                            std::vector<gpu::ColorOp> ops;
                            if (!gpuColorOps(cp, t - f->start, ops, W, H, o.scale)) return refuse("a track node's Corner Pin");
                            made = withOps(std::move(made), std::move(ops));
                            break;
                        }
                } else {
                    Geometry now, then;
                    const FrameTime ref = c.start + FrameTime(std::lround(settings->p("reference", lt, 0)));
                    if (clipGeometry(p, seq, *f, t, now) && clipGeometry(p, seq, *f, ref, then)) {
                        // (where the followed anchor was lands where it is now, turned and scaled about it as the clip has been since)
                        Geometry g;
                        g.mw = SW, g.mh = SH;
                        g.ax = then.px, g.ay = then.py, g.px = now.px, g.py = now.py;
                        if (follow >= 1) g.sx = then.sx != 0 ? now.sx / then.sx : 1, g.sy = then.sy != 0 ? now.sy / then.sy : 1;
                        if (follow >= 2) g.rot = now.rot - then.rot;
                        made = moved(std::move(made), g);
                    }
                }
            }
        } else if (n->kind == "shader") {
            // Its program on the GPU (the GLSL written from the same checked program the CPU runs), each input drawn the
            // frame's size first; one that does not compile passes its first input on, as there.
            const auto program = shader::compile(settings ? settings->s("code") : std::string());
            if (!program->ok) {
                made = first ? *first : blank();
            } else {
                const std::string key = "graph-shader-" + std::to_string(std::hash<std::string>()(program->glsl)) + "-" + std::to_string(program->glsl.size());
                if (!gpu::takesShaders(key)) return refuse("a shader node (programs of its own are not compiled on this GPU)");
                auto step = std::make_shared<gpu::ShaderStep>();
                step->key = key, step->source = program->glsl, step->whole = true, step->inputs = int(program->inputs.size());
                made = gpu::Layer();
                made.program = std::move(step);
                for (size_t k = 0; k < program->inputs.size(); ++k) {
                    const gpu::Layer* x = inputAt(int(k));
                    std::vector<gpu::Item> items;
                    if (x && !isBlank(*x)) {
                        gpu::Item it;
                        it.a = whole(*x);
                        items.push_back(std::move(it));
                    }
                    made.programInputs.push_back(std::make_shared<const std::vector<gpu::Item>>(std::move(items)));
                }
                made.programValues = shader::valueBlock(*program, compositeShaderValues(*settings, *program, lt), W, H, double(lt) / seq.fpsValue(), double(lt));
                made.place.full = true;
                std::vector<gpu::ColorOp> ops;
                if (!effects(n->effects, 1, ops, n)) return false;
                made = withOps(std::move(made), std::move(ops));
            }
        } else if (n->kind == "grade" && !n->grade.empty()) {
            made = first ? *first : blank();
            // As a clip's grade with colour nodes runs: its effects outside the nodes in order, the nodes where the first of
            // theirs is.
            Clip graded;
            graded.id = n->id;
            graded.start = c.start;
            graded.duration = c.duration;
            graded.effects = n->effects;
            graded.grade = n->grade;
            for (const Effect* e : gradeChain(seq, graded))
                if (needsDepth(*e, lt) || needsPersonMatte(*e, lt) || needsFaces(*e)) return refuse("a node's effect that finds depth, people or faces in its picture");
            std::vector<gpu::ColorOp> ops;
            bool ran = false, ok = true;
            auto runGraph = [&] {
                if (!ran) ok = ok && gpuGradeOps(seq, graded, lt, [](const Effect&) { return false; }, ops, W, H, o.scale);
                ran = true;
            };
            for (const Effect& e : graded.effects) {
                if (e.node) runGraph();
                else if (e.enabled && !effects(std::vector<Effect>{e}, 0, ops, n)) return false;
            }
            runGraph();
            if (!ok) return refuse("a grade node's colour nodes");
            made = withOps(std::move(made), std::move(ops));
        } else {
            made = first ? *first : blank();
            size_t from = 0;
            if (n->kind == "transform") {
                if (settings) made = moved(std::move(made), geometryFor(*settings, lt, SW, SH, SW, SH));
                from = 1;
            }
            std::vector<gpu::ColorOp> ops;  // (a key's keyers, an effect node's effects, a grade's without colour nodes)
            if (!effects(n->effects, from, ops, n)) return false;
            made = withOps(std::move(made), std::move(ops));
        }
        done[key] = made;
        out = std::move(made);
        return true;
    }
};

GpuLayerResult gpuGraphLayer(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o, gpu::Layer& out,
                             std::string* why) {
    ExpressionScope expressions(&p, &seq, &c, o.cancel);  // (core/Expression.h)
    out = {};
    const CompositeLink* last = compositeLinkInto(c.composite, 0, 0);
    if (!last) return GpuLayerResult::Nothing;
    struct Inside {  // (inside it the clip is drawn as it comes, as compositeLayer has it)
        explicit Inside(Id id) { tCompositing.push_back(id); }
        ~Inside() { tCompositing.pop_back(); }
    } inside(c.id);
    const SourceSecondsScope noMedia(-1);  // (a node's object mask has no media time, as on the CPU)
    VolumePassScope passScope(volumePassesFor(p, seq, c, t, o));  // (its nodes' volume masks' passes, as on the CPU)
    const int W = std::max(1, int(std::lround(seq.width * o.scale))), H = std::max(1, int(std::lround(seq.height * o.scale)));
    GpuGraph g{p, seq, c, t, t - c.start, o, seq.width, seq.height, W, H, {}, {}, {}};
    std::optional<gpu::Layer> made;
    if (!g.render(last->from, made)) {
        if (why) *why = "a compositing graph with " + g.why;
        return GpuLayerResult::Unsupported;
    }
    if (!made) return GpuLayerResult::Nothing;
    out = GpuGraph::whole(std::move(*made));
    if (why)
        *why = "a compositing graph of " + std::to_string(g.nodes) + " nodes, drawn there" +
               (g.inputsOnCpu ? " (" + std::to_string(g.inputsOnCpu) + " of its inputs made on the CPU)" : std::string());
    return GpuLayerResult::Drawn;
}

// Whether the GPU mixes a transition itself: an OpenFX one only where its plug-in draws from and into the compositor's
// textures (render/Ofx.h's applyTransitionTexture) and neither side is an adjustment layer; not one with a clip turned
// as a 3D Layer as it mixes, nor a Smooth Cut from or to an adjustment layer (those are the CPU's).
bool gpuMixesTransition(const Sequence& seq, const Track& track, const Transition& tr) {
    if (tr.type == "ofx" && (!gpu::sharesOpenGl() || !ofx::rendersTextures(tr.params, nullptr, true))) return false;
    for (const Clip* c : {findClip(track, tr.clipA), findClip(track, tr.clipB)}) {
        if (c && tr.type == "ofx" && c->isGenerator() && c->generator.type == "adjustment") return false;
        if (c && c->enabled && !(c->isGenerator() && c->generator.type == "model3d") && enabledEffect(seq, *c, "layer_3d")) return false;
        if (c && tr.type == "smooth_cut" && c->isGenerator() && c->generator.type == "adjustment") return false;
    }
    return true;
}

// The program frame drawn on the GPU where it can be, its layers that it cannot draw made on the CPU: false (counted,
// with why) when the frame as a whole is for the CPU.
bool gpuProgramFrame(const Project& p, const Sequence& seq, FrameTime t, const RenderOptions& opts, Image* out, QImage* out8) {
    ExpressionScope expressions(&p, &seq, nullptr, opts.cancel);  // (core/Expression.h)
    const MotionBlurOffScope blurOff(!opts.motionBlur);
    std::string why;
    auto fallback = [](const std::string& reason) {
        gpu::countFallback(reason);
        return false;
    };
    if (!gpu::available(&why)) return fallback("no GPU: " + why);
    if (opts.depth != 0 || seq.stereo3d) return fallback("a stereoscopic sequence");
    if (!opts.trimTarget.empty() && findTrimTarget(seq, opts.trimTarget)) return fallback("a trim pass");
    if (sceneReferredWorking(seq)) return fallback("a scene-referred working space");
    const WorkingSpaceScope working(&sequenceColorSpace(seq));
    const int solo = opts.soloVideoTrack;
    RenderOptions o = opts;
    o.soloVideoTrack = -1;
    gpu::Frame frame;
    frame.width = std::max(1, int(std::lround(seq.width * o.scale)));
    frame.height = std::max(1, int(std::lround(seq.height * o.scale)));
    const int W = frame.width, H = frame.height;
    if (W > gpu::maxTextureSize() || H > gpu::maxTextureSize()) return fallback("a frame larger than the GPU takes");
    // (Tracks that are another clip's matte or map are not drawn themselves, as on the CPU.)
    const std::vector<bool> hiddenMatte = hiddenMatteTracks(seq, t);
    // The clips on screen that need the canvas beneath them, or another track, made on the CPU, go to the CPU whole.
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti) {
        const Track& track = seq.videoTracks[ti];
        if (solo >= 0 ? int(ti) != solo : track.muted) continue;
        if (solo < 0 && hiddenMatte[ti]) continue;
        FrameTime from = 0, to = 0;
        std::vector<const Clip*> shown;
        const Transition* tr = activeTransition(track, t, from, to);
        if (tr) shown = {findClip(track, tr->clipA), findClip(track, tr->clipB)};
        else shown = {clipAt(track, t)};
        for (const Clip* c : shown)
            if (c && c->enabled) {
                if (c->isGenerator() && c->generator.type == "adjustment") {
                    // (its effects all the GPU's, or the canvas beneath it would have to come back to the CPU; so too
                    // a transition mixed there)
                    std::vector<gpu::ColorOp> unused;
                    if (compositeShown(*c) || !gpuChainOps(seq, *c, t - c->start, runOnSource, unused, 0, 0, 1))
                        return fallback("an adjustment layer with " + cpuEffectReason(*c, t - c->start));
                    // (in a transition the GPU does not mix, a Smooth Cut or an OpenFX one, mixed on the CPU over the canvas
                    // drawn so far, read back)
                }
                if (enabledEffect(seq, *c, "behind_people")) return fallback("Behind People");
                if (enabledEffect(seq, *c, "sky_replace")) return fallback("Sky Replacement");
                if (const Effect* e = enabledEffect(seq, *c, "displace_by_layer")) {
                    // (drawn there alone, with another track's picture as it is, or its own; through a mask drawn
                    // from its shape alone)
                    if (tr) return fallback("Displace by Layer in a transition");
                    if (hasMask(*e, t - c->start) && maskSeesPicture(*e, t - c->start))
                        return fallback("Displace by Layer through a mask made from the picture");
                    FrameTime mf = 0, mt = 0;
                    if (const int m = std::lround(e->p("source", t - c->start, 0)) == 0 ? matteTrack(seq, ti, *c, *e, t) : -1;
                        m >= 0 && activeTransition(seq.videoTracks[size_t(m)], t, mf, mt))
                        return fallback("Displace by Layer's map in a transition");
                }
                if (isDeepClip(p, seq, *c, t)) return fallback("deep compositing");
            }
    }
    std::string adjustmentOnCpu;  // (an adjustment layer the GPU turned down after all: the frame is the CPU's)
    auto layerOf = [&](const Clip& c, gpu::Layer& l, std::optional<FrameTime> at = std::nullopt) {
        std::string how;
        const GpuLayerResult r = gpuClipLayer(p, seq, c, at.value_or(t), o, l, &how);
        if (r == GpuLayerResult::Unsupported && c.isGenerator() && c.generator.type == "adjustment") {
            adjustmentOnCpu = how;
            return false;
        }
        if (r == GpuLayerResult::Unsupported) {
            l = {};
            Image img = clipLayer(p, seq, c, at.value_or(t), o, nullptr);
            if (img.empty()) return false;
            l = cpuLayer(std::move(img));
        }
        if (r != GpuLayerResult::Nothing) gpu::countLayer(r != GpuLayerResult::Unsupported, "\"" + c.name + "\": " + how);
        return r != GpuLayerResult::Nothing;
    };
    bool drawn = false;  // (anything on the canvas yet, as the CPU's canvasEmpty has it)
    for (size_t ti = 0; ti < seq.videoTracks.size(); ++ti) {
        const Track& track = seq.videoTracks[ti];
        if (solo >= 0 ? int(ti) != solo : track.muted) continue;
        if (solo < 0 && hiddenMatte[ti]) continue;
        FrameTime from = 0, to = 0;
        if (const Transition* active = activeTransition(track, t, from, to)) {
            const Clip* A = findClip(track, active->clipA);
            const Clip* B = findClip(track, active->clipB);
            const Clip* top = B ? B : A;
            gpu::Item item;
            item.blendMode = blendModeIndex(top ? top->blendMode : "normal");
            const double u = std::min(1.0, (double(t - from) + active->phase) / double(std::max<FrameTime>(1, to - from)));
            const int kind = active->type == "cross_dissolve" ? 0 : gpuTransitionParams(active->type, active->params, u, W, H, item.transitionParams);
            // Smooth Cut: the transition's first frame of A and last of B, each drawn here, morphed along their flow (as
            // transitionLayer does: measured once from the pair, on the CPU, and kept), gpumix.frag's 18.
            std::shared_ptr<const FlowField> flow;
            double flowScale = 1;
            const bool smooth = active->type == "smooth_cut" && A && A->enabled && B && B->enabled;
            if (smooth && W >= 16 && H >= 16 && gpuMixesTransition(seq, track, *active)) {
                const std::string key = smoothCutKey(*active, from, to, W, H, o, false);
                flow = frameFlow(nullptr, nullptr, key, W, flowScale);
                if (!flow) {
                    const Image fa = clipLayer(p, seq, *A, from, o, nullptr), fb = clipLayer(p, seq, *B, to - 1, o, nullptr);
                    if (fa.width == W && fa.height == H && fb.width == W && fb.height == H) flow = frameFlow(&fa, &fb, key, W, flowScale);
                }
            }
            if (flow) {
                item.b.emplace();
                drawn |= layerOf(*A, item.a, from);
                drawn |= layerOf(*B, *item.b, to - 1);
                std::fill(std::begin(item.transitionParams), std::end(item.transitionParams), 0.0f);
                item.transitionParams[0] = 18, item.transitionParams[1] = float(std::clamp(u, 0.0, 1.0));
                item.transitionParams[4] = float(flowScale), item.transitionParams[5] = float(flow->step);
                item.transitionParams[6] = float(flow->gw), item.transitionParams[7] = float(flow->gh);
                item.transitionTableWidth = flow->gw;
                item.transitionTable.resize(size_t(flow->gw) * size_t(flow->gh) * 4);
                for (size_t i = 0; i < flow->v.size(); ++i) item.transitionTable[i * 4] = float(flow->v[i].x), item.transitionTable[i * 4 + 1] = float(flow->v[i].y);
                item.dissolve = item.transitionParams[1];
                item.transition = 18;
            } else if (!smooth && gpuMixesTransition(seq, track, *active)) {
                item.b.emplace();
                if (A && A->enabled) drawn |= layerOf(*A, item.a);
                if (B && B->enabled) drawn |= layerOf(*B, *item.b);
                item.dissolve = float(std::clamp(u, 0.0, 1.0));
                if (active->type == "ofx") {
                    // Mixed by its plug-in, from the two sides placed on the canvas into another of the compositor's
                    // textures, at the transition's frame and scale as transitionLayer gives them.
                    auto step = std::make_shared<gpu::TextureStep>();
                    ofx::PluginDesc plugin;
                    step->name = ofx::Registry::instance().lookUp(active->params, plugin, nullptr) ? plugin.label : std::string("an OpenFX transition");
                    step->run = [effect = active->params, at = double(t - from), u, scale = double(W) / std::max(1, seq.width),
                                 working = &currentWorkingSpace(), where = currentExpressionContext()](
                                    const unsigned* sides, int count, unsigned to, int w, int h, std::string* why) {
                        if (count != 2) return false;
                        ExpressionScope expressions(where.project, where.sequence, where.clip, where.cancel);
                        const WorkingSpaceScope space(working);
                        return ofx::applyTransitionTexture(effect, at, u, ofx::GlPicture{sides[0], w, h}, ofx::GlPicture{sides[1], w, h},
                                                           ofx::GlPicture{to, w, h}, scale, why, working);
                    };
                    item.transitionStep = std::move(step);
                } else if (active->type != "cross_dissolve") {
                    item.transition = kind;
                }
            } else {
                // Mixed on the CPU; from or to an adjustment layer, over the canvas beneath it, drawn here so far and read
                // back, which then goes on from there.
                Image below;
                bool over = false;
                for (const Clip* k : {A, B}) over |= k && k->enabled && k->isGenerator() && k->generator.type == "adjustment";
                if (over && drawn) {
                    if (!adjustmentOnCpu.empty()) return fallback("an adjustment layer: " + adjustmentOnCpu);
                    gpu::Frame part;
                    part.width = W, part.height = H, part.flatten = false, part.part = true;
                    part.items = std::move(frame.items);
                    if (std::string cause; !gpu::execute(part, &below, nullptr, &cause))
                        return fallback("the GPU could not draw it" + (cause.empty() ? std::string() : ": " + cause));
                    frame.items.clear();
                    gpu::Item canvasItem;
                    canvasItem.a = cpuLayer(Image(below));
                    frame.items.push_back(std::move(canvasItem));
                }
                item.a = cpuLayer(transitionLayer(p, seq, track, *active, from, to, t, o, below.empty() ? nullptr : &below, W, H));
                drawn |= !item.a.image.empty();
                gpu::countLayer(false, "a " + active->type + " transition");
            }
            frame.items.push_back(std::move(item));
            continue;
        }
        if (const Clip* c = clipAt(track, t)) {
            gpu::Item item;
            item.blendMode = blendModeIndex(c->blendMode);
            if (!layerOf(*c, item.a)) continue;
            drawn = true;
            if (const Effect* e = enabledEffect(seq, *c, "displace_by_layer")) {
                // Moved by a map (displaceLayer's): another track's picture now (none there, or no track: nothing
                // moves), or its own; the edges its picture's, the map blurred first.
                DisplaceSettings ds;
                const bool self = std::lround(e->p("source", t - c->start, 0)) != 0;
                if (displaceGeometry(p, seq, *c, *e, t, o, W, H, ds)) {
                    const bool across = ds.horizontal != DisplaceChannel::Off && ds.horizontalAmount != 0;
                    const bool down = ds.vertical != DisplaceChannel::Off && ds.verticalAmount != 0;
                    bool mapped = self;
                    if (!self && (across || down))
                        if (const int m = matteTrack(seq, ti, *c, *e, t); m >= 0)
                            if (const Clip* mc = clipAt(seq.videoTracks[size_t(m)], t);
                                mc && mc->enabled && !(mc->isGenerator() && mc->generator.type == "adjustment")) {
                                item.displaceMap.emplace();
                                mapped = layerOf(*mc, *item.displaceMap);
                            }
                    if (mapped && (across || down)) {
                        item.displace = true;
                        item.displaceSelf = self;
                        float* q = item.displaceParams;
                        q[0] = 31, q[1] = float(ds.horizontal), q[2] = float(ds.vertical), q[3] = float(ds.edge);
                        q[4] = float(ds.horizontalAmount), q[5] = float(ds.verticalAmount), q[6] = ds.bicubic ? 1 : 0, q[7] = ds.turned ? 1 : 0;
                        if (ds.right > ds.left && ds.bottom > ds.top)
                            q[8] = float(std::clamp(ds.left, 0, W)), q[9] = float(std::clamp(ds.top, 0, H)), q[10] = float(std::clamp(ds.right, 0, W)),
                            q[11] = float(std::clamp(ds.bottom, 0, H));
                        else
                            q[10] = float(W), q[11] = float(H);
                        // (as displaceTurned works them out, in floats)
                        const float a0 = float(ds.across[0]), a1 = float(ds.across[1]), d0 = float(ds.down[0]), d1 = float(ds.down[1]);
                        const float det = a0 * d1 - a1 * d0;
                        q[12] = float(ds.origin[0]), q[13] = float(ds.origin[1]), q[14] = a0, q[15] = a1;
                        q[16] = d0, q[17] = d1, q[18] = det < 0 ? -1.0f : 1.0f, q[19] = std::fabs(det);
                        const double reach = ds.bicubic ? 3.0 : 1.5;
                        q[20] = float(std::min(0.5, reach / std::max(1e-9, std::hypot(ds.across[0], ds.across[1]))));
                        q[21] = float(std::min(0.5, reach / std::max(1e-9, std::hypot(ds.down[0], ds.down[1]))));
                        q[22] = across ? 1 : 0, q[23] = down ? 1 : 0;
                        if (ds.turned && !(std::fabs(ds.across[0] * ds.down[1] - ds.across[1] * ds.down[0]) > 1e-9 && q[19] > 0)) item.displace = false;
                        // (through its mask, drawn on the canvas from its shape alone: four values to a texel)
                        if (item.displace && hasMask(*e, t - c->start))
                            if (const std::vector<float> mask = effectMaskOnCanvas(p, seq, *c, t, o, *e, nullptr, W, H);
                                mask.size() == size_t(W) * size_t(H)) {
                                item.displaceMaskWidth = (W + 3) / 4;
                                item.displaceMask.assign(size_t(item.displaceMaskWidth) * 4 * size_t(H), 0.0f);
                                for (int y = 0; y < H; ++y)
                                    std::copy(mask.begin() + std::ptrdiff_t(size_t(y) * size_t(W)), mask.begin() + std::ptrdiff_t(size_t(y + 1) * size_t(W)),
                                              item.displaceMask.begin() + std::ptrdiff_t(size_t(y) * size_t(item.displaceMaskWidth) * 4));
                                q[24] = 1;
                            }
                        // (the map's blur: gaussian's passes, as Painterly's)
                        if (const GaussianPlan plan = gaussianPlan(ds.mapBlur / 2); ds.mapBlur > 0 && (plan.byBoxes || !plan.kernel.empty())) {
                            gpu::ColorOp f;
                            f.kind = gpu::ColorOp::Filter;
                            for (int dim = 0; dim < 2; ++dim) {
                                if (plan.byBoxes) {
                                    for (int r : plan.boxes) {
                                        gpu::ColorOp::FilterPass fp;
                                        fp.mode = 1;
                                        fp.params[0] = float(r), fp.params[1] = float(dim);
                                        fp.params[4] = fp.params[5] = fp.params[6] = fp.params[7] = 1;
                                        f.passes.push_back(fp);
                                    }
                                } else {
                                    gpu::ColorOp::FilterPass fp;
                                    fp.mode = 48;
                                    fp.params[0] = float(plan.kernel.size() - 1), fp.params[1] = float(dim);
                                    std::copy(plan.kernel.begin(), plan.kernel.begin() + std::min<size_t>(plan.kernel.size(), 56), fp.params + 4);
                                    f.passes.push_back(fp);
                                }
                            }
                            item.displaceBlur.push_back(std::move(f));
                        }
                    }
                    if (!item.displace) item.displaceMap.reset();
                }
            }
            if (const Effect* e = trackMatteOf(*c)) {
                // Seen through the matte track's picture (none there now: an empty matte; no track: no matte).
                if (const int m = matteTrack(seq, ti, *c, *e, t); m >= 0) {
                    const FrameTime lt = t - c->start;
                    item.matte.emplace();
                    item.matteLuma = e->p("composite", lt, 0) > 0.5, item.matteReverse = e->p("reverse", lt, 0) > 0.5;
                    if (const Clip* mc = clipAt(seq.videoTracks[size_t(m)], t); mc && !(mc->isGenerator() && mc->generator.type == "adjustment"))
                        layerOf(*mc, *item.matte);
                }
            }
            frame.items.push_back(std::move(item));
        }
    }
    if (!adjustmentOnCpu.empty()) return fallback("an adjustment layer: " + adjustmentOnCpu);
    // Captions are drawn on the CPU, before the display transform.
    const CaptionTrack* captions = opts.captions ? captionTrackFor(seq) : nullptr;
    if (captions && !captionAt(*captions, t)) captions = nullptr;
    const ColorSpace* display = opts.displaySpace.empty() ? nullptr : findColorSpace(opts.displaySpace);
    if (display && !captions) frame.display = conversionLut(trimTargetSpace(seq, {}), *display, trimTargetPeak(seq, {}));
    Image img;
    if (std::string cause; !gpu::execute(frame, captions || !out8 ? &img : nullptr, captions ? nullptr : out8, &cause))
        return fallback("the GPU could not draw it" + (cause.empty() ? std::string() : ": " + cause));
    if (captions) {
        drawCaption(img, *captions, t, &trimTargetSpace(seq, {}));
        if (display) convertColor(img, trimTargetSpace(seq, {}), *display, trimTargetPeak(seq, {}));
        if (out8) {
            *out8 = QImage(img.width, img.height, QImage::Format_RGBA8888);
            toRgba8(img, out8->bits(), size_t(out8->bytesPerLine()));
        }
    }
    if (out) *out = std::move(img);
    return true;
}

}  // namespace

QImage renderProgramFrameRgba8(const Project& p, const Sequence& seq, FrameTime t, const RenderOptions& o) {
    ExpressionScope expressions(&p, &seq, nullptr, o.cancel);  // (core/Expression.h)
    ofx::HostFailuresScope failures;  // (a plug-in that failed on the GPU's try is not rendered again on the CPU)
    QImage q;
    if (o.gpu && o.depth == 0 && gpuProgramFrame(p, seq, t, o, nullptr, &q)) return q;
    RenderOptions cpu = o;
    cpu.gpu = false;
    const Image img = renderProgramFrame(p, seq, t, cpu);
    const stages::Scope stage("display");  // (core/StageTimes.h: the monitor's 8-bit picture)
    q = QImage(img.width, img.height, QImage::Format_RGBA8888);
    if (img.width > 0) toRgba8(img, q.bits(), size_t(q.bytesPerLine()));
    return q;
}

Image renderProgramFrame(const Project& p, const Sequence& seq, FrameTime t, const RenderOptions& o) {
    ExpressionScope expressions(&p, &seq, nullptr, o.cancel);  // (core/Expression.h)
    ofx::HostFailuresScope failures;  // (a plug-in that failed on the GPU's try is not rendered again on the CPU)
    if (o.gpu && o.depth == 0) {
        Image img;
        if (gpuProgramFrame(p, seq, t, o, &img, nullptr)) return img;
    }
    // A trim pass: each eye as its target shows it, captions over that (as exports burn them in).
    const TrimTarget* trim = o.depth == 0 && !o.trimTarget.empty() ? findTrimTarget(seq, o.trimTarget) : nullptr;
    const std::string shown = trim ? trim->id : std::string();
    // Graded scene-referred, each target has its own output transform: the trim's target (its trim after it), or the
    // display the frame is viewed on, rather than the master's picture converted.
    const bool scene = o.depth == 0 && sceneReferredWorking(seq);
    const ColorSpace* display = o.depth == 0 && !o.displaySpace.empty() ? findColorSpace(o.displaySpace) : nullptr;
    const ColorSpace* asked = scene && !o.outputSpace.empty() ? findColorSpace(o.outputSpace) : nullptr;
    const ColorSpace* drawn = scene && !trim && display ? display : scene && !trim && asked ? asked : &trimTargetSpace(seq, shown);  // (once made)
    auto eyeFrame = [&](int eye) {
        RenderOptions e = o;
        e.eye = eye;
        if (scene) {
            e.outputSpace = drawn->id;
            e.outputPeak = drawn == asked && o.outputPeak > 0 ? o.outputPeak : trimTargetPeak(seq, shown);
            e.sceneLight = o.sceneLight || trim;
        }
        Image img = renderSequenceFrame(p, seq, t, e);
        flattenOver(img, 0, 0, 0);
        if (trim) applyTrimPass(img, p, seq, t, *trim, scene ? &linearColorSpace(workingColorSpace(seq).primaries) : nullptr, o.highQuality);
        if (o.captions && o.depth == 0)
            if (const CaptionTrack* track = captionTrackFor(seq)) drawCaption(img, *track, t, drawn);
        return img;
    };
    Image img;
    if (seq.stereo3d && o.depth == 0 && o.stereoView != StereoView::Left)
        img = o.stereoView == StereoView::Right ? eyeFrame(1) : combineStereo(eyeFrame(0), eyeFrame(1), o.stereoView);
    else
        img = eyeFrame(seq.stereo3d && o.depth == 0 ? 0 : o.eye);
    if (display && display != drawn) convertColor(img, *drawn, *display, trimTargetPeak(seq, shown));
    return img;
}

namespace {
bool clipGeometry(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, Geometry& g) {
    ExpressionScope expressions(&p, &seq, &c);  // (core/Expression.h)
    double mw = seq.width, mh = seq.height;
    if (!c.isGenerator()) {
        const MediaItem* m = p.findMedia(c.mediaId);
        if (!m) return false;
        if (m->kind == MediaKind::Sequence) {
            const Sequence* nested = p.findSequence(m->sequenceId);
            if (!nested) return false;
            mw = nested->width;
            mh = nested->height;
        } else {
            if (!m->hasVideo && m->kind != MediaKind::Image) return false;
            if (m->width > 0) mw = m->width;
            if (m->height > 0) mh = m->height;
            // Reframe 360: a view at the sequence's shape (as clipLayer draws it).
            if (enabledEffect(seq, c, "reframe_360")) mw = std::max(1.0, std::round(mh * seq.width / std::max(1, seq.height)));
        }
    }
    g = clipGeometry(c, t - c.start, mw, mh, seq.width, seq.height, seq.fpsValue());
    return g.sx != 0 && g.sy != 0;
}
}  // namespace

bool clipFrameSize(const Project& p, const Sequence& seq, const Clip& c, double& w, double& h) {
    ExpressionScope expressions(&p, &seq, &c);  // (core/Expression.h)
    Geometry g;
    if (!clipGeometry(p, seq, c, c.start, g)) return false;
    w = g.mw;
    h = g.mh;
    return true;
}

bool clipEffectFrameSize(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, double& w, double& h) {
    ExpressionScope expressions(&p, &seq, &c);  // (core/Expression.h)
    Geometry g;
    if (!clipGeometry(p, seq, c, t, g) || g.mw <= 0) return false;
    // (as effectPixelScale counts the effects' pixels: the frame as fitted to the sequence, before the clip's own scale)
    const double perPixel = effectPixelScale(c, t - c.start, g.sx, g.mw, 1);
    w = perPixel > 0 ? 1 / perPixel : g.mw;
    h = g.mh * w / g.mw;
    return true;
}

bool clipFrameToSequence(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, double u, double v,
                         double& x, double& y) {
    ExpressionScope expressions(&p, &seq, &c);  // (core/Expression.h)
    Geometry g;
    if (!clipGeometry(p, seq, c, t, g)) return false;
    const double rx = (u * g.mw - g.mw / 2 - g.ax) * g.sx, ry = (v * g.mh - g.mh / 2 - g.ay) * g.sy;
    const double cr = std::cos(g.rot), sr = std::sin(g.rot);
    x = seq.width / 2.0 + g.px + rx * cr - ry * sr;
    y = seq.height / 2.0 + g.py + rx * sr + ry * cr;
    return true;
}

bool sequenceToClipFrame(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, double x, double y,
                         double& u, double& v) {
    ExpressionScope expressions(&p, &seq, &c);  // (core/Expression.h)
    Geometry g;
    if (!clipGeometry(p, seq, c, t, g)) return false;
    const double pxs = x - seq.width / 2.0 - g.px, pys = y - seq.height / 2.0 - g.py;
    const double cr = std::cos(g.rot), sr = std::sin(g.rot);
    const double rx = pxs * cr + pys * sr, ry = -pxs * sr + pys * cr;
    u = (rx / g.sx + g.mw / 2 + g.ax) / g.mw;
    v = (ry / g.sy + g.mh / 2 + g.ay) / g.mh;
    return true;
}

QImage captionImage(const CaptionTrack& track, FrameTime t, int width, int height, QPoint* origin) {
    const Caption* cap = captionAt(track, t);
    if (!cap || width < 8 || height < 8) return QImage();
    const CaptionStyle& st = track.style;
    const int anim = std::clamp(st.animation, 0, 4);
    const int spoken = anim ? captionWordAt(*cap, t) : -1;  // the word being said
    QFont f(QString::fromStdString(st.font));
    // One word at a time is shown large.
    const double px = std::max(4.0, st.size * height * (anim == 4 ? 1.8 : 1.0));
    f.setPixelSize(int(std::lround(px)));
    f.setBold(st.bold || anim == 4);
    f.setItalic(cap->italic);
    f.setHintingPreference(QFont::PreferNoHinting);
    const QFontMetricsF fm(f);
    // The words of each line, numbered through the caption.
    struct Word {
        QString text;
        int line = 0, index = 0;
        double x = 0, w = 0;  // within the line
    };
    std::vector<Word> words;
    QStringList lines = (st.allCaps ? QString::fromStdString(cap->text).toUpper() : QString::fromStdString(cap->text)).split('\n');
    {
        int index = 0;
        for (int li = 0; li < lines.size(); ++li) {
            int pos = 0;
            const QString& line = lines[li];
            while (pos < line.size()) {
                while (pos < line.size() && line[pos].isSpace()) ++pos;
                if (pos >= line.size()) break;
                int end = pos;
                while (end < line.size() && !line[end].isSpace()) ++end;
                const QString word = line.mid(pos, end - pos);
                words.push_back({word, li, index++, fm.horizontalAdvance(line.left(pos)), fm.horizontalAdvance(word)});
                pos = end;
            }
        }
    }
    if (anim == 4) {
        // Only the word being said, on a line of its own.
        const Word* w = nullptr;
        for (const Word& x : words)
            if (x.index == spoken) w = &x;
        if (!w) return QImage();
        lines = QStringList{w->text};
        words = {{w->text, 0, w->index, 0, w->w}};
    }
    const double lineH = fm.height() * 1.1, padX = px * 0.3, padY = px * 0.08;
    double blockW = 0;
    for (const QString& l : lines) blockW = std::max(blockW, fm.horizontalAdvance(l));
    const double blockH = lineH * double(lines.size());
    // Where the style puts captions, or at the top (as far from it as the style is from the bottom),
    // or in the middle; centred, or lined up inside the graphics-safe margins (EBU R95: 5 %).
    const double fromBottom = std::clamp(st.position, 0.05, 1.0) * height;
    const double bottom = cap->vertical == kCaptionTop      ? std::min(height - fromBottom, height / 2.0 - blockH / 2) + blockH
                          : cap->vertical == kCaptionMiddle ? (height + blockH) / 2
                                                            : fromBottom;
    const double margin = width * 0.05;
    auto leftOf = [&](double w) {
        return cap->align == kCaptionLeft ? margin : cap->align == kCaptionRight ? width - margin - w : width / 2.0 - w / 2;
    };
    const double grow = (anim == 3 ? 0.25 : 0.0) + std::max(0.0, st.shadow) + std::max(0.0, st.outline);  // room for a popped word, shadow, outline
    // Render only the caption's area, then blend it over the frame.
    const int x0 = std::max(0, int(std::floor(leftOf(blockW) - padX - 2 - grow * px)));
    const int x1 = std::min(width, int(std::ceil(leftOf(blockW) + blockW + padX + 2 + grow * px)));
    const int y0 = std::max(0, int(std::floor(bottom - blockH - padY - 2 - grow * px)));
    const int y1 = std::min(height, int(std::ceil(bottom + padY + 2 + grow * px)));
    if (x1 <= x0 || y1 <= y0) return QImage();
    QImage qi(x1 - x0, y1 - y0, QImage::Format_RGBA8888_Premultiplied);
    qi.fill(Qt::transparent);
    {
        QPainter pa(&qi);
        pa.setRenderHint(QPainter::Antialiasing);
        pa.translate(-x0, -y0);
        auto col = [](double r, double g, double b, double a) {
            return QColor::fromRgbF(float(std::clamp(r, 0.0, 1.0)), float(std::clamp(g, 0.0, 1.0)),
                                    float(std::clamp(b, 0.0, 1.0)), float(std::clamp(a, 0.0, 1.0)));
        };
        QPainterPath text, said;
        for (int li = 0; li < lines.size(); ++li) {
            const double lw = fm.horizontalAdvance(lines[li]);
            const double left = leftOf(lw);
            const double top = bottom - blockH + li * lineH;
            const double baseline = top + (lineH - fm.height()) / 2 + fm.ascent();
            // Word by word: only what has been said so far, its box growing with it.
            double shownW = lw;
            if (anim == 1) {
                shownW = 0;
                for (const Word& w : words)
                    if (w.line == li && w.index <= spoken) shownW = w.x + w.w;
            }
            if (st.boxOpacity > 0 && !lines[li].isEmpty() && shownW > 0)
                pa.fillRect(QRectF(left - padX, top - padY, shownW + 2 * padX, lineH + 2 * padY), col(st.boxR, st.boxG, st.boxB, st.boxOpacity));
            if (anim == 0) {
                text.addText(QPointF(left, baseline), f, lines[li]);
                continue;
            }
            for (const Word& w : words) {
                if (w.line != li || (anim == 1 && w.index > spoken)) continue;
                if (w.index == spoken && anim >= 2) {
                    QPainterPath p;
                    p.addText(QPointF(left + w.x, baseline), f, w.text);
                    if (anim == 3) {
                        // Pops up over its first few frames.
                        const auto starts = captionWordStarts(*cap);
                        const double since = (double(t - cap->start) - starts[size_t(w.index)] * double(cap->end - cap->start));
                        const double sc = 1 + grow * std::clamp(since / 3.0 + 0.34, 0.0, 1.0);
                        const QPointF c(left + w.x + w.w / 2, top + lineH / 2);
                        QTransform tr;
                        tr.translate(c.x(), c.y());
                        tr.scale(sc, sc);
                        tr.translate(-c.x(), -c.y());
                        p = tr.map(p);
                    }
                    said.addPath(p);
                } else {
                    text.addText(QPointF(left + w.x, baseline), f, w.text);
                }
            }
        }
        const double outlineWidth = std::max(st.outline, anim == 4 ? 0.06 : 0.0) * px * 2;
        if (st.shadow > 0) {
            // A soft-edged drop shadow down and to the right, under the outline too.
            const QPointF off(st.shadow * px, st.shadow * px);
            QPainterPath both = text;
            both.addPath(said);
            both.translate(off);
            const QColor sc = col(0, 0, 0, st.shadowOpacity);
            if (outlineWidth > 0) pa.strokePath(both, QPen(sc, outlineWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            pa.fillPath(both, sc);
        }
        if (outlineWidth > 0) {
            const QPen pen(col(st.outlineR, st.outlineG, st.outlineB, 1), outlineWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            pa.strokePath(text, pen);
            pa.strokePath(said, pen);
        }
        // A caption's own colour (a speaker's) in place of the track's.
        int ownR = 0, ownG = 0, ownB = 0;
        const bool own = captionColour(*cap, ownR, ownG, ownB);
        pa.fillPath(text, own ? QColor(ownR, ownG, ownB) : col(st.textR, st.textG, st.textB, 1));
        pa.fillPath(said, col(st.hiR, st.hiG, st.hiB, 1));
    }
    if (origin) *origin = QPoint(x0, y0);
    return qi;
}

void drawCaption(Image& img, const CaptionTrack& track, FrameTime t, const ColorSpace* space) {
    QPoint at;
    const QImage qi = captionImage(track, t, img.width, img.height, &at);
    if (qi.isNull()) return;
    const int x0 = at.x(), y0 = at.y(), x1 = x0 + qi.width(), y1 = y0 + qi.height();
    if (space && space->id != rec709Space().id) {
        // Caption colours are SDR: convert the rendered patch into the picture's space.
        Image patch(qi.width(), qi.height());
        for (int y = 0; y < patch.height; ++y) {
            const uchar* s = qi.constScanLine(y);
            float* d = patch.row(y);
            for (int x = 0; x < patch.width * 4; ++x) d[x] = s[x] / 255.0f;
        }
        convertColor(patch, rec709Space(), *space);
        for (int y = 0; y < patch.height; ++y) {
            const float* s = patch.row(y);
            float* d = img.row(y0 + y) + size_t(x0) * 4;
            for (int x = 0; x < patch.width; ++x, s += 4, d += 4)
                for (int c = 0; c < 4; ++c) d[c] = s[c] + d[c] * (1 - s[3]);
        }
        return;
    }
    const float k = 1.0f / 255.0f;
    for (int y = y0; y < y1; ++y) {
        const uchar* s = qi.constScanLine(y - y0);
        float* d = img.row(y) + size_t(x0) * 4;
        for (int x = 0; x < x1 - x0; ++x, s += 4, d += 4) {
            const float a = s[3] * k;
            if (a <= 0) continue;
            for (int c = 0; c < 4; ++c) d[c] = s[c] * k + d[c] * (1 - a);
        }
    }
}

Image colourReferenceFrame(const Project& p, const Sequence& s, FrameTime t) {
    ExpressionScope expressions(&p, &s);  // (core/Expression.h)
    RenderOptions o;
    o.scale = std::min(1.0, 480.0 / std::max(1, s.width));
    o.displaySpace = "rec709";  // as renderMediaFrame gives the clips' own frames
    return renderProgramFrame(p, s, std::clamp<FrameTime>(t, 0, std::max<FrameTime>(0, s.duration() - 1)), o);
}

namespace {

// A clip's source frame at `at` (its first frame when `at` is outside it) as the film-scan effects get it: decoded, in
// the picture's own curve (`transfer`), its own size up to 2048 on the longer side; empty for a clip with none.
Image clipPictureAt(const Project& p, const Sequence& s, const Clip& c, FrameTime at, Transfer* transfer = nullptr) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m || (m->kind != MediaKind::Video && m->kind != MediaKind::Image) || (!m->hasVideo && m->kind != MediaKind::Image)) return {};
    // (The file clipSource reads when not viewing proxies: its layer, an SDR sequence's gain-map JPEG as SDR.)
    std::string path = pictureSource(*m, false, true);
    if (!c.layer.empty() && (path != m->proxyPath || fileOnline(m->path))) path = layerPath(m->path, c.layer);
    if (m->gainMap && path == m->path && m->colorOverride.empty() && !frameDisplay(s).hdr()) path = gainMapPath(path, false);
    const FrameTime t = c.contains(at) ? at : c.start;
    const double sec = m->kind == MediaKind::Video ? std::max(0.0, c.sourceFrameAt(t) / s.fpsValue()) : 0.0;
    const double mw = m->width > 0 ? m->width : s.width, mh = m->height > 0 ? m->height : s.height;
    const double k = std::min(1.0, 2048 / std::max(mw, mh));
    Frame16Ptr f = MediaPool::instance().videoFrame(path, pictureMoment(*m, path, sec), std::max(1, int(std::lround(mw * k))), std::max(1, int(std::lround(mh * k))), true);
    if (!f) return {};
    if (transfer) *transfer = pictureColorSpace(*m, path).transfer;
    return toImage(*f);
}

}  // namespace

bool takePerforationReference(const Project& p, const Sequence& s, const Clip& c, Effect& e, FrameTime at, std::string* error) {
    const Image img = clipPictureAt(p, s, c, at);
    PerfSettings ps;
    ps.side = e.p("side", 0) > 0.5 ? 1 : 0;
    ps.rebate = e.p("rebate", 0, 12) / 100;
    const std::vector<Point2> perfs = findPerforations(img, ps);
    if (perfs.empty()) {
        if (error) *error = img.empty() ? "The clip has no picture" : "No perforations found in the rebate (check its side and width)";
        return false;
    }
    e.strings["reference"] = perforationsToString(perfs, img.width, img.height);
    return true;
}

bool takeFilmBase(const Project& p, const Sequence& s, const Clip& c, Effect& e, FrameTime at, std::string* error) {
    Transfer transfer = Transfer::Srgb;
    const Image img = clipPictureAt(p, s, c, at, &transfer);
    double base[3];
    const ScanEncoding encoding = ScanEncoding(std::clamp(int(std::lround(e.p("scan", 0))), 0, 2));
    if (!filmBase(img, encoding, transfer, base)) {
        if (error) *error = img.empty() ? "The clip has no picture" : "No film base found in the frame";
        return false;
    }
    e.params["base_from"] = Param(1);
    e.params["base_r"] = Param(base[0]);
    e.params["base_g"] = Param(base[1]);
    e.params["base_b"] = Param(base[2]);
    return true;
}

bool keyScreen(Project& p, Sequence& s, Id clip, FrameTime at, std::string* error) {
    Clip* c = edit::clipById(s, clip);
    const MediaItem* m = c && c->mediaId ? p.findMedia(c->mediaId) : nullptr;
    if (!m || (m->kind != MediaKind::Video && m->kind != MediaKind::Image)) {
        if (error) *error = "Keying needs a video or picture clip";
        return false;
    }
    const FrameTime t = c->contains(at) ? at : c->start + c->duration / 2;
    const double sec = m->kind == MediaKind::Video ? std::max(0.0, c->sourceFrameAt(t) / s.fpsValue()) : 0.0;
    double rgb[3];
    if (!estimateScreenColor(renderMediaFrame(p, *m, sec, 480, 270), rgb)) {
        if (error) *error = "No green or blue screen stands out in the clip";
        return false;
    }
    auto it = std::find_if(c->effects.begin(), c->effects.end(), [](const Effect& e) { return e.type == "screen_key"; });
    if (it == c->effects.end()) it = c->effects.insert(c->effects.begin(), makeEffect(p, "screen_key"));
    it->params["key.r"] = Param(rgb[0]);
    it->params["key.g"] = Param(rgb[1]);
    it->params["key.b"] = Param(rgb[2]);
    return true;
}

int matchClipColour(Project& p, Sequence& s, const std::vector<Id>& clips, const Image& reference, FrameTime at) {
    if (reference.empty()) return 0;
    int n = 0;
    for (Id id : clips) {
        Clip* c = edit::clipById(s, id);
        const MediaItem* m = c && c->mediaId ? p.findMedia(c->mediaId) : nullptr;
        if (!m || (m->kind != MediaKind::Video && m->kind != MediaKind::Image)) continue;
        const FrameTime t = c->contains(at) ? at : c->start + c->duration / 2;
        const double sec = m->kind == MediaKind::Video ? std::max(0.0, c->sourceFrameAt(t) / s.fpsValue()) : 0.0;
        Effect e = colorMatchCorrection(renderMediaFrame(p, *m, sec, 480, 270), reference, p.newId());
        e.strings["match"] = "1";
        auto it = std::find_if(c->effects.begin(), c->effects.end(),
                               [](const Effect& x) { return x.type == "color_correct" && x.strings.count("match"); });
        if (it != c->effects.end()) {
            e.id = it->id;
            *it = e;
        } else {
            c->effects.insert(c->effects.begin(), e);
        }
        ++n;
    }
    return n;
}

namespace {

// Blends a premultiplied 8-bit patch over the float frame at (x0, y0), its
// SDR colours first moved into the frame's space.
void blendPatch(Image& img, const QImage& qi, int x0, int y0, const ColorSpace* space, float opacity = 1.0f) {
    clearWideRegisters();  // (it has just been drawn)
    Image patch(qi.width(), qi.height());
    for (int y = 0; y < patch.height; ++y) {
        const uchar* s = qi.constScanLine(y);
        float* d = patch.row(y);
        for (int x = 0; x < patch.width * 4; ++x) d[x] = s[x] / 255.0f * opacity;
    }
    if (space && space->id != rec709Space().id) convertColor(patch, rec709Space(), *space);
    for (int y = 0; y < patch.height; ++y) {
        const int ty = y0 + y;
        if (ty < 0 || ty >= img.height) continue;
        const float* s = patch.row(y);
        for (int x = 0; x < patch.width; ++x, s += 4) {
            const int tx = x0 + x;
            if (tx < 0 || tx >= img.width) continue;
            float* d = img.at(tx, ty);
            for (int c = 0; c < 4; ++c) d[c] = s[c] + d[c] * (1 - s[3]);
        }
    }
}

// Where a w x h block sits for corner c (0-2 top left/centre/right, 3-5 bottom), inside a 3 % margin.
QPoint cornerPos(int c, int w, int h, int W, int H) {
    const int mx = int(std::lround(0.03 * W)), my = int(std::lround(0.03 * H));
    const int col = c % 3, row = c / 3;
    const int x = col == 0 ? mx : col == 1 ? (W - w) / 2 : W - mx - w;
    const int y = row == 0 ? my : H - my - h;
    return {x, y};
}

}  // namespace

void drawBurnIns(Image& img, const Project& p, const Sequence& seq, FrameTime t, const BurnIn& b, const QImage* watermark,
                 const ColorSpace* space, FrameTime timecode, bool dropFrame) {
    if (img.width < 8 || img.height < 8) return;
    // Frame lines under everything else.
    if (b.frameLines)
        if (const std::vector<FrameLine> fl = sequenceFrameLines(p, seq, t); !fl.empty()) {
            QImage lines(img.width, img.height, QImage::Format_RGBA8888_Premultiplied);
            lines.fill(Qt::transparent);
            QPainter pa(&lines);
            paintFrameLines(pa, QRectF(0, 0, img.width, img.height), fl, std::max(1.0, img.height / 720.0));
            pa.end();
            blendPatch(img, lines, 0, 0, space);
        }
    // The logo first, so the text stays readable over it.
    if (watermark && !watermark->isNull() && b.watermarkOpacity > 0) {
        const int ww = std::max(1, int(std::lround(std::clamp(b.watermarkWidth, 0.01, 1.0) * img.width)));
        const QImage logo = watermark->scaledToWidth(ww, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888_Premultiplied);
        const QPoint at = cornerPos(std::clamp(b.watermarkCorner, 0, 5), logo.width(), logo.height(), img.width, img.height);
        blendPatch(img, logo, at.x(), at.y(), space, float(std::clamp(b.watermarkOpacity, 0.0, 1.0)));
    }
    QStringList lines;
    if (b.timecode) lines << QString::fromStdString(formatTimecode(timecode >= 0 ? timecode : t, seq.fps, dropFrame));
    const FilmGauge& gauge = filmGauge(seq.filmGauge);
    if (b.footage) lines << QString::fromStdString(formatFeetFrames(t, gauge));
    // The top clip (its name), and the top one with footage (its film numbers: a title over the picture has none).
    const Clip* top = nullptr;
    const Clip* film = nullptr;
    const MediaItem* filmMedia = nullptr;
    for (int i = int(seq.videoTracks.size()) - 1; i >= 0 && !film; --i) {
        if (seq.videoTracks[size_t(i)].muted) continue;
        const Clip* c = edit::clipAt(seq, TrackRef{TrackKind::Video, i}, t);
        if (!c || !c->enabled) continue;
        if (!top) top = c;
        if (const MediaItem* m = c->mediaId && !c->isGenerator() ? p.findMedia(c->mediaId) : nullptr; m && m->kind != MediaKind::Sequence) {
            film = c;
            filmMedia = m;
        }
    }
    if (b.clipName && top) {
        std::string name = top->name;
        if (const MediaItem* m = top->mediaId ? p.findMedia(top->mediaId) : nullptr; name.empty() && m) name = m->name;
        lines << QString::fromStdString(name);
    }
    for (const bool ink : {false, true}) {
        if (!(ink ? b.inkNumber : b.keyNumber) || !filmMedia) continue;
        const std::string n = mediaFilmNumberText(*filmMedia, ink, clipMediaFrame(*film, t, seq, *filmMedia), gauge);
        if (!n.empty()) lines << QString::fromStdString(n);
    }
    if (!b.text.empty()) lines << QString::fromStdString(b.text);
    if (lines.isEmpty()) return;
    QFont f(QStringLiteral("Monospace"));
    f.setStyleHint(QFont::TypeWriter);
    f.setPixelSize(std::max(6, int(std::lround(std::clamp(b.size, 0.01, 0.2) * img.height))));
    f.setBold(true);
    const QFontMetrics fm(f);
    const int pad = std::max(2, fm.height() / 4);
    int w = 0;
    for (const QString& l : lines) w = std::max(w, fm.horizontalAdvance(l));
    const int lineH = fm.height();
    const int bw = w + 2 * pad, bh = lineH * int(lines.size()) + 2 * pad;
    QImage qi(bw, bh, QImage::Format_RGBA8888_Premultiplied);
    qi.fill(QColor(0, 0, 0, 160));  // a dark box behind white text, readable on any picture
    {
        QPainter pa(&qi);
        pa.setRenderHint(QPainter::TextAntialiasing);
        pa.setFont(f);
        pa.setPen(Qt::white);
        const int corner = std::clamp(b.corner, 0, 5), col = corner % 3;
        for (int i = 0; i < lines.size(); ++i) {
            const int lw = fm.horizontalAdvance(lines[i]);
            const int x = col == 0 ? pad : col == 1 ? (bw - lw) / 2 : bw - pad - lw;
            pa.drawText(x, pad + i * lineH + fm.ascent(), lines[i]);
        }
    }
    const QPoint at = cornerPos(std::clamp(b.corner, 0, 5), bw, bh, img.width, img.height);
    blendPatch(img, qi, at.x(), at.y(), space);
}

Image renderMediaFrame(const Project& p, const MediaItem& m, double seconds, int w, int h) {
    Image out(std::max(1, w), std::max(1, h));
    out.fill(0, 0, 0, 1);
    if (m.kind == MediaKind::Sequence) {
        const Sequence* s = p.findSequence(m.sequenceId);
        if (!s) return out;
        RenderOptions o;
        o.scale = std::min(double(w) / s->width, double(h) / s->height);
        o.displaySpace = "rec709";
        Image img = renderProgramFrame(p, *s, FrameTime(std::floor(seconds * s->fpsValue() + 1e-6)), o);
        Geometry g;
        g.mw = img.width;
        g.mh = img.height;
        g.sx = g.sy = 1;
        Image placed = transformLayer(img, g, w, h, 1.0);
        blendOnto(out, placed, "normal", 1);
        return out;
    }
    if (!m.hasVideo && m.kind != MediaKind::Image) return out;
    double mw = m.width > 0 ? m.width : w, mh = m.height > 0 ? m.height : h;
    double fit = std::min(w / mw, h / mh);
    int dw = std::max(1, int(std::lround(mw * fit))), dh = std::max(1, int(std::lround(mh * fit)));
    Frame16Ptr f = MediaPool::instance().videoFrame(m.path, pictureMoment(m, m.path, std::max(0.0, seconds)), dw, dh);
    if (!f) return out;
    Image img = toImage(*f);
    // The source monitor shows SDR (by the frame's own adaptive HDR curves when it has them).
    const AdaptiveHdr* md = m.colorOverride.empty() ? adaptiveHdrAt(m, seconds) : nullptr;
    if (md && adaptiveConverts(*md, mediaColorSpace(m), rec709Space(), 100)) convertColorAdaptive(img, mediaColorSpace(m), *md, rec709Space(), 100);
    else convertColor(img, mediaColorSpace(m), rec709Space());
    Geometry g;
    g.mw = mw;
    g.mh = mh;
    g.sx = g.sy = fit;
    Image placed = transformLayer(img, g, w, h, 1.0);
    blendOnto(out, placed, "normal", 1);
    return out;
}

// ---------------------------------------------------------------------------
// Audio

namespace {

struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double z1[2] = {0, 0}, z2[2] = {0, 0};
    void set(double nb0, double nb1, double nb2, double a0, double na1, double na2) {
        b0 = nb0 / a0;
        b1 = nb1 / a0;
        b2 = nb2 / a0;
        a1 = na1 / a0;
        a2 = na2 / a0;
    }
    void peaking(double fs, double f0, double q, double db) {
        double A = std::pow(10.0, db / 40), w0 = 2 * M_PI * std::min(f0, fs * 0.49) / fs, al = std::sin(w0) / (2 * q);
        set(1 + al * A, -2 * std::cos(w0), 1 - al * A, 1 + al / A, -2 * std::cos(w0), 1 - al / A);
    }
    void lowShelf(double fs, double f0, double db) {
        double A = std::pow(10.0, db / 40), w0 = 2 * M_PI * std::min(f0, fs * 0.49) / fs, cs = std::cos(w0);
        double al = std::sin(w0) / 2 * std::sqrt(2.0), sa = 2 * std::sqrt(A) * al;
        set(A * ((A + 1) - (A - 1) * cs + sa), 2 * A * ((A - 1) - (A + 1) * cs), A * ((A + 1) - (A - 1) * cs - sa),
            (A + 1) + (A - 1) * cs + sa, -2 * ((A - 1) + (A + 1) * cs), (A + 1) + (A - 1) * cs - sa);
    }
    void highShelf(double fs, double f0, double db) {
        double A = std::pow(10.0, db / 40), w0 = 2 * M_PI * std::min(f0, fs * 0.49) / fs, cs = std::cos(w0);
        double al = std::sin(w0) / 2 * std::sqrt(2.0), sa = 2 * std::sqrt(A) * al;
        set(A * ((A + 1) + (A - 1) * cs + sa), -2 * A * ((A - 1) + (A + 1) * cs), A * ((A + 1) + (A - 1) * cs - sa),
            (A + 1) - (A - 1) * cs + sa, 2 * ((A - 1) - (A + 1) * cs), (A + 1) - (A - 1) * cs - sa);
    }
    void lowPass(double fs, double f0) {
        double w0 = 2 * M_PI * std::min(f0, fs * 0.49) / fs, cs = std::cos(w0), al = std::sin(w0) / (2 * 0.70710678);
        set((1 - cs) / 2, 1 - cs, (1 - cs) / 2, 1 + al, -2 * cs, 1 - al);
    }
    void highPass(double fs, double f0) {
        double w0 = 2 * M_PI * std::min(f0, fs * 0.49) / fs, cs = std::cos(w0), al = std::sin(w0) / (2 * 0.70710678);
        set((1 + cs) / 2, -(1 + cs), (1 + cs) / 2, 1 + al, -2 * cs, 1 - al);
    }
    float process(int ch, float x) {
        double y = b0 * x + z1[ch];
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return float(y);
    }
};

inline void panGains(double pan, float& l, float& r) {
    double a = (std::clamp(pan, -1.0, 1.0) + 1) * M_PI / 4;
    l = float(std::cos(a) * M_SQRT2);
    r = float(std::sin(a) * M_SQRT2);
}

inline float dbToLin(double db) { return db <= -96 ? 0.0f : float(std::pow(10.0, db / 20)); }

}  // namespace

namespace {

// What a Convolution Reverb's room is built from: the rate, its file (or none), its decays and pre-delay (to the
// 1/100 s and 1 ms), the right side's decays (as the left's when it has none of its own) and whether it is true stereo.
struct RoomKey {
    int rate = 0;
    std::string ir;
    std::array<long, kRoomBands + 1> shape{};
    std::array<long, kRoomBands> right{};
    int stereo = 0;
    bool operator==(const RoomKey&) const = default;
    bool operator<(const RoomKey& o) const {
        return std::tie(rate, ir, shape, right, stereo) < std::tie(o.rate, o.ir, o.shape, o.right, o.stereo);
    }
};
// Each side's response (left to left, right to right), and in true stereo the crossed ones (left to right, right to
// left).
struct RoomKernels {
    std::shared_ptr<const ConvolutionKernel> left, right, leftToRight, rightToLeft;
    int64_t taps = 0;  // the longest response's length
};

// A Convolution Reverb's room at `lt`: its key, and the left and right sides' shapes.
RoomKey roomKeyOf(const Effect& e, FrameTime lt, double sr, RoomShape& room, RoomShape& right) {
    RoomKey key;
    key.rate = int(sr);
    if (auto it = e.strings.find("ir"); it != e.strings.end()) key.ir = it->second;
    for (int b = 0; b < kRoomBands; ++b) {
        room.rt60[size_t(b)] = std::clamp(e.p(kRoomDecayParams[b], lt, room.rt60[size_t(b)]), 0.1, 10.0);
        key.shape[size_t(b)] = std::lround(room.rt60[size_t(b)] * 100);
    }
    room.predelayMs = std::clamp(e.p("predelay_ms", lt, 12), 0.0, 200.0);
    key.shape[kRoomBands] = std::lround(room.predelayMs);
    right = room;
    for (int b = 0; b < kRoomBands; ++b) {
        right.rt60[size_t(b)] = std::clamp(e.p(kRoomRightDecayParams[b], lt, room.rt60[size_t(b)]), 0.1, 10.0);
        key.right[size_t(b)] = std::lround(right.rt60[size_t(b)] * 100);
    }
    key.stereo = e.p("stereo", lt, 0) > 0.5 ? 1 : 0;
    return key;
}

std::shared_ptr<const RoomKernels> buildRoomKernels(const RoomKey& key, const RoomShape& room, const RoomShape& right) {
    auto k = std::make_shared<RoomKernels>();
    const size_t pre = size_t(room.predelayMs * 1e-3 * key.rate);
    if (key.stereo == 1) {
        StereoResponse r;
        if (!key.ir.empty() && loadStereoResponse(key.ir, key.rate, r)) {
            for (std::vector<float>* v : {&r.ll, &r.lr, &r.rl, &r.rr}) v->insert(v->begin(), pre, 0.0f);
        } else {
            r = roomResponse(key.rate, room, right);
        }
        k->left = makeConvolutionKernel(r.ll), k->right = makeConvolutionKernel(r.rr);
        k->leftToRight = makeConvolutionKernel(r.lr), k->rightToLeft = makeConvolutionKernel(r.rl);
        k->taps = int64_t(std::max({r.ll.size(), r.lr.size(), r.rl.size(), r.rr.size()}));
        return k;
    }
    std::vector<float> l, r;
    if (!key.ir.empty() && loadImpulseResponse(key.ir, key.rate, l, r)) {
        l.insert(l.begin(), pre, 0.0f), r.insert(r.begin(), pre, 0.0f);
    } else {  // (a made room stands in for a file that cannot be read)
        l = roomImpulse(key.rate, room, 1), r = roomImpulse(key.rate, right, 2);
    }
    k->left = makeConvolutionKernel(l), k->right = makeConvolutionKernel(r);
    k->taps = int64_t(std::max(l.size(), r.size()));
    return k;
}

// Rooms built, shared by every mixer and kept for the latest few. Playback (`wait` false) gets null until a room is
// built in the background, so a new room never holds up the sound; exports wait for it.
std::shared_ptr<const RoomKernels> roomKernels(const RoomKey& key, const RoomShape& room, const RoomShape& right, bool wait,
                                               bool build = true) {
    struct Cache {
        std::mutex mutex;
        std::map<RoomKey, std::shared_ptr<const RoomKernels>> ready;
        std::deque<RoomKey> order;
        std::set<RoomKey> building;
    };
    static Cache* cache = new Cache;  // (never destroyed: builds may finish while the program exits)
    auto keep = [](const RoomKey& k, std::shared_ptr<const RoomKernels> v) {
        std::lock_guard lock(cache->mutex);
        cache->building.erase(k);
        if (cache->ready.emplace(k, std::move(v)).second) cache->order.push_back(k);
        while (cache->order.size() > 8) {
            cache->ready.erase(cache->order.front());
            cache->order.pop_front();
        }
    };
    {
        std::lock_guard lock(cache->mutex);
        if (auto it = cache->ready.find(key); it != cache->ready.end()) return it->second;
        if (!build) return nullptr;
        if (!wait) {
            if (cache->building.insert(key).second)
                std::thread([key, room, right, keep] { keep(key, buildRoomKernels(key, room, right)); }).detach();
            return nullptr;
        }
    }
    auto built = buildRoomKernels(key, room, right);
    keep(key, built);
    return built;
}

// How long a clip's sound rings on past its end, in samples: as long as the longest response of its Convolution Reverbs
// set to ring on (and a block over, for the response's last partition), 0 for none. A room not built yet counts as
// long as it can be (a file's 10 s, or a made room's length).
int64_t clipTailSamples(const Clip& c, double sr) {
    int64_t tail = 0;
    for (const Effect& e : c.effects) {
        if (!e.enabled || e.type != "convolution_reverb" || e.p("tail", 0, 0) < 0.5) continue;
        RoomShape room, right;
        const RoomKey key = roomKeyOf(e, std::max<FrameTime>(0, c.duration - 1), sr, room, right);
        int64_t taps = 0;
        if (auto k = roomKernels(key, room, right, false, false)) {
            taps = k->taps;
        } else {
            double longest = 0.05;
            for (const RoomShape* side : {&room, &right})
                for (double t : side->rt60) longest = std::max(longest, t);
            taps = int64_t((room.predelayMs * 1e-3 + (key.ir.empty() ? std::min(10.0, 1.2 * longest) : 10.0)) * sr);
        }
        tail = std::max(tail, taps + 512);
    }
    return tail;
}

}  // namespace

struct AudioMixer::State {
    Biquad bq[3];
    fx::ParametricEq eq;
    std::string eqShape;  // its param names and soloed band, as last set
    fx::DeEsser deesser;
    fx::NoiseGate gate;
    fx::Reverb reverb;
    fx::DeHum dehum;
    fx::MultibandCompressor multiband;
    fx::ModDelay modDelay;
    fx::Phaser phaser;
    fx::Tremolo tremolo;
    fx::Saturator saturator;
    fx::StereoWidth width;
    std::vector<double> lastParams, params;  // (params: this block's, kept for its room)
    std::vector<fx::EqBand> eqBands;          // (likewise: the EQ's bands as last set)
    // Dynamics' detector: the sidechain (or the signal) through an optional high-pass.
    Biquad keyHp;
    double keyHz = -1;
    std::vector<float> keyBuf;
    double env = 0;
    double gain = 1;
    std::vector<float> delay;
    size_t pos = 0;
    // "plugin" effects: the running plugin, kept across seeks.
    std::unique_ptr<plugins::Instance> plugin;
    double pluginRate = 0;
    bool pluginFailed = false;
    std::string pluginState;  // the effect's saved state the plugin last loaded
    std::vector<float> planar, keyPlanar;
    // Convolution Reverb: each side's room (and in true stereo the crossed paths), and what it was built from (kept
    // across seeks, as rooms take a while).
    Convolver roomL, roomR, roomLR, roomRL;
    RoomKey roomKey;
    std::vector<float> roomOut, roomCross;
    // Upmix: the upmixer (where the sound stays stereo, `delay` holds its latency instead).
    std::unique_ptr<Upmixer> upmix;
};

namespace {
constexpr int kPluginBlock = 4096;
}

namespace {
// Runs a third-party plugin over an interleaved stereo block.
}  // namespace

// Loads the effect's plugin (tried once) and keeps it activated at `sr`; true if it was just loaded.
bool AudioMixer::ensurePlugin(State& st, const Effect& e, double sr) {
    if (st.plugin && st.pluginRate != sr) {
        st.pluginRate = sr;
        if (!st.plugin->activate(sr, kPluginBlock)) st.plugin.reset();
    }
    if (st.plugin || st.pluginFailed) return false;
    // A missing or broken plugin leaves the audio unprocessed.
    st.pluginFailed = true;
    if (auto d = plugins::Registry::instance().find(e.s("plugin_id")))
        if (auto inst = plugins::instantiate(*d))
            if (inst->activate(sr, kPluginBlock)) {
                const std::string state = plugins::decodeState(e.s("state"));
                if (!state.empty()) inst->loadState(state);
                st.pluginState = e.s("state");
                st.plugin = std::move(inst);
                st.pluginRate = sr;
                st.pluginFailed = false;
                return true;
            }
    return false;
}

namespace {
// `key` (interleaved stereo, or null) goes to the plugin's key input, if it has one.
void processPlugin(AudioMixer::State& st, const Effect& e, double sr, FrameTime lt, bool paramsChanged, float* buf,
                   int frames, const float* key) {
    if (st.plugin && st.pluginRate != sr) {
        st.pluginRate = sr;
        if (!st.plugin->activate(sr, kPluginBlock)) st.plugin.reset();
    }
    if (AudioMixer::ensurePlugin(st, e, sr)) paramsChanged = true;
    if (!st.plugin) return;
    // Settings changed in the plugin's editor arrive as a new saved state.
    if (e.s("state") != st.pluginState) {
        st.pluginState = e.s("state");
        const std::string state = plugins::decodeState(st.pluginState);
        if (!state.empty()) st.plugin->loadState(state);
        paramsChanged = true;
    }
    if (paramsChanged)
        for (const auto& [key, param] : e.params)
            if (key.rfind("param.", 0) == 0)
                st.plugin->setParameter(uint32_t(std::strtoul(key.c_str() + 6, nullptr, 10)), param.at(lt));
    st.planar.resize(size_t(frames) * 2);
    float* ch[2] = {st.planar.data(), st.planar.data() + frames};
    for (int i = 0; i < frames; ++i) {
        ch[0][i] = buf[size_t(i) * 2];
        ch[1][i] = buf[size_t(i) * 2 + 1];
    }
    const bool keyed = st.plugin->hasSidechain();
    const float* k[2] = {nullptr, nullptr};  // (lives until process() is done with it)
    if (keyed) st.plugin->enableSidechain(key != nullptr);
    if (keyed && key) {
        st.keyPlanar.resize(size_t(frames) * 2);
        k[0] = st.keyPlanar.data();
        k[1] = st.keyPlanar.data() + frames;
        for (int i = 0; i < frames; ++i) {
            st.keyPlanar[size_t(i)] = key[size_t(i) * 2];
            st.keyPlanar[size_t(frames + i)] = key[size_t(i) * 2 + 1];
        }
        st.plugin->setSidechain(k, 2);
    } else if (keyed) {
        st.plugin->setSidechain(nullptr, 0);  // no key chosen: it hears silence there
    }
    st.plugin->process(ch, 2, frames);
    clearWideRegisters();  // (another maker's code)
    if (keyed) st.plugin->setSidechain(nullptr, 0);
    for (int i = 0; i < frames; ++i) {
        buf[size_t(i) * 2] = ch[0][i];
        buf[size_t(i) * 2 + 1] = ch[1][i];
    }
}
}  // namespace

AudioMixer::AudioMixer() = default;
AudioMixer::~AudioMixer() = default;

void AudioMixer::reset() {
    std::lock_guard lock(m_);
    resetLocked();
}

const float* AudioMixer::keySignal(Id trackId, int frames, int64_t keyAt) {
    if (!key_.seq || !key_.p) return nullptr;
    const Track* t = nullptr;
    for (const Track& tr : key_.seq->audioTracks)
        if (tr.id == trackId) t = &tr;
    if (!t) return nullptr;
    auto& slot = keyBufs_[{trackId, keyAt}];
    if (slot.block == keyBlock_ && slot.samples.size() == size_t(frames) * 2) return slot.samples.data();
    if (!keyMixer_) {
        keyMixer_ = std::make_unique<AudioMixer>();
        keyMixer_->setNonBlocking(nonBlocking_);
        keyMixer_->setOfflineProxies(offlineProxies_);
    }
    slot.block = keyBlock_;
    slot.samples.assign(size_t(frames) * 2, 0.0f);
    const int64_t at = keyAt + (t->effects.empty() ? 0 : keyMixer_->chainLatency(t->effects, t->id, key_.sr));
    keyMixer_->mixTrackClips(*key_.p, *key_.seq, *t, at, frames, key_.sr, key_.depth, slot.samples.data());
    if (!t->effects.empty())
        keyMixer_->processChain(t->effects, t->id, FrameTime(double(at) * key_.seq->fpsValue() / key_.sr), key_.sr,
                                slot.samples.data(), frames);
    return slot.samples.data();
}

AmbisonicBinaural& AudioMixer::binauralFor(Binaural& slot, int order, double sr) {
    // Made again when the order or the rate changes, and in playback when the head chosen does (or a measured set
    // finishes loading). An offline mix (an export) keeps the head it started with, so a file never changes head
    // part way through.
    const uint64_t generation = binauralHrtfGeneration();
    if (slot.renderer && slot.renderer->order() == order && slot.renderer->sampleRate() == sr) {
        if (slot.generation == generation || !nonBlocking_) return *slot.renderer;
        slot.generation = generation;
        if (binauralHrirs(sr, false) == slot.hrirs) return *slot.renderer;  // (another rate's set came in)
    }
    slot.hrirs = binauralHrirs(sr, !nonBlocking_);
    slot.renderer = std::make_unique<AmbisonicBinaural>(order, sr, slot.hrirs);
    slot.generation = generation;
    return *slot.renderer;
}

void AudioMixer::resetLocked() {
    nextStart_ = -1;
    keyBufs_.clear();
    binaural_.clear();
    if (monitor_.renderer) monitor_.renderer->reset();
    if (keyMixer_) keyMixer_->reset();
    // Plugins are expensive to load: keep them, clearing only their audio state.
    // So are rooms: kept, their sound cleared.
    for (auto it = states_.begin(); it != states_.end();) {
        if (auto plugin = std::move(it->second->plugin)) {
            plugin->reset();
            const double rate = it->second->pluginRate;
            std::string state = std::move(it->second->pluginState);
            *it->second = State{};
            it->second->plugin = std::move(plugin);
            it->second->pluginRate = rate;
            it->second->pluginState = std::move(state);
            ++it;
        } else if (!it->second->roomL.empty()) {
            Convolver l = std::move(it->second->roomL), r = std::move(it->second->roomR);
            Convolver lr = std::move(it->second->roomLR), rl = std::move(it->second->roomRL);
            RoomKey key = std::move(it->second->roomKey);
            l.reset(), r.reset(), lr.reset(), rl.reset();
            *it->second = State{};
            it->second->roomL = std::move(l), it->second->roomR = std::move(r), it->second->roomKey = std::move(key);
            it->second->roomLR = std::move(lr), it->second->roomRL = std::move(rl);
            ++it;
        } else {
            it = states_.erase(it);
        }
    }
}

void AudioMixer::processChain(const std::vector<Effect>& chain, Id owner, FrameTime lt, double sr, float* buf, int frames) {
    const fx::DenormalsOff denormals;  // (filters ringing down in silence would otherwise run on subnormal numbers)
    // Where the signal reaching the next effect comes from: the chain's input, less the latency of the plugins passed.
    int64_t keyAt = key_.at;
    // What a compressor or gate listens to: its sidechain track (not its own) or the signal, high-passed when asked.
    auto detector = [&](const Effect& e, State& st) -> const float* {
        const float* src = buf;
        const std::string key = e.s("sidechain");
        if (!key.empty()) {
            const Id id = Id(std::strtoll(key.c_str(), nullptr, 10));
            if (id && id != owner)
                if (const float* k = keySignal(id, frames, keyAt)) src = k;
        }
        const double hz = e.p("key_hpf_hz", lt, 0);
        if (hz < 1) return src == buf ? nullptr : src;
        if (hz != st.keyHz) {
            st.keyHp.highPass(sr, hz);
            st.keyHz = hz;
        }
        st.keyBuf.assign(src, src + size_t(frames) * 2);
        for (int i = 0; i < frames; ++i)
            for (int ch = 0; ch < 2; ++ch) st.keyBuf[size_t(i) * 2 + ch] = st.keyHp.process(ch, st.keyBuf[size_t(i) * 2 + ch]);
        return st.keyBuf.data();
    };
    // This block's gains for a dynamics effect (`per` a sample): where to note them (recording), or the ones to use
    // (replaying; null when the recording has none, so it listens for itself).
    // (`count`: so many in all this block, in place of `per` a sample)
    auto tapeFor = [&](const Effect& e, int per, size_t count = 0) -> float* {
        if (!tape_) return nullptr;
        const GainTape::Key key{tapeScope_, owner, e.id};
        std::vector<float>& g = tape_->gains[key];
        const size_t want = count ? count : size_t(frames) * size_t(per);
        if (!replayTape_) {
            g.resize(g.size() + want);
            return g.data() + g.size() - want;
        }
        size_t& at = tape_->read[key];
        if (at + want > g.size()) return nullptr;
        at += want;
        return g.data() + at - want;
    };
    for (const Effect& e : chain) {
        if (!e.enabled || isSourceAudioEffect(e.type)) continue;
        auto& st = states_[{owner, e.id}];
        if (!st) st = std::make_unique<State>();
        // (nothing allocated each block once the effect has played: the vectors keep their room)
        std::vector<double>& params = st->params;
        params.clear();
        for (const auto& [k, v] : e.params) params.push_back(v.at(lt));
        bool changed = params != st->lastParams;
        std::swap(st->params, st->lastParams);
        if (e.type == "upmix") {
            // Here the sound stays stereo (a clip, a bus, a stereo mix): only the upmix's latency, so it stays in line.
            if (e.id == skipUpmix_) continue;
            if (st->delay.size() != size_t(Upmixer::kLatency) * 2) {
                st->delay.assign(size_t(Upmixer::kLatency) * 2, 0.0f);
                st->pos = 0;
            }
            for (int i = 0; i < frames * 2; ++i) {
                std::swap(buf[i], st->delay[st->pos]);
                if (++st->pos == st->delay.size()) st->pos = 0;
            }
        } else if (e.type == "eq3") {
            if (changed) {
                st->bq[0].lowShelf(sr, e.p("low_hz", lt, 200), e.p("low_db", lt));
                st->bq[1].peaking(sr, e.p("mid_hz", lt, 1000), std::max(0.1, e.p("mid_q", lt, 0.9)), e.p("mid_db", lt));
                st->bq[2].highShelf(sr, e.p("high_hz", lt, 5000), e.p("high_db", lt));
            }
            for (int i = 0; i < frames; ++i)
                for (int ch = 0; ch < 2; ++ch) {
                    float v = buf[size_t(i) * 2 + ch];
                    for (auto& bq : st->bq) v = bq.process(ch, v);
                    buf[size_t(i) * 2 + ch] = v;
                }
        } else if (e.type == "highpass" || e.type == "lowpass") {
            if (changed) {
                if (e.type == "highpass") st->bq[0].highPass(sr, e.p("hz", lt, 80));
                else st->bq[0].lowPass(sr, e.p("hz", lt, 12000));
            }
            for (int i = 0; i < frames; ++i)
                for (int ch = 0; ch < 2; ++ch)
                    buf[size_t(i) * 2 + ch] = st->bq[0].process(ch, buf[size_t(i) * 2 + ch]);
        } else if (e.type == "compressor") {
            double thr = e.p("threshold_db", lt, -18), ratio = std::max(1.0, e.p("ratio", lt, 4));
            double att = std::exp(-1.0 / (std::max(0.1, e.p("attack_ms", lt, 10)) * sr / 1000));
            double rel = std::exp(-1.0 / (std::max(1.0, e.p("release_ms", lt, 120)) * sr / 1000));
            double makeup = e.p("makeup_db", lt);
            float* tape = tapeFor(e, 1);
            if (tape && replayTape_) {
                for (int i = 0; i < frames; ++i) buf[size_t(i) * 2] *= tape[i], buf[size_t(i) * 2 + 1] *= tape[i];
                continue;
            }
            const float* key = detector(e, *st);
            for (int i = 0; i < frames; ++i) {
                float* d = &buf[size_t(i) * 2];
                const float* k = key ? key + size_t(i) * 2 : d;
                double lvl = std::max(std::fabs(k[0]), std::fabs(k[1]));
                st->env = lvl > st->env ? att * st->env + (1 - att) * lvl : rel * st->env + (1 - rel) * lvl;
                double envDb = 20 * std::log10(st->env + 1e-9);
                double over = envDb - thr;
                double gr = over > 0 ? over * (1 - 1 / ratio) : 0;
                float g = dbToLin(makeup - gr);
                d[0] *= g;
                d[1] *= g;
                if (tape) tape[i] = g;
            }
        } else if (e.type == "limiter") {
            float ceil = dbToLin(e.p("ceiling_db", lt, -1));
            double rel = std::exp(-1.0 / (std::max(1.0, e.p("release_ms", lt, 60)) * sr / 1000));
            // (Each channel's own gain on the tape, the clipping at the ceiling included.)
            float* tape = tapeFor(e, 2);
            if (tape && replayTape_) {
                for (size_t i = 0; i < size_t(frames) * 2; ++i) buf[i] *= tape[i];
                continue;
            }
            for (int i = 0; i < frames; ++i) {
                float* d = &buf[size_t(i) * 2];
                double pk = std::max(std::fabs(d[0]), std::fabs(d[1]));
                double target = pk > ceil ? ceil / pk : 1.0;
                st->gain = target < st->gain ? target : rel * st->gain + (1 - rel) * target;
                for (int ch = 0; ch < 2; ++ch) {
                    const float in = d[ch];
                    d[ch] = std::clamp(float(in * st->gain), -ceil, ceil);
                    if (tape) tape[size_t(i) * 2 + ch] = in != 0 ? d[ch] / in : float(st->gain);
                }
            }
        } else if (e.type == "parametric_eq") {
            // (a band soloed or let go is a change, and so is one added or removed with the values as they were)
            std::string shape = e.s("audition") + '#' + std::to_string(e.params.size());
            if (changed || shape != st->eqShape) {
                int solo = -1;
                fx::eqBandsOf(e, lt, st->eqBands, &solo);
                st->eq.set(sr, st->eqBands, e.p("output_db", lt, 0), solo);
                st->eqShape = std::move(shape);
            }
            // Dynamic bands: listening to the sidechain's track when it has one, their gains on the tape.
            const int dynamicGains = st->eq.dynamicGainCount(frames);
            float* tape = dynamicGains > 0 ? tapeFor(e, 0, size_t(dynamicGains)) : nullptr;
            const float* key = dynamicGains > 0 && !e.s("sidechain").empty() && !(tape && replayTape_) ? detector(e, *st) : nullptr;
            st->eq.process(buf, frames, key, tape, replayTape_);
        } else if (e.type == "deesser") {
            float* tape = tapeFor(e, 1);
            st->deesser.process(buf, frames, sr, e.p("hz", lt, 6000), e.p("threshold_db", lt, -30), e.p("reduction_db", lt, 10), tape,
                                replayTape_);
        } else if (e.type == "gate") {
            float* tape = tapeFor(e, 1);
            st->gate.process(buf, frames, sr, e.p("threshold_db", lt, -45), e.p("range_db", lt, -40), e.p("attack_ms", lt, 1),
                             e.p("hold_ms", lt, 50), e.p("release_ms", lt, 150), tape && replayTape_ ? nullptr : detector(e, *st), tape,
                             replayTape_);
        } else if (e.type == "reverb") {
            st->reverb.process(buf, frames, sr, e.p("size", lt, 50) / 100, e.p("damping", lt, 50) / 100, e.p("width", lt, 100) / 100,
                               e.p("mix", lt, 25) / 100);
        } else if (e.type == "convolution_reverb") {
            RoomShape room, right;
            const RoomKey key = roomKeyOf(e, lt, sr, room, right);
            if (!(key == st->roomKey) || st->roomL.empty()) {
                if (auto k = roomKernels(key, room, right, !nonBlocking_)) {
                    st->roomL.setKernel(k->left), st->roomR.setKernel(k->right);
                    if (k->leftToRight) st->roomLR.setKernel(k->leftToRight), st->roomRL.setKernel(k->rightToLeft);
                    st->roomKey = key;
                }
            }
            const double wetDb = e.p("wet_db", lt, -12);
            const float wet = dbToLin(wetDb), dry = dbToLin(e.p("dry_db", lt, 0));
            if (st->roomL.empty() || !(key == st->roomKey)) {  // (the room is being built: the direct sound meanwhile)
                for (size_t i = 0; i < size_t(frames) * 2; ++i) buf[i] *= dry;
            } else {
                st->roomOut.resize(size_t(frames) * 2);
                st->roomL.process(buf, st->roomOut.data(), frames, 2);
                st->roomR.process(buf + 1, st->roomOut.data() + 1, frames, 2);
                if (key.stereo == 1 && !st->roomLR.empty()) {
                    // True stereo: each input reaches the other side too, through its own response.
                    st->roomCross.resize(size_t(frames) * 2);
                    st->roomRL.process(buf + 1, st->roomCross.data(), frames, 2);
                    st->roomLR.process(buf, st->roomCross.data() + 1, frames, 2);
                    for (size_t i = 0; i < size_t(frames) * 2; ++i) st->roomOut[i] += st->roomCross[i];
                }
                // (the right side at its own level when it has one)
                const float wetRight = e.params.count("wet_r_db") ? dbToLin(e.p("wet_r_db", lt, wetDb)) : wet;
                for (size_t i = 0; i < size_t(frames) * 2; ++i) buf[i] = buf[i] * dry + st->roomOut[i] * (i % 2 ? wetRight : wet);
            }
        } else if (e.type == "multiband") {
            fx::BandSettings b[3];
            const char* names[3] = {"low", "mid", "high"};
            const double ratios[3] = {3, 2.5, 3};
            for (int k = 0; k < 3; ++k) {
                const std::string n(names[k]);
                b[k] = {e.p(n + "_threshold_db", lt, -24), e.p(n + "_ratio", lt, ratios[k]), e.p(n + "_gain_db", lt, 0)};
            }
            float* tape = tapeFor(e, 3);
            st->multiband.process(buf, frames, sr, e.p("low_hz", lt, 200), e.p("high_hz", lt, 2500), b, e.p("attack_ms", lt, 10),
                                  e.p("release_ms", lt, 150), e.p("output_db", lt, 0), tape, replayTape_);
        } else if (e.type == "dehum") {
            st->dehum.process(buf, frames, sr, e.p("mains", lt, 0) > 0.5 ? 60 : 50, int(std::lround(e.p("harmonics", lt, 6))),
                              e.p("reduction_db", lt, 30), e.p("width_hz", lt, 2));
        } else if (e.type == "chorus" || e.type == "flanger") {
            const bool chorus = e.type == "chorus";
            st->modDelay.process(buf, frames, sr, e.p("delay_ms", lt, chorus ? 15 : 1), e.p("depth_ms", lt, chorus ? 3 : 2),
                                 e.p("rate", lt, chorus ? 0.8 : 0.25), chorus ? 0.0 : e.p("feedback", lt, 50) / 100,
                                 e.p("spread", lt, chorus ? 100 : 50) / 100, e.p("mix", lt, 50) / 100);
        } else if (e.type == "phaser") {
            static const int kStages[4] = {4, 6, 8, 12};
            st->phaser.process(buf, frames, sr, kStages[std::clamp(int(std::lround(e.p("stages", lt, 0))), 0, 3)], e.p("low_hz", lt, 300),
                               e.p("high_hz", lt, 3000), e.p("rate", lt, 0.4), e.p("feedback", lt, 30) / 100, e.p("spread", lt, 50) / 100,
                               e.p("mix", lt, 50) / 100);
        } else if (e.type == "tremolo") {
            st->tremolo.process(buf, frames, sr, e.p("rate", lt, 5), e.p("depth", lt, 50) / 100, int(std::lround(e.p("shape", lt, 0))),
                                e.p("mode", lt, 0) > 0.5);
        } else if (e.type == "saturation") {
            st->saturator.process(buf, frames, sr, int(std::lround(e.p("type", lt, 0))), e.p("drive_db", lt, 6), e.p("tone", lt, 0) / 100,
                                  e.p("mix", lt, 100) / 100, e.p("output_db", lt, 0));
        } else if (e.type == "stereo_width") {
            st->width.process(buf, frames, sr, e.p("width", lt, 100) / 100, e.p("bass_mono_hz", lt, 0));
        } else if (e.type == "channels") {
            fx::channelTools(buf, frames, wholeInt(e.p("mode", lt, 0)), e.p("invert_l", lt) > 0.5, e.p("invert_r", lt) > 0.5);
        } else if (e.type == "plugin" && delayOnly_.count(e.id)) {
            ensurePlugin(*st, e, sr);
            const int lat = st->plugin ? std::max(0, st->plugin->latencySamples()) : 0;
            if (lat > 0) {
                if (st->delay.size() != size_t(lat) * 2) {
                    st->delay.assign(size_t(lat) * 2, 0.0f);
                    st->pos = 0;
                }
                for (int i = 0; i < frames * 2; ++i) {
                    std::swap(buf[i], st->delay[st->pos]);
                    if (++st->pos == st->delay.size()) st->pos = 0;
                }
            }
            keyAt -= lat;
        } else if (e.type == "plugin") {
            // Its key input hears its sidechain track (not its own), as the compressor's detector does.
            const float* key = nullptr;
            if (const std::string k = e.s("sidechain"); !k.empty())
                if (const Id id = Id(std::strtoll(k.c_str(), nullptr, 10)); id && id != owner) key = keySignal(id, frames, keyAt);
            processPlugin(*st, e, sr, lt, changed, buf, frames, key);
            if (st->plugin) keyAt -= std::max(0, st->plugin->latencySamples());
        } else if (e.type == "delay") {
            size_t del = size_t(std::max(1.0, e.p("time_ms", lt, 300) * sr / 1000));
            float fb = float(std::clamp(e.p("feedback", lt, 0.35), 0.0, 0.95));
            float mix = float(e.p("mix", lt, 30) / 100.0);
            size_t N = size_t(sr * 2.1);
            if (st->delay.size() != N * 2) st->delay.assign(N * 2, 0.0f);
            del = std::min(del, N - 1);
            for (int i = 0; i < frames; ++i) {
                size_t r = (st->pos + N - del) % N;
                for (int ch = 0; ch < 2; ++ch) {
                    float x = buf[size_t(i) * 2 + ch];
                    float delayed = st->delay[r * 2 + size_t(ch)];
                    st->delay[st->pos * 2 + size_t(ch)] = x + delayed * fb;
                    buf[size_t(i) * 2 + ch] = x + delayed * mix;
                }
                st->pos = (st->pos + 1) % N;
            }
        }
    }
}

void AudioMixer::mix(const Project& p, const Sequence& seq, int64_t start, int frames, float* out,
                     std::vector<MeterLevels>* trackLevels) {
    ExpressionScope expressions(&p, &seq);  // (core/Expression.h)
    // Plug-ins in host processes: in playback a block one cannot give back in time is bypassed; offline it is waited for.
    plugins::RenderModeScope pluginTiming(nonBlocking_);
    const int n = layoutChannels(seq.audioLayout);
    if (n == 2) {
        std::lock_guard lock(m_);
        if (start != nextStart_) {
            // Not where the last block ended (a seek, or the first block): start the
            // effects afresh, and fill plugin pipelines with the audio just before
            // `start` so delay-compensated output is right from the first sample.
            resetLocked();
            if (const int pre = maxLatency(seq, seq.sampleRate); pre > 0) {
                std::vector<float> scratch(size_t(pre) * 2);
                TapeOff off(tape_);
                mixInto(p, seq, start - pre, pre, scratch.data(), nullptr, 0);
            }
        }
        nextStart_ = start + frames;
        startTape();
        const LiveScope live(liveNow_);
        mixInto(p, seq, start, frames, out, trackLevels, 0);
        return;
    }
    // A surround mix, folded down to stereo for listening.
    std::vector<float> full(size_t(frames) * size_t(n));
    {
        std::lock_guard lock(m_);
        if (start != nextStart_) {
            resetLocked();
            if (const int pre = maxLatency(seq, seq.sampleRate); pre > 0) {
                std::vector<float> scratch(size_t(pre) * size_t(n));
                TapeOff off(tape_);
                mixInto(p, seq, start - pre, pre, scratch.data(), nullptr, 0, 0, -1, n);
            }
        }
        nextStart_ = start + frames;
        startTape();
        const LiveScope live(liveNow_);
        mixInto(p, seq, start, frames, full.data(), trackLevels, 0, 0, -1, n);
        // An ambisonic mix heard binaurally (the decoder keeps its state from block to block).
        if (ambisonicLayout(seq.audioLayout) && ambisonicBinaural_) {
            binauralFor(monitor_, ambisonicOrder(seq.audioLayout), seq.sampleRate).process(full.data(), frames, out);
            return;
        }
    }
    downmixToStereo(seq.audioLayout, full.data(), frames, out, seq.downmixCentreDb, seq.downmixSurroundDb);
}

void AudioMixer::mixLayout(const Project& p, const Sequence& seq, int64_t start, int frames, float* out,
                           std::vector<MeterLevels>* trackLevels) {
    ExpressionScope expressions(&p, &seq);  // (core/Expression.h)
    plugins::RenderModeScope pluginTiming(nonBlocking_);
    const int n = layoutChannels(seq.audioLayout);
    std::lock_guard lock(m_);
    if (start != nextStart_) {
        resetLocked();
        if (const int pre = maxLatency(seq, seq.sampleRate); pre > 0) {
            std::vector<float> scratch(size_t(pre) * size_t(n));
            TapeOff off(tape_);
            mixInto(p, seq, start - pre, pre, scratch.data(), nullptr, 0, 0, -1, n);
        }
    }
    nextStart_ = start + frames;
    startTape();
    const LiveScope live(liveNow_);
    mixInto(p, seq, start, frames, out, trackLevels, 0, 0, -1, n);
}

void AudioMixer::mixLive(const Project& p, const Sequence& seq, int64_t at, int frames, float* out, bool layout) {
    ExpressionScope expressions(&p, &seq);  // (core/Expression.h)
    plugins::RenderModeScope pluginTiming(nonBlocking_);
    const int n = layoutChannels(seq.audioLayout);
    std::vector<float> full;
    {
        std::lock_guard lock(m_);
        // (not a stretch of the programme: its next block starts the effects afresh, as after any stop)
        nextStart_ = -1;
        const LiveScope live(liveNow_), only(liveOnly_);
        TapeOff off(tape_);
        if (n == 2) {
            mixInto(p, seq, at, frames, out, nullptr, 0);
            return;
        }
        if (layout) {
            mixInto(p, seq, at, frames, out, nullptr, 0, 0, -1, n);
            return;
        }
        full.assign(size_t(frames) * size_t(n), 0.0f);
        mixInto(p, seq, at, frames, full.data(), nullptr, 0, 0, -1, n);
        if (ambisonicLayout(seq.audioLayout) && ambisonicBinaural_) {
            binauralFor(monitor_, ambisonicOrder(seq.audioLayout), seq.sampleRate).process(full.data(), frames, out);
            return;
        }
    }
    downmixToStereo(seq.audioLayout, full.data(), frames, out, seq.downmixCentreDb, seq.downmixSurroundDb);
}

bool AudioMixer::mixTrackClips(const Project& p, const Sequence& seq, const Track& track, int64_t start, int frames,
                               double sr, int depth, float* trackBuf, float* trackField, int64_t fieldStart, int fieldChannels,
                               float* dialogueBuf) {
    const double fps = seq.fpsValue();
    const int64_t end = start + frames;
    std::vector<float> clipBuf(size_t(frames) * 2);
    std::vector<float> field;  // an ambisonic clip's turned field (or its speakers), kept for a surround mix
    bool any = false;
    for (const Clip& c : track.clips) {
        if (!c.enabled || edit::roleMuted(seq, c.role)) continue;
        int64_t cs = int64_t(std::llround(c.start * sr / fps)), ce = int64_t(std::llround(c.end() * sr / fps));
        // Transitions extend the playable range and add fades; sound placed between frames starts and ends inside its
        // first and last frame.
        int64_t ps = int64_t(std::llround((double(c.start) + c.head) * sr / fps)), pe = int64_t(std::llround((double(c.end()) - c.tail) * sr / fps));
        int64_t fiS = 0, fiE = 0, foS = 0, foE = 0;
        bool equalPowerIn = true, equalPowerOut = true;
        for (const auto& tr : track.transitions) {
            FrameTime a, b;
            if (!edit::transitionRange(track, tr, a, b)) continue;
            int64_t as = int64_t(std::llround(a * sr / fps)), bs = int64_t(std::llround(b * sr / fps));
            // A comp's join (core/TakeLanes.h): a crossfade of so many seconds, centred on the edit point, to the sample.
            if (const double secs = tr.params.p("seconds", 0, 0); secs > 0 && tr.clipA && tr.clipB) {
                as = int64_t(std::llround(double(a + tr.duration / 2) * sr / fps - secs * sr / 2));
                bs = as + std::max<int64_t>(1, int64_t(std::llround(secs * sr)));
            }
            if (tr.clipB == c.id) {
                ps = std::min(ps, as);
                fiS = as;
                fiE = bs;
                equalPowerIn = tr.type != "crossfade_linear";
            }
            if (tr.clipA == c.id) {
                pe = std::max(pe, bs);
                foS = as;
                foE = bs;
                equalPowerOut = tr.type != "crossfade_linear";
            }
        }
        // A chain with latency is fed its source that many samples ahead, so its
        // output lines up with the picture; it starts that much before the clip.
        const int64_t lat = chainLatency(c.effects, c.id, sr);
        const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
        if (!m) continue;
        // A room set to ring on past the clip's end: its chain runs on (on silence) after the clip, and is heard there.
        const int64_t ringing = clipTailSamples(c, sr);
        if (pe + ringing <= start || ps - lat >= end) {
            // A kept field is read where the master is fed from, behind the track's window by the track's and bus's
            // plugin latency: skipped only when it misses that window too.
            const Sequence* inner = m->kind == MediaKind::Sequence ? p.findSequence(m->sequenceId) : nullptr;
            const bool kept = trackField && (inner ? ambisonicLayout(inner->audioLayout)
                                                   : m->ambisonic > 0 && c.channels.empty() && m->channels >= kFoaChannels);
            if (!kept || pe <= fieldStart || ps >= fieldStart + frames) continue;
        }
        std::fill(clipBuf.begin(), clipBuf.end(), 0.0f);
        field.clear();
        const int64_t rs = start + lat;  // the source window fed to the chain
        int64_t s0 = std::max(rs, ps), s1 = std::min(rs + frames, pe);
        const double srcBase = c.sourceIn * sr / fps;
        const bool ramped = c.ramped();  // Time Remapping: the source position follows the speed curve
        // Where the clip's sound comes from at a timeline sample (in the source's samples), for its speed and direction.
        // (A position within a millionth of a sample of a whole one is that sample: sound placed between frames carries
        // rounding from frames to samples and back.)
        auto srcPos = [&](int64_t smp) {
            const auto whole = [](double v) {
                const double r = std::round(v);
                return std::fabs(v - r) < 1e-6 ? r : v;
            };
            if (c.reverse) return whole(srcBase + double(ce - 1 - smp) * c.speed);
            if (ramped) return (c.sourceIn + c.sourceOffset(double(smp - cs) * fps / sr)) * sr / fps;  // speed ramp
            return whole(srcBase + double(smp - cs) * c.speed);
        };
        // Whether this block plays sound its file has and the pool left out (AudioBuffer::goesOnAt): said to who exports.
        auto noteLeftOut = [&](const AudioBuffer& sound, const std::string& file, int64_t a, int64_t b) {
            if (sound.goesOnAt > 0 && b > a && std::max(srcPos(a), srcPos(b - 1)) >= double(sound.goesOnAt))
                UnreadFootage::noteLeftOut(file, double(sound.goesOnAt) / sr);
        };
        // Bleeps: stretches of source (as samples) covered by a tone or silence, with 5 ms ramps.
        std::vector<std::pair<double, double>> bleeps;
        bool bleepTone = true;
        double bleepFreq = 1000;
        float bleepLevel = 0.25f;
        for (const Effect& e : c.effects)
            if (e.enabled && e.type == "bleep") {
                for (const auto& [a, b] : bleepRanges(e)) bleeps.push_back({a * sr, b * sr});
                bleepTone = e.p("mode", 0, 0) < 0.5;
                bleepFreq = e.p("frequency", 0, 1000);
                bleepLevel = dbToLin(e.p("level", 0, -12));
            }
        const double ramp = 0.005 * sr;
        // How far a bleep covers source position `pos` (0..1), and its tone there.
        auto bleepAt = [&](double pos, float& tone) {
            double g = 0;
            for (const auto& [a, b] : bleeps)
                if (pos > a - ramp && pos < b + ramp) g = std::max(g, std::min({1.0, (pos - (a - ramp)) / ramp, ((b + ramp) - pos) / ramp}));
            tone = g > 0 && bleepTone ? bleepLevel * float(std::sin(2 * M_PI * bleepFreq * pos / sr)) : 0.0f;
            return float(g);
        };
        // Ambisonic sound: an ambisonic file (all its channels played), or a nested ambisonic sequence's mix.
        const Sequence* nested = m->kind == MediaKind::Sequence ? p.findSequence(m->sequenceId) : nullptr;
        if (m->kind == MediaKind::Sequence && (!nested || depth >= kMaxDepth || nested->id == seq.id)) continue;
        const bool fieldSource = nested ? ambisonicLayout(nested->audioLayout)
                                        : m->ambisonic > 0 && c.channels.empty() && m->channels >= kFoaChannels;
        if (fieldSource) {
            // The field read sample for sample and turned (by the clip's Ambisonics effect and, while it follows, the
            // linked picture's Reframe 360° view), then heard binaurally or as stereo, or kept for a surround mix:
            // as a field for an ambisonic one, decoded to the speakers (AllRAD) for the others.
            if (!nested && !m->hasAudio) continue;
            const int order = nested ? ambisonicOrder(nested->audioLayout)
                                     : std::max(1, playedAmbisonicOrder(m->ambisonic, m->channels));
            const int nch = ambisonicChannels(order);
            const bool keep = trackField != nullptr;
            const int seqOrder = ambisonicOrder(seq.audioLayout);
            const int64_t base = keep ? fieldStart : rs;  // a kept field passes no clip or track (stereo) inserts
            const int64_t f0 = std::max(base, ps), f1 = std::min(base + frames, pe);
            AudioBufferPtr fb, stretched;
            std::vector<float> nf;
            const float* src = nullptr;
            int64_t n = 0, origin = 0;  // frames of `src`, and the source sample its first frame is
            size_t stride = size_t(nch);  // channels of `src`
            if (nested) {
                // The nested sequence mixed as a field over the span this block reads.
                if (f1 > f0) {
                    const double lo = std::min(srcPos(f0), srcPos(f1 - 1)), hi = std::max(srcPos(f0), srcPos(f1 - 1));
                    origin = int64_t(std::floor(lo));
                    n = int64_t(std::floor(hi)) - origin + 2;
                    nf.assign(size_t(n) * size_t(nch), 0.0f);
                    TapeScope scope(tapeScope_, c.id);
                    mixInto(p, *nested, origin, int(n), nf.data(), nullptr, depth + 1, int(sr), nested->multicam ? c.audioAngle : -1, nch);
                    src = nf.data();
                }
            } else {
                const std::string key = ambisonicAudioKey(m->path, order, m->ambisonicNorm);
                fb = nonBlocking_ ? MediaPool::instance().audioIfReady(key, int(sr)) : MediaPool::instance().audio(key, int(sr));
                if (!fb || fb->channels < nch || fb->frames() < 2) continue;
                noteLeftOut(*fb, m->path, f0, f1);
                // Noise reduction and the like: W cleaned, and what that did done to the other channels
                // (audio/SpeechCleanup.h).
                std::vector<const Effect*> sourceFx;
                for (const Effect& e : c.effects)
                    if (e.enabled && isSourceAudioEffect(e.type) && dialogueAlignmentApplies(e, c) && bandwidthExtensionApplies(e, c))
                        sourceFx.push_back(&e);
                std::deque<Effect> resolved;
                resolveElasticMembers(p, sourceFx, resolved);
                if (!sourceFx.empty())
                    if (AudioBufferPtr clean = cleanedAudio(key, fb, sourceFx, !nonBlocking_); clean && clean->channels >= nch) fb = clean;
                // Maintain Audio Pitch: the channels stretched together along the time map.
                if (!c.reverse && c.timing.p("maintain_pitch", 0) > 0.5 && (ramped || std::fabs(c.speed - 1) > 1e-9)) {
                    const int hop = stretchHop(int(sr));
                    char head[160];
                    std::snprintf(head, sizeof head, "|ambix|%g|%p|%lld|%.9g|%.9g|", double(sr), static_cast<const void*>(fb.get()),
                                  (long long)fb->frames(), double(c.sourceIn), c.speed);
                    stretched = stretchedAudio(m->path + head + (ramped ? effectToJsonString(c.timing) : std::string()), fb, [&] {
                        std::vector<double> positions;
                        for (int64_t j = 0; j <= (ce - cs) / hop + 2; ++j) {
                            const double local = double(j * hop);
                            positions.push_back(ramped ? (c.sourceIn + c.sourceOffset(local * fps / sr)) * sr / fps : srcBase + local * c.speed);
                        }
                        return positions;
                    }, hop, ce - cs, !nonBlocking_);
                    if (stretched && stretched->channels != fb->channels) stretched.reset();
                }
                src = fb->samples.data();
                n = fb->frames();
                stride = size_t(fb->channels);
            }
            // Head-locked stereo after the field (media/Decoder.h decodeAmbisonic): played as it is, neither turned nor
            // heard round the head; added to the clip's stereo picture of the field, or to the front left and right
            // speakers. (An ambisonic mix has no place for sound that does not turn with the listener: it is not kept.)
            const bool pair = !nested && stride == size_t(nch) + 2;
            std::vector<float> locked(pair ? size_t(frames) * 2 : 0, 0.0f);
            const Effect* amb = nullptr;
            for (const Effect& e : c.effects)
                if (e.enabled && e.type == "ambisonics") amb = &e;
            const Clip* picture = nullptr;
            const Effect* view = nullptr;
            if ((!amb || amb->p("follow_view", 0, 1) > 0.5) && c.linkGroup)
                for (const Track& vt : seq.videoTracks)
                    for (const Clip& vc : vt.clips)
                        if (vc.linkGroup == c.linkGroup)
                            for (const Effect& e : vc.effects)
                                if (e.enabled && e.type == "reframe_360") picture = &vc, view = &e;
            std::vector<float> turned(size_t(frames) * size_t(nch), 0.0f);
            for (int64_t b = f0; b < f1 && src; b += 64) {
                const int64_t e2 = std::min(f1, b + 64);
                const FrameTime t = FrameTime(std::floor(double(b) * fps / sr));
                // The clip's own turn (in the scene, as the recording is set right), then the view's.
                FoaRotation turn = amb ? foaRotation(amb->p("yaw", t - c.start, 0), amb->p("pitch", t - c.start, 0), amb->p("roll", t - c.start, 0))
                                       : foaRotation(0, 0, 0);
                if (view)
                    turn = foaCompose(turn, foaRotation(view->p("yaw", t - picture->start, 0), view->p("pitch", t - picture->start, 0),
                                                        view->p("roll", t - picture->start, 0)));
                const AmbisonicRotation rot = ambisonicRotation(order, turn);
                for (int64_t s = b; s < e2; ++s) {
                    const double pos = srcPos(s);
                    float* d = &turned[size_t(s - base) * size_t(nch)];
                    if (stretched) {
                        const int64_t j = s - cs;
                        if (j < 0 || j >= stretched->frames()) continue;
                        for (int k = 0; k < nch; ++k) d[k] = stretched->samples[size_t(j) * stride + size_t(k)];
                        if (pair)
                            for (int k = 0; k < 2; ++k)
                                locked[size_t(s - base) * 2 + size_t(k)] = stretched->samples[size_t(j) * stride + size_t(nch + k)];
                    } else {
                        const double rel = pos - double(origin);
                        if (rel < 0 || rel > double(n - 1)) continue;  // (the last sample itself included)
                        const size_t i = size_t(rel);
                        const float f = float(rel - double(i));
                        const float *x0 = src + i * stride, *x1 = int64_t(i) + 1 < n ? x0 + stride : x0;
                        for (int k = 0; k < nch; ++k) d[k] = x0[k] + (x1[k] - x0[k]) * f;
                        if (pair)
                            for (int k = nch; k < nch + 2; ++k) locked[size_t(s - base) * 2 + size_t(k - nch)] = x0[k] + (x1[k] - x0[k]) * f;
                    }
                    ambisonicRotate(rot, d);
                    if (!bleeps.empty()) {
                        // Covered in every direction; the tone in W, all round.
                        float tone = 0;
                        if (const float g = bleepAt(pos, tone); g > 0) {
                            for (int k = 0; k < nch; ++k) d[k] *= 1 - g;
                            d[0] += tone * g;
                            if (pair) locked[size_t(s - base) * 2] *= 1 - g, locked[size_t(s - base) * 2 + 1] *= 1 - g;
                        }
                    }
                }
            }
            if (keep && seqOrder > 0) {
                // Into the mix's field, to its order (a lower order's channels as they are, a higher one's cut).
                const size_t w = size_t(fieldChannels), shared = std::min(w, size_t(nch));
                field.assign(size_t(frames) * w, 0.0f);
                for (int i = 0; i < frames; ++i)
                    std::copy_n(&turned[size_t(i) * size_t(nch)], shared, &field[size_t(i) * w]);
            } else if (keep) {
                // Onto the speakers.
                const std::vector<float>& dec = layoutDecoder(seq.audioLayout, order);
                const size_t w = size_t(fieldChannels);
                field.assign(size_t(frames) * w, 0.0f);
                if (dec.size() == w * size_t(nch))
                    for (int i = 0; i < frames; ++i) {
                        const float* x = &turned[size_t(i) * size_t(nch)];
                        float* d = &field[size_t(i) * w];
                        for (size_t sp = 0; sp < w; ++sp) {
                            const float* row = &dec[sp * size_t(nch)];
                            float v = 0;
                            for (int k = 0; k < nch; ++k) v += row[k] * x[k];
                            d[sp] = v;
                        }
                    }
                if (pair && w >= 2)  // (L and R are every layout's first two speakers)
                    for (int i = 0; i < frames; ++i)
                        field[size_t(i) * w] += locked[size_t(i) * 2], field[size_t(i) * w + 1] += locked[size_t(i) * 2 + 1];
            } else {
                if (!amb || amb->p("decode", 0, 0) < 0.5) {
                    binauralFor(binaural_[c.id], order, sr).process(turned.data(), frames, clipBuf.data());
                } else {
                    for (int i = 0; i < frames; ++i)
                        foaDecodeStereo(&turned[size_t(i) * size_t(nch)], clipBuf[size_t(i) * 2], clipBuf[size_t(i) * 2 + 1]);
                }
                if (pair)
                    for (int i = 0; i < frames; ++i) clipBuf[size_t(i) * 2] += locked[size_t(i) * 2], clipBuf[size_t(i) * 2 + 1] += locked[size_t(i) * 2 + 1];
                field.clear();
            }
        } else if (nested) {
            // Mix the span of the nested sequence this block covers (at our
            // rate), then resample it for the clip's speed and direction.
            const double lo = s1 > s0 ? std::min(srcPos(s0), srcPos(s1 - 1)) : 0;
            const double hi = s1 > s0 ? std::max(srcPos(s0), srcPos(s1 - 1)) : 0;
            int64_t nStart = int64_t(std::floor(lo));
            int64_t nLen = s1 > s0 ? int64_t(std::floor(hi)) - nStart + 2 : 0;
            std::vector<float> nb(size_t(std::max<int64_t>(0, nLen)) * 2, 0.0f);
            const int only = nested->multicam ? c.audioAngle : -1;
            if (nLen > 0) {
                TapeScope scope(tapeScope_, c.id);
                mixInto(p, *nested, nStart, int(nLen), nb.data(), nullptr, depth + 1, int(sr), only);
            }
            for (int64_t smp = s0; smp < s1; ++smp) {
                double rel = srcPos(smp) - double(nStart);
                int64_t i = std::clamp<int64_t>(int64_t(rel), 0, nLen - 2);
                float f = float(std::clamp(rel - double(i), 0.0, 1.0));
                float* d = &clipBuf[size_t(smp - rs) * 2];
                d[0] = nb[size_t(i) * 2] + (nb[size_t(i + 1) * 2] - nb[size_t(i) * 2]) * f;
                d[1] = nb[size_t(i) * 2 + 1] + (nb[size_t(i + 1) * 2 + 1] - nb[size_t(i) * 2 + 1]) * f;
            }
        } else {
            if (!m->hasAudio) continue;
            // The file, or the channels the clip plays. When playing an offline file, its proxy's sound (the file's
            // whole mix, so only for a clip that plays all of it).
            const std::string sound = c.channels.empty() ? soundSource(*m, offlineProxies_) : m->path;
            const std::string source = sound == m->path ? audioKey(m->path, c.channels) : sound;
            AudioBufferPtr buf = nonBlocking_ ? MediaPool::instance().audioIfReady(source, int(sr))
                                              : MediaPool::instance().audio(source, int(sr));
            // (A proxy's sound wanted in real time, not decoded yet: decoded in the background for the next blocks.)
            if (!buf && nonBlocking_ && source != audioKey(m->path, c.channels)) MediaPool::instance().requestAudio(source, int(sr));
            if (!buf || buf->samples.empty()) continue;
            noteLeftOut(*buf, sound, s0, s1);
            // Noise reduction and voice isolation work on the whole source (the
            // original plays until the cleaned copy is ready in real time).
            std::vector<const Effect*> sourceFx;
            for (const Effect& e : c.effects)
                if (e.enabled && isSourceAudioEffect(e.type) && dialogueAlignmentApplies(e, c) && bandwidthExtensionApplies(e, c))
                    sourceFx.push_back(&e);
            std::deque<Effect> resolved;
            resolveElasticMembers(p, sourceFx, resolved);  // a group warped together reads its other members (audio/ElasticAudio.h)
            if (!sourceFx.empty())
                if (AudioBufferPtr clean = cleanedAudio(source, buf, sourceFx, !nonBlocking_)) buf = clean;
            const int64_t n = buf->frames();
            const float* src = buf->samples.data();
            // Maintain Audio Pitch: the clip's sound stretched along its time map (WSOLA), read sample for sample;
            // while that is being made for playback, the resampled sound plays.
            AudioBufferPtr stretched;
            if (!c.reverse && c.timing.p("maintain_pitch", 0) > 0.5 && (ramped || std::fabs(c.speed - 1) > 1e-9)) {
                const int hop = stretchHop(int(sr));
                // Named by the sound (cleaned or not) and everything the time map depends on.
                char head[160];
                std::snprintf(head, sizeof head, "|%g|%p|%lld|%.9g|%.9g|", double(sr), static_cast<const void*>(buf.get()), (long long)n,
                              double(c.sourceIn), c.speed);
                const std::string key = m->path + head + (ramped ? effectToJsonString(c.timing) : std::string());
                stretched = stretchedAudio(key, buf, [&] {
                    std::vector<double> positions;
                    for (int64_t j = 0; j <= (ce - cs) / hop + 2; ++j) {
                        const double local = double(j * hop);
                        positions.push_back(ramped ? (c.sourceIn + c.sourceOffset(local * fps / sr)) * sr / fps : srcBase + local * c.speed);
                    }
                    return positions;
                }, hop, ce - cs, !nonBlocking_);
            }
            for (int64_t s = s0; s < s1; ++s) {
                const double pos = srcPos(s);
                if (pos < 0 || pos > double(n - 1)) continue;  // (the last sample itself included)
                float* d = &clipBuf[size_t(s - rs) * 2];
                if (stretched) {
                    const int64_t j = s - cs;
                    if (j < 0 || j >= stretched->frames()) continue;
                    d[0] = stretched->samples[size_t(j) * 2];
                    d[1] = stretched->samples[size_t(j) * 2 + 1];
                } else {
                    int64_t i = int64_t(pos);
                    float f = float(pos - double(i));
                    const int64_t k = std::min(i + 1, n - 1);
                    d[0] = src[i * 2] + (src[k * 2] - src[i * 2]) * f;
                    d[1] = src[i * 2 + 1] + (src[k * 2 + 1] - src[i * 2 + 1]) * f;
                }
                if (!bleeps.empty()) {
                    float tone = 0;
                    if (const float k = bleepAt(pos, tone); k > 0) {
                        d[0] = d[0] * (1 - k) + tone * k;
                        d[1] = d[1] * (1 - k) + tone * k;
                    }
                }
            }
        }
        // Clip filters (stateful, processed over the whole block for continuity), fed `lat` ahead: keys from there too.
        const int64_t trackKeyAt = key_.at;
        key_.at = rs;
        processChain(c.effects, c.id, FrameTime(double(start) * fps / sr) - c.start, sr, clipBuf.data(), frames);
        key_.at = trackKeyAt;
        // Clip volume / pan (keyframed, evaluated every 64 samples) and fades. The dips under audio description
        // (core/AudioDescription.h) are heard only while the descriptions are.
        const auto duck = c.audio.params.find(kDescriptionDuckParam);
        const Param* adDuck = duck != c.audio.params.end() && !edit::roleMuted(seq, kDescriptionRole) ? &duck->second : nullptr;
        auto fadeAt = [&](int64_t k) {
            float fade = 1;
            if (fiE > fiS && k < fiE) {
                double u = std::clamp(double(k - fiS) / double(fiE - fiS), 0.0, 1.0);
                fade *= equalPowerIn ? float(std::sin(u * M_PI / 2)) : float(u);
            }
            if (foE > foS && k >= foS) {
                double u = std::clamp(double(k - foS) / double(foE - foS), 0.0, 1.0);
                fade *= equalPowerOut ? float(std::cos(u * M_PI / 2)) : float(1 - u);
            }
            return fade;
        };
        // Volume at each sample when it is keyed (keys can sit between frames), and pan every 64 samples, at the clip's
        // time.
        const auto gainParam = c.audio.params.find("gain_db");
        const Param* gainKeys = gainParam != c.audio.params.end() ? &gainParam->second : nullptr;
        auto gainAt = [&](int64_t s) {
            const double lt = double(s) * fps / sr - double(c.start);
            return dbToLin((gainKeys ? gainKeys->atTime(lt) : 0.0) + (adDuck ? adDuck->atTime(lt) : 0.0));
        };
        // Where keys change the volume, it glides between 64-sample steps, and is worked out at each sample in a step
        // a key falls in (so a step or a key between frames lands on its sample).
        std::vector<int64_t> keySamples;
        for (const Param* k : {gainKeys, adDuck})
            if (k && k->keys.size() >= 2)
                for (const Keyframe& key : k->keys) keySamples.push_back(int64_t(std::ceil((double(c.start) + key.time()) * sr / fps - 1e-6)));
        std::sort(keySamples.begin(), keySamples.end());
        const bool keyedGain = !keySamples.empty() && (!gainKeys || gainKeys->expr.empty()) && (!adDuck || adDuck->expr.empty());
        if (ringing > 0 && pe > ps && start < pe + ringing && end > pe) {
            // The room ringing on after the clip: at the clip's volume, pan and fade at its last sample.
            float pl, pr;
            panGains(c.audio.pAt("pan", double(pe - 1) * fps / sr - double(c.start), 0), pl, pr);
            const float g = gainAt(pe - 1) * fadeAt(pe - 1);
            for (int64_t k = std::max(start, pe); k < std::min(end, pe + ringing); ++k) {
                const float* d = &clipBuf[size_t(k - start) * 2];
                float* tb = &(dialogueBuf && c.role == "Dialogue" ? dialogueBuf : trackBuf)[size_t(k - start) * 2];
                tb[0] += d[0] * g * pl;
                tb[1] += d[1] * g * pr;
            }
        }
        const int64_t o0 = std::max(start, ps), o1 = std::min(end, pe);
        for (int64_t s = o0; s < o1; s += 64) {
            int64_t e2 = std::min(o1, s + 64);
            const float g0 = gainAt(s), g1 = keyedGain ? gainAt(e2) : g0;
            const auto key = std::upper_bound(keySamples.begin(), keySamples.end(), s);
            const bool exact = keyedGain && key != keySamples.end() && *key <= e2;
            float pl, pr;
            panGains(c.audio.pAt("pan", double(s) * fps / sr - double(c.start), 0), pl, pr);
            for (int64_t k = s; k < e2; ++k) {
                const float g = exact ? (k > s ? gainAt(k) : g0) : g0 + (g1 - g0) * float(k - s) / float(e2 - s);
                const float fade = fadeAt(k);
                float* d = &clipBuf[size_t(k - start) * 2];
                float* tb = &(dialogueBuf && c.role == "Dialogue" ? dialogueBuf : trackBuf)[size_t(k - start) * 2];
                tb[0] += d[0] * g * pl * fade;
                tb[1] += d[1] * g * pr * fade;
            }
        }
        // A kept field: the clip's gain and fades where it is heard (no pan: it is placed by its turn).
        if (!field.empty()) {
            const int64_t q0 = std::max(fieldStart, ps), q1 = std::min(fieldStart + frames, pe);
            for (int64_t s = q0; s < q1; s += 64) {
                const int64_t e2 = std::min(q1, s + 64);
                const float g = gainAt(s);
                for (int64_t k = s; k < e2; ++k) {
                    const float gf = g * fadeAt(k);
                    const size_t at = size_t(k - fieldStart) * size_t(fieldChannels);
                    for (int ch = 0; ch < fieldChannels; ++ch) trackField[at + size_t(ch)] += field[at + size_t(ch)] * gf;
                }
            }
        }
        any = true;
    }
    return any;
}

int AudioMixer::chainLatency(const std::vector<Effect>& chain, Id owner, double sr) {
    int total = 0;
    for (const Effect& e : chain) {
        if (e.enabled && e.type == "upmix") total += Upmixer::kLatency;
        if (!e.enabled || e.type != "plugin") continue;
        auto& st = states_[{owner, e.id}];
        if (!st) st = std::make_unique<State>();
        ensurePlugin(*st, e, sr);
        if (st->plugin) total += std::max(0, st->plugin->latencySamples());
    }
    return total;
}

int AudioMixer::maxLatency(const Sequence& seq, double sr) {
    int master = chainLatency(seq.masterEffects, seq.id, sr), bus = 0, track = 0;
    for (const Bus& b : seq.buses) bus = std::max(bus, chainLatency(b.effects, b.id, sr));
    for (const Track& t : seq.audioTracks) {
        int clip = 0;
        for (const Clip& c : t.clips) clip = std::max(clip, chainLatency(c.effects, c.id, sr));
        track = std::max(track, clip + chainLatency(t.effects, t.id, sr));
    }
    return master + bus + track;
}

void AudioMixer::mixInto(const Project& p, const Sequence& seq, int64_t start, int frames, float* out,
                         std::vector<MeterLevels>* trackLevels, int depth, int rate, int onlyTrack, int channels) {
    clearWideRegisters();
    ExpressionScope expressions(&p, &seq);  // (core/Expression.h)
    plugins::RenderModeScope pluginTiming(nonBlocking_);
    const double sr = rate > 0 ? rate : seq.sampleRate;
    // Surround: tracks and buses stay stereo inside and are panned onto the layout's speakers at their faders. Nested
    // sequences mix as stereo, except an ambisonic one wanted as its field.
    const int nch = channels > 2 && (depth == 0 || (ambisonicLayout(seq.audioLayout) && channels == layoutChannels(seq.audioLayout))) ? channels : 2;
    const bool surround = nch > 2;
    const int lfeCh = [&] {
        const auto& sp = layoutSpeakers(seq.audioLayout);
        for (size_t i = 0; i < sp.size(); ++i)
            if (sp[i].lfe) return int(i);
        return -1;
    }();
    auto panInto = [&](const float* stereo, const SurroundPan& pan, float gain, float* dest) {
        const SurroundGains g = surroundGains(seq.audioLayout, pan);
        for (int i = 0; i < frames; ++i) {
            const float l = stereo[size_t(i) * 2] * gain, r = stereo[size_t(i) * 2 + 1] * gain;
            float* d = dest + size_t(i) * size_t(nch);
            for (int c = 0; c < nch; ++c) d[c] += l * g.left[size_t(c)] + r * g.right[size_t(c)];
            if (lfeCh >= 0 && g.lfe > 0) d[lfeCh] += 0.70710678f * (l + r) * g.lfe;
        }
    };
    const double fps = seq.fpsValue();
    // Sidechains hear this sequence's tracks (a nested sequence's mix sets its own, then puts this back).
    struct KeyScope {
        KeyContext& k;
        KeyContext saved;
        ~KeyScope() { k = saved; }
    } keyScope{key_, key_};
    key_ = {&p, &seq, start, sr, depth};
    if (depth == 0) {
        ++keyBlock_;
        keyBufs_.clear();  // keys of earlier blocks are never asked for again
    }
    bool anySolo = std::any_of(seq.audioTracks.begin(), seq.audioTracks.end(), [](const Track& t) { return t.solo; });
    if (trackLevels && depth == 0) trackLevels->assign(seq.audioTracks.size(), MeterLevels{});
    auto frameAt = [&](int64_t sample) { return FrameTime(double(sample) * fps / sr); };
    // Multiplies `buf` (frames x ch) by a gain that glides from one 64-sample step to the next; gainAt(sample) gives it
    // at a timeline sample.
    auto rampGain = [&](float* buf, int ch, int64_t from, const std::function<float(int64_t)>& gainAt) {
        float g0 = gainAt(from);
        for (int i = 0; i < frames; i += 64) {
            const int e = std::min(frames, i + 64);
            const float g1 = gainAt(from + e);
            if (g0 == 1.0f && g1 == 1.0f) continue;
            for (int k = i; k < e; ++k) {
                const float g = g0 + (g1 - g0) * float(k - i) / float(e - i);
                for (int c = 0; c < ch; ++c) buf[size_t(k) * size_t(ch) + size_t(c)] *= g;
            }
            g0 = g1;
        }
    };
    // Delay compensation: each stage is fed ahead by the latency of the stages
    // after it, so everything lines up at the output. The master chain gets the
    // mix of [start + Lm, ...), a bus that of [start + Lm + Lb, ...), and a track
    // its clips at [start + Lm + Lb + Lt, ...).
    // (Master inserts are stereo: a surround mix leaves them out, and their latency with them.)
    const int64_t masterLat = surround ? 0 : chainLatency(seq.masterEffects, seq.id, sr);
    std::vector<float> master(size_t(frames) * size_t(nch), 0.0f);
    std::map<Id, std::vector<float>> busBufs;
    std::map<Id, int64_t> busLat;
    for (const Bus& b : seq.buses) {
        busBufs[b.id].assign(size_t(frames) * 2, 0.0f);
        busLat[b.id] = chainLatency(b.effects, b.id, sr);
    }
    std::vector<float> trackBuf(size_t(frames) * 2), postBuf, dialogueBuf, upmixOut;
    // A surround mix: ambisonic clips add their field straight to it, beside the tracks' panned sound, as a field in
    // an ambisonic mix (W, Y, Z, X, ...) and decoded to the speakers (AllRAD) in the others. It passes no stereo
    // inserts (clip, track or bus), so it is read where the master is fed from; a track routed to a bus sends it
    // through the bus's mute and fader.
    const bool fieldMix = surround;
    std::vector<float> trackField(fieldMix ? size_t(frames) * size_t(nch) : 0);
    const int64_t fieldStart = start + masterLat;
    std::map<Id, std::vector<float>> busFields;
    for (size_t ti = 0; ti < seq.audioTracks.size(); ++ti) {
        const Track& track = seq.audioTracks[ti];
        if (onlyTrack >= 0 ? int(ti) != onlyTrack : (track.muted || (anySolo && !track.solo))) continue;
        if (depth == 0 && !mask_.empty() && (ti >= mask_.size() || !mask_[ti])) continue;
        // An ADM object in the bed: only its LFE send and its aux sends are heard there.
        const bool lfeOnly = depth == 0 && ti < lfeOnly_.size() && lfeOnly_[ti];
        const bool lfeSend = lfeOnly && surround && lfeCh >= 0 && track.surround.lfeDb > -99;
        if (lfeOnly && (track.output || (!lfeSend && track.sends.empty()))) continue;
        auto bus = track.output ? busBufs.find(track.output) : busBufs.end();
        // (An ADM object's clips stay sound of its own, as the object is rendered from its track: no field kept.)
        const bool keepsField = fieldMix && !(lfeOnly && !ambisonicLayout(seq.audioLayout));
        // Upmix (audio/Upmix.h): in a surround or ambisonic mix the track's stereo, after its other inserts, is spread
        // over the speakers (into its field), its Dialogue clips kept apart for the centre; it is not panned. As a field
        // it passes no bus inserts (only the bus's fader and mute), so it is not fed ahead by their latency. (The first
        // Upmix does it; any other is a delay.)
        const Effect* upmix = nullptr;
        if (keepsField && !lfeOnly)
            for (const Effect& e : track.effects)
                if (e.enabled && e.type == "upmix" && !upmix) upmix = &e;
        const int64_t downstream = masterLat + (bus != busBufs.end() && !upmix ? busLat[bus->first] : 0);
        const int64_t trackLat = chainLatency(track.effects, track.id, sr);
        std::fill(trackBuf.begin(), trackBuf.end(), 0.0f);
        std::fill(trackField.begin(), trackField.end(), 0.0f);
        key_ = {&p, &seq, start + downstream + trackLat, sr, depth};
        const bool dialogueApart = upmix && upmix->p("dialogue_centre", 0, 1) > 0.5 &&
                                   std::any_of(track.clips.begin(), track.clips.end(), [](const Clip& c) { return c.role == "Dialogue"; });
        if (dialogueApart) dialogueBuf.assign(trackBuf.size(), 0.0f);
        bool any = !(liveOnly_ && depth == 0) &&
                   mixTrackClips(p, seq, track, start + downstream + trackLat, frames, sr, depth, trackBuf.data(),
                                 keepsField ? trackField.data() : nullptr, fieldStart, nch, dialogueApart ? dialogueBuf.data() : nullptr);
        // Live sound sent to this strip (a sampler's slot): with its clips, before its inserts.
        if (depth == 0 && liveNow_ && live_ && live_(track.id, frames, trackBuf.data())) any = true;
        // Track inserts keep running without clips, so reverb and delay tails ring out.
        if (!any && track.effects.empty()) continue;
        if (!track.effects.empty()) {
            const FrameTime at = frameAt(start + downstream + trackLat);
            skipUpmix_ = upmix ? upmix->id : 0;
            processChain(track.effects, track.id, at, sr, trackBuf.data(), frames);
            // The dialogue through the same inserts, each its own instance of them.
            if (dialogueApart) processChain(track.effects, -track.id, at, sr, dialogueBuf.data(), frames);
            skipUpmix_ = 0;
        }
        if (upmix) {
            auto& st = states_[{track.id, upmix->id}];
            if (!st) st = std::make_unique<State>();
            if (!st->upmix || st->upmix->layout() != seq.audioLayout || st->upmix->rate() != int(sr))
                st->upmix = std::make_unique<Upmixer>(seq.audioLayout, int(sr));
            const FrameTime lt = frameAt(start + downstream);
            UpmixSettings us;
            us.centreWidth = upmix->p("centre_width", lt, 0) / 100;
            us.surroundDepth = upmix->p("surround_depth", lt, 50) / 100;
            us.height = upmix->p("height", lt, 30) / 100;
            us.delayMs = upmix->p("delay_ms", lt, 10);
            us.lfe = upmix->p("lfe", lt, 0) > 0.5;
            upmixOut.resize(size_t(frames) * size_t(nch));
            // (The stereo, with the dialogue, comes back as late, for the meters and sends.)
            st->upmix->process(trackBuf.data(), dialogueApart ? dialogueBuf.data() : nullptr, frames, us, upmixOut.data(), trackBuf.data());
            for (size_t i = 0; i < upmixOut.size(); ++i) trackField[i] += upmixOut[i];
        }
        float tg = dbToLin(track.volumeDb), tl, tr;
        // Fader automation (core/Automation.h): the gain ramps smoothly between frames; pan steps every 64 samples.
        const bool readsLanes = automationReads(trackAutomation(track));
        const bool volumeAuto = trackVolumeAnimated(track), panAuto = readsLanes && track.panAuto.animated();  // (a trim too)
        const int64_t heard = start + downstream;  // the timeline sample the fader acts on now
        // Mute automation: off and on again over 64 samples, the field too (heard where the master is fed from).
        if (readsLanes && track.muteAuto.animated()) {
            auto open = [&](int64_t at) { return laneMuted(track.muteAuto, false, double(at) * fps / sr) ? 0.0f : 1.0f; };
            rampGain(trackBuf.data(), 2, heard, open);
            if (fieldMix) rampGain(trackField.data(), nch, fieldStart, open);
        }
        // Aux sends (to a bus that exists, not muted): pre-fader ones take the sound here, after the inserts and the
        // mute; post-fader ones what leaves the fader and pan, below. Each at its own level, its lane gliding as the
        // fader's does. (A send whose bus has another plugin delay than the track's output is not realigned.)
        auto sendDest = [&](const Send& sd) -> float* {
            if (sd.muted || sd.bus == track.output) return nullptr;  // (not twice into the bus it feeds)
            auto it = busBufs.find(sd.bus);
            return it == busBufs.end() ? nullptr : it->second.data();
        };
        auto addSend = [&](const float* src, const Send& sd) {
            float* dest = sendDest(sd);
            if (!dest) return;
            const bool lane = sendLevelAnimated(track, sd);
            const float still = dbToLin(sd.levelDb);
            float g0 = lane ? dbToLin(sendLevelAt(track, sd, double(heard) * fps / sr)) : still;
            for (int i = 0; i < frames; i += 64) {
                const int e = std::min(frames, i + 64);
                const float g1 = lane ? dbToLin(sendLevelAt(track, sd, double(heard + e) * fps / sr)) : still;
                for (int k = i; k < e; ++k) {
                    const float g = g0 + (g1 - g0) * float(k - i) / float(e - i);
                    dest[size_t(k) * 2] += src[size_t(k) * 2] * g;
                    dest[size_t(k) * 2 + 1] += src[size_t(k) * 2 + 1] * g;
                }
                g0 = g1;
            }
        };
        bool postSends = false;
        for (const Send& sd : track.sends) {
            if (!sendDest(sd)) continue;
            if (sd.preFader) addSend(trackBuf.data(), sd);
            else postSends = true;
        }
        if (postSends) postBuf.assign(size_t(frames) * 2, 0.0f);
        if (volumeAuto) {
            for (int i = 0; i < frames; i += 64) {
                const int e = std::min(frames, i + 64);
                const float g0 = dbToLin(trackVolumeAt(track, double(heard + i) * fps / sr));
                const float g1 = dbToLin(trackVolumeAt(track, double(heard + e) * fps / sr));
                for (int k = i; k < e; ++k) {
                    const float g = g0 + (g1 - g0) * float(k - i) / float(e - i);
                    trackBuf[size_t(k) * 2] *= g;
                    trackBuf[size_t(k) * 2 + 1] *= g;
                }
                // The field is heard at the master's position, so the fader there moves it.
                if (fieldMix) {
                    const float f0 = dbToLin(trackVolumeAt(track, double(fieldStart + i) * fps / sr));
                    const float f1 = dbToLin(trackVolumeAt(track, double(fieldStart + e) * fps / sr));
                    for (int k = i; k < e; ++k) {
                        const float g = f0 + (f1 - f0) * float(k - i) / float(e - i);
                        for (int ch = 0; ch < nch; ++ch) trackField[size_t(k) * size_t(nch) + size_t(ch)] *= g;
                    }
                }
            }
            tg = 1;
        }
        tg *= dbToLin(edit::folderGain(seq, TrackKind::Audio, track.folder));  // its folder's fader (a VCA)
        MeterLevels lv;
        if (fieldMix && !lfeOnly) {
            float* to = master.data();
            if (bus != busBufs.end()) {
                auto& bf = busFields[bus->first];
                if (bf.empty()) bf.assign(size_t(frames) * size_t(nch), 0.0f);
                to = bf.data();
            }
            for (int i = 0; i < frames; ++i) {
                const float* f = &trackField[size_t(i) * size_t(nch)];
                float* d = to + size_t(i) * size_t(nch);
                for (int ch = 0; ch < nch; ++ch) d[ch] += f[ch] * tg;
                // Metered by W in a field; by its loudest speaker otherwise.
                float peak = std::fabs(f[0]);
                if (!ambisonicLayout(seq.audioLayout))
                    for (int ch = 1; ch < nch; ++ch) peak = std::max(peak, std::fabs(f[ch]));
                lv.peakL = std::max(lv.peakL, peak * tg);
                lv.peakR = std::max(lv.peakR, peak * tg);
            }
        }
        if (surround && bus == busBufs.end()) {
            // Straight to the speakers through the track's surround panner (its post-fader sends take it before that).
            for (int i = 0; i < frames; ++i) {
                lv.peakL = std::max(lv.peakL, std::fabs(trackBuf[size_t(i) * 2] * tg));
                lv.peakR = std::max(lv.peakR, std::fabs(trackBuf[size_t(i) * 2 + 1] * tg));
            }
            if (postSends)
                for (size_t i = 0; i < size_t(frames) * 2; ++i) postBuf[i] = trackBuf[i] * tg;
            if (track.surround.lfeOnly && !lfeOnly && !upmix) {
                // (an LFE channel: its sound to the LFE alone, at its send's level)
                if (lfeCh >= 0 && track.surround.lfeDb > -99) {
                    const float lfe = float(std::pow(10.0, track.surround.lfeDb / 20));
                    for (int i = 0; i < frames; ++i)
                        master[size_t(i) * size_t(nch) + size_t(lfeCh)] +=
                            0.70710678f * (trackBuf[size_t(i) * 2] + trackBuf[size_t(i) * 2 + 1]) * tg * lfe;
                }
            } else if (lfeOnly) {
                if (lfeSend) {
                    const float lfe = float(std::pow(10.0, track.surround.lfeDb / 20));
                    for (int i = 0; i < frames; ++i)
                        master[size_t(i) * size_t(nch) + size_t(lfeCh)] +=
                            0.70710678f * (trackBuf[size_t(i) * 2] + trackBuf[size_t(i) * 2 + 1]) * tg * lfe;
                }
            } else if (upmix) {
                // (Already in its field, spread over the speakers; the panner's LFE send still applies.)
                if (lfeCh >= 0 && track.surround.lfeDb > -99) {
                    const float lfe = float(std::pow(10.0, track.surround.lfeDb / 20));
                    for (int i = 0; i < frames; ++i)
                        master[size_t(i) * size_t(nch) + size_t(lfeCh)] +=
                            0.70710678f * (trackBuf[size_t(i) * 2] + trackBuf[size_t(i) * 2 + 1]) * tg * lfe;
                }
            } else if (readsLanes && surroundAnimated(track)) {
                // A moving position (its x, y, z lanes): the speakers' gains glide from one 64-sample step to the next.
                SurroundGains g0 = surroundGains(seq.audioLayout, trackSurroundAt(track, double(heard) * fps / sr));
                for (int i = 0; i < frames; i += 64) {
                    const int e = std::min(frames, i + 64);
                    const SurroundGains g1 = surroundGains(seq.audioLayout, trackSurroundAt(track, double(heard + e) * fps / sr));
                    for (int k = i; k < e; ++k) {
                        const float w = float(k - i) / float(e - i);
                        const float l = trackBuf[size_t(k) * 2] * tg, r = trackBuf[size_t(k) * 2 + 1] * tg;
                        float* d = master.data() + size_t(k) * size_t(nch);
                        for (int c = 0; c < nch; ++c)
                            d[c] += l * (g0.left[size_t(c)] + (g1.left[size_t(c)] - g0.left[size_t(c)]) * w) +
                                    r * (g0.right[size_t(c)] + (g1.right[size_t(c)] - g0.right[size_t(c)]) * w);
                        if (lfeCh >= 0 && g0.lfe > 0) d[lfeCh] += 0.70710678f * (l + r) * g0.lfe;
                    }
                    g0 = g1;
                }
            } else {
                panInto(trackBuf.data(), track.surround, tg, master.data());
            }
        } else {
            panGains(track.pan, tl, tr);
            float* dest = bus != busBufs.end() ? bus->second.data() : master.data();
            for (int i = 0; i < frames; ++i) {
                if (panAuto && i % 64 == 0) panGains(trackPanAt(track, double(heard + i) * fps / sr), tl, tr);
                float l = trackBuf[size_t(i) * 2] * tg * tl, r = trackBuf[size_t(i) * 2 + 1] * tg * tr;
                // (an object in a bed without speakers to pan to: only its sends; upmixed, its field; an LFE channel in
                // stereo: nothing, as a fold-down leaves the LFE out)
                if (!lfeOnly && !upmix && !(track.surround.lfeOnly && bus == busBufs.end())) {
                    dest[i * 2] += l;
                    dest[i * 2 + 1] += r;
                }
                if (postSends) postBuf[size_t(i) * 2] = l, postBuf[size_t(i) * 2 + 1] = r;
                lv.peakL = std::max(lv.peakL, std::fabs(l));
                lv.peakR = std::max(lv.peakR, std::fabs(r));
            }
        }
        if (postSends)
            for (const Send& sd : track.sends)
                if (!sd.preFader) addSend(postBuf.data(), sd);
        if (trackLevels && depth == 0) (*trackLevels)[ti] = lv;
    }
    for (const Bus& b : seq.buses) {
        std::vector<float>& bb = busBufs[b.id];
        key_.at = start + masterLat + busLat[b.id];
        if (!b.effects.empty()) processChain(b.effects, b.id, frameAt(start + masterLat + busLat[b.id]), sr, bb.data(), frames);
        if (b.muted) continue;
        float g = dbToLin(b.volumeDb), bl, br;
        // Its automation (core/Automation.h), heard where the master is fed from: mute and fader glide every 64
        // samples, pan steps.
        const AutomationMode bm = busAutomation(b);
        const bool busReads = automationReads(bm);
        const int64_t busHeard = start + masterLat;
        auto bf = busFields.find(b.id);
        if (busReads && (b.muteAuto.animated() || busVolumeAnimated(b))) {
            auto gainAt = [&](int64_t at) {
                const double f = double(at) * fps / sr;
                return laneMuted(b.muteAuto, false, f) ? 0.0f : dbToLin(busVolumeAt(b, f));
            };
            rampGain(bb.data(), 2, busHeard, gainAt);
            if (bf != busFields.end()) rampGain(bf->second.data(), nch, busHeard, gainAt);
            g = 1;
        }
        if (bf != busFields.end())
            for (size_t i = 0; i < bf->second.size(); ++i) master[i] += bf->second[i] * g;  // (the master's channels)
        if (surround) {
            panInto(bb.data(), b.surround, g, master.data());
            continue;
        }
        const bool busPanAuto = busReads && b.panAuto.animated();
        panGains(b.pan, bl, br);
        for (int i = 0; i < frames; ++i) {
            if (busPanAuto && i % 64 == 0) panGains(busPanAt(b, double(busHeard + i) * fps / sr), bl, br);
            master[size_t(i) * 2] += bb[size_t(i) * 2] * g * bl;
            master[size_t(i) * 2 + 1] += bb[size_t(i) * 2 + 1] * g * br;
        }
    }
    // Master inserts are stereo: in a surround mix they are left out.
    key_.at = start + masterLat;
    if (!seq.masterEffects.empty() && !surround) processChain(seq.masterEffects, seq.id, frameAt(start + masterLat), sr, master.data(), frames);
    const float g = dbToLin(seq.masterVolumeDb);
    for (int i = 0; i < frames * nch; ++i) out[i] = master[size_t(i)] * g;
}

void setModelStandInsForTesting(ModelStandIns standIns) { gStandIns = std::move(standIns); }
std::shared_ptr<const std::vector<FaceBox>> facesInPicture(const Image& shown) { return facesIn(shown); }

uint64_t transformLayerDraws() { return gTransformDraws.load(); }
uint64_t titlePartsPut() { return gTitleParts.load(); }
uint64_t layerPartsPut() { return gLayerParts.load(); }

}  // namespace montage
