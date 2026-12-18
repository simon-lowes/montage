#include "CompositeRender.h"

#include <QByteArray>
#include <QCryptographicHash>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "GradeGraph.h"
#include "Processing.h"
#include "RenderCache.h"
#include "VolumeMask.h"
#include "core/ColorGroups.h"
#include "core/CompositeGraph.h"
#include "core/ShaderProgram.h"
#include "core/Effects.h"
#include "core/Expression.h"
#include "core/GradeGraph.h"
#include "core/ProjectIO.h"
#include "media/Faces.h"
#include "media/Matting.h"
#include "media/VideoDepth.h"

namespace montage {

namespace {

struct Out {
    Image img;
    std::shared_ptr<const DeepFrame> deep;  // the picture as deep samples, when it is deep (img its flattening)
    bool displayReferred = false;           // (graded scene-referred: mixed as the display shows it)
};
using OutPtr = std::shared_ptr<const Out>;

// The kept results, by key, the oldest dropped past the budget.
struct Kept {
    std::mutex m;
    struct Entry {
        OutPtr out;
        size_t bytes = 0;
        uint64_t used = 0;
    };
    std::unordered_map<std::string, Entry> entries;
    size_t bytes = 0;
    uint64_t clock = 0;
    std::map<Id, uint64_t> renders;
    uint64_t rendered = 0, reused = 0;
};
Kept& kept() {
    static Kept k;
    return k;
}
constexpr size_t kBudget = size_t(1) << 30;

size_t bytesOf(const Out& o) { return o.img.px.size() * sizeof(float) + (o.deep ? o.deep->bytes() : 0); }

OutPtr find(const std::string& key) {
    if (key.empty()) return nullptr;
    Kept& k = kept();
    std::lock_guard lock(k.m);
    auto it = k.entries.find(key);
    if (it == k.entries.end()) return nullptr;
    it->second.used = ++k.clock;
    ++k.reused;
    return it->second.out;
}

void keep(const std::string& key, Id node, const OutPtr& out, const RenderOptions& o) {
    Kept& k = kept();
    std::lock_guard lock(k.m);
    ++k.rendered;
    ++k.renders[node];
    // (A frame not rendered in full, or nothing to know it again by, is not kept.)
    if (key.empty() || (o.issues && o.issues->incomplete) || (o.cancel && *o.cancel)) return;
    const size_t bytes = bytesOf(*out);
    if (bytes > kBudget / 4) return;
    if (auto it = k.entries.find(key); it != k.entries.end()) {
        k.bytes -= it->second.bytes;
        k.entries.erase(it);
    }
    while (k.bytes + bytes > kBudget && !k.entries.empty()) {
        auto oldest = std::min_element(k.entries.begin(), k.entries.end(),
                                       [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
        k.bytes -= oldest->second.bytes;
        k.entries.erase(oldest);
    }
    k.entries[key] = {out, bytes, ++k.clock};
    k.bytes += bytes;
}

std::string hashed(const QByteArray& data) { return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex().toStdString(); }

// The node's settings as they decide its picture (not where it is drawn, its name or its ids).
QByteArray nodeSettings(const CompositeNode& n) {
    CompositeGraph one;
    CompositeNode k = n;
    k.key = 1;
    k.id = 0;
    k.x = k.y = 0;
    k.label.clear();
    k.generator.id = 0;
    for (Effect& e : k.effects) e.id = 0;
    one.nodes.push_back(std::move(k));
    return QByteArray::fromStdString(compositeGraphToJsonString(one));
}

// A clip for an input's media or generator: placed as a new clip would be, over the graph's clip's span.
Clip inputClip(const Clip& c, const CompositeNode& n) {
    Clip tc;
    tc.id = n.id;
    tc.start = c.start;
    tc.duration = c.duration;
    tc.motion = makeEffect("transform", 0);
    tc.timing = makeEffect("time", 0);
    if (n.source == "media") {
        tc.mediaId = n.media;
        tc.sourceIn = n.offset;
    } else {
        tc.generator = n.generator;
    }
    return tc;
}

// The clip a track shows at t (null when none or a transition runs there: then its frame is not kept).
const Clip* trackClipAt(const Sequence& seq, int track, FrameTime t, bool& transition) {
    transition = false;
    if (track < 0 || track >= int(seq.videoTracks.size())) return nullptr;
    const Track& tr = seq.videoTracks[size_t(track)];
    for (const Transition& x : tr.transitions) {
        FrameTime a, b;
        if (edit::transitionRange(tr, x, a, b) && t >= a && t < b) transition = true;
    }
    for (const Clip& c : tr.clips)
        if (c.enabled && c.contains(t)) return &c;
    return nullptr;
}

struct Renderer {
    const Project& p;
    const Sequence& seq;
    const Clip& c;
    FrameTime t, lt;
    const RenderOptions& o;
    const CompositeHost& host;
    int W, H;
    bool cacheable = true;
    std::map<int, std::string> keys;
    std::map<int, OutPtr> done;  // (this frame's, so a node feeding two others is drawn once)
    std::set<int> keying, rendering;  // (a loop a project's checks missed ends here rather than in the stack running out)
    const CompositeNode* now = nullptr;  // (the node being drawn)

    std::vector<const CompositeLink*> inputsOf(int key) const {
        std::vector<const CompositeLink*> in;
        for (const CompositeLink& l : c.composite.links)
            if (l.to == key) in.push_back(&l);
        std::sort(in.begin(), in.end(), [](const CompositeLink* a, const CompositeLink* b) { return a->input < b->input; });
        return in;
    }

    // The tracks a node's effects read pictures from: its volume masks' passes, and its Keyers' clean plates (each by
    // its V number, 0 the one above the graph's clip).
    std::vector<int> tracksRead(const CompositeNode& n) const {
        std::vector<int> out;
        for (const Effect& e : n.effects) {
            if (!e.enabled) continue;
            int v = 0;
            int m = volumeMaskReadsTrack(e, lt, &v) ? volumePassTrack(seq, c, v) : -1;
            if (m >= 0 && std::find(out.begin(), out.end(), m) == out.end()) out.push_back(m);
            m = compositePlateTrack(seq, c, e, lt);
            if (m >= 0 && std::find(out.begin(), out.end(), m) == out.end()) out.push_back(m);
        }
        return out;
    }

    // What decides the node's picture; "" when it cannot be known again (it is then drawn each time).
    std::string keyOf(int nodeKey) {
        if (auto it = keys.find(nodeKey); it != keys.end()) return it->second;
        if (!keying.insert(nodeKey).second) return {};
        const CompositeNode* n = findCompositeNode(c.composite, nodeKey);
        std::string key;
        if (n && cacheable) {
            QByteArray data("montage-composite-1|");
            data += QByteArray::number(o.scale, 'g', 10) + (o.useProxies ? "P" : "") + (o.highQuality ? "H" : "") + '#' +
                    QByteArray::fromStdString(o.displaySpace + '|' + o.outputSpace) + QByteArray::number(o.outputPeak) +
                    (o.sceneLight ? "|light" : "") + '|' + QByteArray::number(o.eye);
            data += QByteArray::number(seq.width) + 'x' + QByteArray::number(seq.height) + '@' + QByteArray::number(seq.fpsValue(), 'g', 10);
            data += QByteArray::fromStdString('|' + seq.colorSpace + '|' + seq.workingSpace + '|' + seq.outputTransform) +
                    QByteArray::number(seq.hdrPeakNits);
            data += "|lt" + QByteArray::number(qint64(lt)) + '|' + nodeSettings(*n);
            bool known = true;
            if (n->enabled && n->kind == "input") {
                if (n->source == "clip") {
                    Clip plain = c;
                    plain.composite = {};
                    data += "|clip" + clipLayerKey(p, seq, plain, t, o);
                } else if (n->source == "track") {
                    bool transition = false;
                    const Clip* tc = trackClipAt(seq, n->track, t, transition);
                    if (transition) known = false;
                    else if (tc) {
                        data += "|track" + clipLayerKey(p, seq, *tc, t, o);
                        // A clip with a graph of its own draws differently with which graphs are already being drawn
                        // (each is drawn plain inside itself), which its key cannot tell: not kept.
                        if (!tc->composite.empty()) known = false;
                    }
                } else {
                    data += "|input" + clipLayerKey(p, seq, inputClip(c, *n), t, o);
                }
            } else if (n->enabled && n->kind == "track") {
                if (const Clip* f = edit::clipById(seq, n->follow)) {
                    Clip k = *f;
                    k.id = 0;
                    data += "|follow" + QByteArray::fromStdString(clipToJsonString(k)) + QByteArray::number(qint64(t - f->start));
                }
            } else if (n->enabled && n->kind == "grade") {
                for (const GradeNode& g : n->grade.nodes)
                    if (const SharedNode* sn = findSharedNode(seq, g.shared))
                        for (Effect e : sn->effects) {
                            e.id = 0;
                            data += "|shared" + QByteArray::fromStdString(effectToJsonString(e));
                        }
            }
            // The clip's surface track and media time, which its effects may work from (a mask bent with it).
            if (n->enabled && std::any_of(n->effects.begin(), n->effects.end(), [&](const Effect& e) { return seesSurface(e); })) {
                Clip k = c;
                k.composite = {};
                data += "|surface" + QByteArray::fromStdString(clipToJsonString(k));
            }
            // The pictures on other tracks its effects read (a volume mask's pass, a Keyer's clean plate).
            if (n->enabled)
                for (int m : tracksRead(*n)) {
                    bool transition = false;
                    if (const Clip* tc = trackClipAt(seq, m, t, transition))
                        data += "|reads" + QByteArray::number(m) + clipLayerKey(p, seq, *tc, t, o);
                }
            for (const CompositeLink* l : inputsOf(nodeKey)) {
                const std::string k = keyOf(l->from);
                if (k.empty()) known = false;
                data += "|in" + QByteArray::number(l->input) + ':' + QByteArray::fromStdString(k);
            }
            if (known) key = hashed(data);
        }
        keying.erase(nodeKey);
        keys[nodeKey] = key;
        return key;
    }

    Image blank() const { return Image(W, H); }

    // A picture brought to the frame's size (an input with no picture: transparent).
    Image fitted(Image img) const {
        if (img.width == W && img.height == H) return img;
        return blank();
    }

    // Effects run on a picture of the frame, with what they need found in it (its depth, people, faces).
    void runEffects(Image& img, const std::vector<const Effect*>& fx) const {
        if (fx.empty() || img.empty()) return;
        const SceneGrading* sg = currentSceneGrading();
        std::optional<WorkingSpaceScope> working;  // (graded scene-referred, layers are in the light they are mixed in)
        if (sg) working.emplace(sg->linear);
        auto any = [&](const std::function<bool(const Effect&)>& f) { return std::any_of(fx.begin(), fx.end(), [&](const Effect* e) { return f(*e); }); };
        std::shared_ptr<const DepthMap> depth;
        if (any([&](const Effect& e) { return needsDepth(e, lt); })) depth = frameDepth(host.shown(img), std::string(), -1);
        DepthScope depthScope(depth);
        std::shared_ptr<const ValueMap> people;
        if (any([&](const Effect& e) { return needsPersonMatte(e, lt); }) && mattingAvailable() && mattingModel().installed())
            people = cachedPersonMatte(host.shown(img));
        PersonScope personScope(people);
        std::shared_ptr<const std::vector<FaceBox>> faces;
        if (any([&](const Effect& e) { return needsFaces(e); }) && faceSearchAvailable() && faceModel().installed())
            faces = cachedFaces(host.shown(img));
        FaceScope faceScope(faces);
        SlowEffectsScope slow({o.highQuality || o.slowEffects, o.cancel, o.issues});
        // The surface track (the node's own, else the clip's), for masks bent with it, Paint following it and a Surface
        // Tracker's picture: those effects are given the clip's media time (others none, as before, so an object mask
        // in a node still has no media time).
        SurfaceContext surface;
        if (any([&](const Effect& e) { return seesSurface(e); })) surface.track = compositeSurfaceTrack(seq, c, now);
        const double seconds = surface.track ? mediaSeconds(lt) : -1;
        if (surface.track) surface.mediaSeconds = [this](FrameTime f) { return mediaSeconds(f); };
        SurfaceScope surfaceScope(std::move(surface));
        for (const Effect* e : fx) {
            // A Keyer set to Clean Plate: Track keys against its plate track's picture, as on a clip.
            std::optional<CleanPlateScope> plate;
            if (host.plate && compositePlateTrack(seq, c, *e, lt) >= 0) plate.emplace(host.plate(*e));
            applyVideoEffect(*e, lt, img, o.scale, seconds >= 0 && seesSurface(*e) ? seconds : -1);
        }
    }
    // Whether an effect works from the surface track.
    bool seesSurface(const Effect& e) const {
        return e.enabled && (e.type == "surface_track" || e.p("mask.surface", lt) > 0.5 || (e.type == "paint" && e.p("surface", lt) > 0.5));
    }
    // The clip's media time at clip frame f (-1: it has no media).
    double mediaSeconds(FrameTime f) const {
        if (!c.mediaId) return -1;
        return c.sourceFrameAt(c.start + std::clamp<FrameTime>(f, 0, std::max<FrameTime>(0, c.duration - 1))) / seq.fpsValue();
    }
    void runEffects(Image& img, const std::vector<Effect>& fx, size_t from = 0) const {
        std::vector<const Effect*> list;
        for (size_t i = from; i < fx.size(); ++i)
            if (fx[i].enabled) list.push_back(&fx[i]);
        runEffects(img, list);
    }

    bool timed(Id media) const {
        const MediaItem* m = p.findMedia(media);
        return m && m->kind != MediaKind::Image;
    }

    OutPtr input(const CompositeNode& n) {
        auto out = std::make_shared<Out>();
        if (n.source == "track") {
            out->img = fitted(host.track(n.track, &out->displayReferred));
        } else if (n.source == "media" && n.offset < 0 && double(lt) < -n.offset && timed(n.media)) {
            out->img = blank();  // (before its media's first frame: the clip's head was drawn out past it; a still has none)
        } else {
            const Clip tc = n.source == "clip" ? Clip() : inputClip(c, n);
            const Clip& shown = n.source == "clip" ? c : tc;
            const bool model = shown.isGenerator() && shown.generator.type == "model3d";
            if (model || host.isDeep(shown)) {
                auto deep = std::make_shared<DeepFrame>(host.deep(shown));
                if (deep->width == W && deep->height == H) {
                    out->img = Image(W, H, Image::Uninitialized{});
                    const std::vector<float> rgba = flattenDeep(*deep);
                    std::copy(rgba.begin(), rgba.end(), out->img.px.begin());
                    out->deep = std::move(deep);
                } else {
                    out->img = blank();
                }
            } else {
                out->img = fitted(host.layer(shown, &out->displayReferred));
            }
        }
        if (std::any_of(n.effects.begin(), n.effects.end(), [](const Effect& e) { return e.enabled; })) {
            out->deep.reset();
            runEffects(out->img, n.effects);
        }
        return out;
    }

    OutPtr merge(const CompositeNode& n, const std::vector<std::pair<int, OutPtr>>& in) {
        auto out = std::make_shared<Out>();
        const Effect* settings = compositeSettings(n);
        const float opacity = float(std::clamp((settings ? settings->p("opacity", lt, 100) : 100) / 100.0, 0.0, 1.0));
        if (n.blend == "depth") {
            // Every input by depth: deep ones as they are, flat ones behind everything.
            std::vector<DeepFrame> made;
            std::vector<const DeepFrame*> layers;
            made.reserve(in.size());
            for (const auto& [input, x] : in) {
                if (!x) continue;
                if (x->deep) {
                    layers.push_back(x->deep.get());
                    continue;
                }
                const std::vector<float> far(size_t(W) * size_t(H), 1e9f);
                made.push_back(deepFromFlat(x->img.px.data(), W, H, far.data(), 0));
                layers.push_back(&made.back());
            }
            if (layers.empty()) {
                out->img = blank();
                return out;
            }
            auto merged = std::make_shared<DeepFrame>(mergeDeep(layers));
            out->img = Image(W, H, Image::Uninitialized{});
            const std::vector<float> rgba = flattenDeep(*merged);
            std::copy(rgba.begin(), rgba.end(), out->img.px.begin());
            out->deep = std::move(merged);
            return out;
        }
        const Out* background = !in.empty() && in.front().first == 0 ? in.front().second.get() : nullptr;
        out->img = background ? background->img : blank();
        out->displayReferred = background && background->displayReferred;
        for (const auto& [input, x] : in)
            if (input > 0 && x && opacity > 0) host.blend(out->img, x->img, n.blend, opacity, x->displayReferred);
        return out;
    }

    // A shader node: its program run over its inputs at the frame's size, an input with nothing linked transparent. One
    // that does not compile passes its first input on (the Inspector shows why).
    OutPtr shaderNode(const CompositeNode& n, const std::vector<std::pair<int, OutPtr>>& in) {
        auto out = std::make_shared<Out>();
        const Out* first = nullptr;
        int lowest = shader::kMaxShaderInputs;
        for (const auto& [input, x] : in)
            if (x && input < lowest) first = x.get(), lowest = input;
        const Effect* e = compositeSettings(n);
        const auto code = e ? e->strings.find("code") : std::map<std::string, std::string>::const_iterator();
        const auto program = shader::compile(e && code != e->strings.end() ? code->second : std::string());
        if (!program->ok) {
            const Out* passed = nullptr;
            for (const auto& [input, x] : in)
                if (input == 0) passed = x.get();
            out->img = passed ? passed->img : blank();
            out->displayReferred = passed && passed->displayReferred;
            return out;
        }
        std::vector<shader::Picture> pictures(program->inputs.size(), shader::Picture{nullptr, W, H});
        for (const auto& [input, x] : in)
            if (x && input >= 0 && size_t(input) < pictures.size() && !x->img.empty()) pictures[size_t(input)] = {x->img.px.data(), x->img.width, x->img.height};
        const std::vector<float> values =
            shader::valueBlock(*program, compositeShaderValues(*e, *program, lt), W, H, double(lt) / seq.fpsValue(), double(lt));
        out->img = Image(W, H, Image::Uninitialized{});
        float* px = out->img.px.data();
        std::atomic<int64_t> turns{0};
        parallelRows(H, [&](int y0, int y1) { shader::run(*program, pictures, values, W, H, y0, y1, px, o.cancel, &turns); });
        if (turns.load() > shader::frameTurnLimit(W, H)) {
            // (loops past what a frame is given on the CPU: its first input passed on, as for a program that does not
            // compile)
            const Out* passed = nullptr;
            for (const auto& [input, x] : in)
                if (input == 0) passed = x.get();
            out->img = passed ? passed->img : blank();
            out->displayReferred = passed && passed->displayReferred;
            return out;
        }
        out->displayReferred = first && first->displayReferred;  // (its inputs as they come; the lowest linked one's)
        runEffects(out->img, n.effects, 1);
        return out;
    }

    OutPtr mask(const CompositeNode& n, const Out* picture, const Out* matte) {
        auto out = std::make_shared<Out>();
        out->img = picture ? picture->img : blank();
        out->displayReferred = picture && picture->displayReferred;
        const Effect* e = compositeSettings(n);
        std::vector<float> m(size_t(W) * size_t(H), 1.0f);
        if (matte) {
            const int how = e ? int(std::lround(e->p("matte", lt, 0))) : 0;
            const bool luma = how == 1 || how == 3, invert = how >= 2;
            const Image shown = luma ? host.shown(matte->img) : Image();
            const Image& from = luma ? shown : matte->img;
            for (size_t i = 0; i < m.size() && i * 4 + 3 < from.px.size(); ++i) {
                const float* q = &from.px[i * 4];
                const float v = std::clamp(luma ? 0.2126f * q[0] + 0.7152f * q[1] + 0.0722f * q[2] : q[3], 0.0f, 1.0f);
                m[i] = invert ? 1 - v : v;
            }
        }
        if (e && e->enabled && hasMask(*e, lt)) {
            std::shared_ptr<const DepthMap> depth;
            if (needsDepth(*e, lt)) depth = frameDepth(host.shown(out->img), std::string(), -1);
            DepthScope depthScope(depth);
            std::shared_ptr<const ValueMap> people;
            if (needsPersonMatte(*e, lt) && mattingAvailable() && mattingModel().installed()) people = cachedPersonMatte(host.shown(out->img));
            PersonScope personScope(people);
            // (bent with the surface track when it is asked to be, as a node's effects' masks are)
            SurfaceContext surface;
            if (seesSurface(*e)) surface.track = compositeSurfaceTrack(seq, c, &n);
            if (surface.track) surface.mediaSeconds = [this](FrameTime f) { return mediaSeconds(f); };
            const double seconds = surface.track ? mediaSeconds(lt) : -1;
            SurfaceScope surfaceScope(std::move(surface));
            const std::vector<float> shape = effectMatte(*e, lt, out->img, o.scale, seconds);
            for (size_t i = 0; i < m.size() && i < shape.size(); ++i) m[i] *= shape[i];
        }
        for (size_t i = 0; i < m.size() && i * 4 + 3 < out->img.px.size(); ++i)
            for (int k = 0; k < 4; ++k) out->img.px[i * 4 + size_t(k)] *= m[i];
        return out;
    }

    OutPtr track(const CompositeNode& n, const Out* picture) {
        auto out = std::make_shared<Out>();
        out->img = picture ? picture->img : blank();
        out->displayReferred = picture && picture->displayReferred;
        const Clip* f = edit::clipById(seq, n.follow);
        const Effect* e = compositeSettings(n);
        if (!f || !e || out->img.empty()) return out;
        const int follow = int(std::lround(e->p("follow", lt, 2)));
        if (follow == 4) {
            // Carried on the followed clip's surface track: what the picture holds where the surface lay on the track's
            // reference frame drawn where the surface is now (none where it was not tracked).
            const std::shared_ptr<const SurfaceTrack> tr = compositeSurfaceTrack(seq, *f, nullptr);
            const int frame = tr && f->mediaId ? tr->frameAt(f->sourceFrameAt(t) / seq.fpsValue()) : -1;
            const Image src = out->img;
            out->img = blank();
            if (frame >= 0) drawOnSurface(*tr, frame, src, out->img, false);
            return out;
        }
        if (follow == 3) {
            // Through the followed clip's Corner Pin, at that clip's own time.
            for (const Effect& cp : f->effects)
                if (cp.enabled && cp.type == "corner_pin") {
                    applyVideoEffect(cp, t - f->start, out->img, o.scale);
                    break;
                }
            return out;
        }
        CanvasMove now, then;
        const FrameTime ref = c.start + FrameTime(std::lround(e->p("reference", lt, 0)));
        if (!host.placement(*f, t, now) || !host.placement(*f, ref, then)) return out;
        CanvasMove m;
        // Where the followed anchor was lands where it is now, turned and scaled about it as the clip has been since.
        m.ax = then.px, m.ay = then.py;
        m.px = now.px, m.py = now.py;
        if (follow >= 1) {
            m.sx = then.sx != 0 ? now.sx / then.sx : 1;
            m.sy = then.sy != 0 ? now.sy / then.sy : 1;
        }
        if (follow >= 2) m.rot = now.rot - then.rot;
        out->img = host.move(out->img, m);
        return out;
    }

    OutPtr grade(const CompositeNode& n, const Out* picture) {
        auto out = std::make_shared<Out>();
        out->img = picture ? picture->img : blank();
        out->displayReferred = picture && picture->displayReferred;
        if (n.grade.empty()) {
            runEffects(out->img, n.effects);
            return out;
        }
        // As a clip's grade with colour nodes runs: its effects outside the nodes in order, the nodes where the first
        // of theirs is.
        Clip graded;
        graded.id = n.id;
        graded.start = c.start;
        graded.duration = c.duration;
        graded.effects = n.effects;
        graded.grade = n.grade;
        const SceneGrading* sg = currentSceneGrading();
        std::optional<WorkingSpaceScope> working;
        if (sg) working.emplace(sg->linear);
        SlowEffectsScope slow({o.highQuality || o.slowEffects, o.cancel, o.issues});
        bool ran = false;
        auto runGraph = [&] {
            if (!ran) applyGradeGraph(seq, graded, lt, out->img, o.scale, -1);
            ran = true;
        };
        for (const Effect& e : graded.effects) {
            if (e.node) runGraph();
            else if (e.enabled) runEffects(out->img, std::vector<const Effect*>{&e});
        }
        runGraph();
        return out;
    }

    OutPtr render(int key) {
        if (auto it = done.find(key); it != done.end()) return it->second;
        const CompositeNode* n = findCompositeNode(c.composite, key);
        if (!n || rendering.count(key)) return nullptr;
        const std::string k = keyOf(key);
        if (OutPtr found = find(k)) return done[key] = found;
        std::vector<std::pair<int, OutPtr>> in;
        rendering.insert(key);
        for (const CompositeLink* l : inputsOf(key)) in.emplace_back(l->input, render(l->from));
        rendering.erase(key);
        now = n;
        auto inputAt = [&](int input) -> const Out* {
            for (const auto& [i, x] : in)
                if (i == input) return x.get();
            return nullptr;
        };
        OutPtr out;
        if (!n->enabled) {
            if (const Out* first = inputAt(0)) out = std::make_shared<Out>(*first);
            else {
                auto empty = std::make_shared<Out>();
                empty->img = blank();
                out = empty;
            }
        } else if (n->kind == "input") {
            out = input(*n);
        } else if (n->kind == "merge") {
            out = merge(*n, in);
        } else if (n->kind == "mask") {
            out = mask(*n, inputAt(0), inputAt(1));
        } else if (n->kind == "track") {
            out = track(*n, inputAt(0));
        } else if (n->kind == "grade") {
            out = grade(*n, inputAt(0));
        } else if (n->kind == "shader") {
            out = shaderNode(*n, in);
        } else {
            auto x = std::make_shared<Out>();
            const Out* first = inputAt(0);
            x->img = first ? first->img : blank();
            x->displayReferred = first && first->displayReferred;
            if (n->kind == "transform") {
                if (const Effect* e = compositeSettings(*n)) x->img = host.transform(x->img, *e, lt);
                runEffects(x->img, n->effects, 1);
            } else {
                runEffects(x->img, n->effects);  // (a key's keyers, an effect node's effects)
            }
            out = x;
        }
        keep(k, n->id, out, o);
        return done[key] = out;
    }
};

}  // namespace

Clip compositeInputClip(const Clip& c, const CompositeNode& n) { return inputClip(c, n); }

int compositePlateTrack(const Sequence& seq, const Clip& c, const Effect& e, FrameTime lt) {
    if (!e.enabled || e.type != "screen_key" || std::lround(e.p("clean_plate", lt, 0)) != 2) return -1;
    return volumePassTrack(seq, c, int(std::lround(e.p("plate_track", lt, 0))));  // (a V number, 0 the one above, as a pass's)
}

std::vector<int> compositePlateTracks(const Sequence& seq, const Clip& c, FrameTime t, bool hiddenOnly) {
    const FrameTime lt = t - c.start;
    std::vector<int> out;
    for (const CompositeNode& n : c.composite.nodes) {
        if (!n.enabled) continue;
        for (const Effect& e : n.effects)
            if (const int m = compositePlateTrack(seq, c, e, lt);
                m >= 0 && (!hiddenOnly || e.p("plate_hide", lt, 1) > 0.5) && std::find(out.begin(), out.end(), m) == out.end())
                out.push_back(m);
    }
    return out;
}

std::shared_ptr<const SurfaceTrack> compositeSurfaceTrack(const Sequence& seq, const Clip& c, const CompositeNode* n) {
    if (n)
        for (const Effect& e : n->effects)
            if (e.enabled && e.type == "surface_track")
                if (auto tr = cachedSurfaceTrack(e)) return tr;
    for (const Effect* e : gradeChain(seq, c))
        if (e->enabled && e->type == "surface_track")
            if (auto tr = cachedSurfaceTrack(*e)) return tr;
    return nullptr;
}

Image renderCompositeGraph(const Project& p, const Sequence& seq, const Clip& c, FrameTime t, const RenderOptions& o,
                           const CompositeHost& host, bool* displayReferred) {
    const CompositeLink* last = compositeLinkInto(c.composite, 0, 0);
    if (!last) return {};
    const int W = std::max(1, int(std::lround(seq.width * o.scale))), H = std::max(1, int(std::lround(seq.height * o.scale)));
    Renderer r{p, seq, c, t, t - c.start, o, host, W, H};
    r.cacheable = !usesExpressions(p);  // (what they give can depend on what the keys do not cover)
    OutPtr out = r.render(last->from);
    if (!out) return {};
    if (displayReferred) *displayReferred = out->displayReferred;
    return out->img;
}

CompositeCacheStats compositeCacheStats() {
    Kept& k = kept();
    std::lock_guard lock(k.m);
    return {k.rendered, k.reused};
}

uint64_t compositeNodeRenders(Id node) {
    Kept& k = kept();
    std::lock_guard lock(k.m);
    auto it = k.renders.find(node);
    return it == k.renders.end() ? 0 : it->second;
}

void clearCompositeCache() {
    Kept& k = kept();
    std::lock_guard lock(k.m);
    k.entries.clear();
    k.renders.clear();
    k.bytes = 0;
    k.rendered = k.reused = 0;
}

}  // namespace montage
