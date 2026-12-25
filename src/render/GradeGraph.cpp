#include "GradeGraph.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "ColorSpace.h"
#include "Compositor.h"
#include "LutExport.h"
#include "Processing.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/GradeGraph.h"
#include "media/FrameTiming.h"
#include "media/MediaPool.h"

namespace montage {

namespace {

thread_local const Project* tProject = nullptr;
thread_local GradeCaptureScope* tCapture = nullptr;

// What leaves a node: its picture (a splitter's first; its others in `more`) and its key (empty: everywhere, 1).
struct Stream {
    Image pic;
    std::vector<Image> more;
    std::vector<float> key;
    bool hasPic = false;
    // A whole picture where channels were split: from a switched-off splitter (each of its outputs), on through the
    // nodes after it. A combiner takes a whole picture's own channel (R, G or B; Y′, Cb or Cr from its colour), so a
    // splitter switched off leaves the picture as it came, the branches' work done on the whole picture.
    bool whole = false;
};

// A key's value at pixel i (empty: 1).
inline float keyAt(const std::vector<float>& k, size_t i) { return k.empty() ? 1.0f : k[i]; }

std::string effectName(const Effect& e) {
    const EffectInfo* info = findEffectInfo(e.type);
    return info ? info->displayName : e.type;
}

// Y′CbCr as a splitter and combiner reckon it: BT.709's weights, on the working space's code values.
constexpr float kKr = 0.2126f, kKb = 0.0722f, kKg = 1 - kKr - kKb;

// Premultiplied pixels from one space's code values to another's exactly (straight colour through linear light and the
// primaries, as Colour Space Transform does with no display rendering).
void convertStraight(Image& img, const ColorSpace& from, const ColorSpace& to) {
    double m[9];
    primariesMatrix(from.primaries, to.primaries, m);
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* p = img.row(y);
            for (int x = 0; x < img.width; ++x, p += 4) {
                const float a = p[3];
                if (a <= 0.0f) continue;
                const float inv = 1.0f / a;
                double l[3];
                for (int i = 0; i < 3; ++i) l[i] = toLinear(from.transfer, p[i] * inv);
                for (int i = 0; i < 3; ++i) p[i] = float(fromLinear(to.transfer, m[i * 3] * l[0] + m[i * 3 + 1] * l[1] + m[i * 3 + 2] * l[2])) * a;
            }
        }
    });
}

const ColorSpace* spaceLabelled(const std::string& label) {
    for (const ColorSpace& cs : colorSpaces())
        if (cs.label == label) return &cs;
    return nullptr;
}

// A matte node's key: its media's luma or alpha at the clip's time, stretched to w x h (nothing found: no key anywhere).
std::vector<float> matteKey(const Sequence& s, const GradeNode& n, FrameTime lt, int w, int h) {
    const size_t N = size_t(w) * size_t(h);
    std::vector<float> k(N, 0.0f);
    const Project* p = tProject;
    const MediaItem* m = p ? p->findMedia(n.media) : nullptr;
    if (!m || m->path.empty() || (!m->hasVideo && m->kind != MediaKind::Image)) return k;
    const double fps = s.fpsValue() > 0 ? s.fpsValue() : 25;
    const double seconds = m->kind == MediaKind::Image ? 0 : std::max(0.0, (double(lt) + n.offset) / fps);
    const Frame16Ptr f = MediaPool::instance().videoFrame(m->path, pictureMoment(*m, m->path, seconds), w, h);
    if (!f || f->width <= 0 || f->height <= 0) return k;
    const Image img = toImage(*f);
    const bool alpha = n.channel == "alpha";
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const int sy = std::clamp(int((y + 0.5) * img.height / h), 0, img.height - 1);
            for (int x = 0; x < w; ++x) {
                const int sx = std::clamp(int((x + 0.5) * img.width / w), 0, img.width - 1);
                const float* q = img.at(sx, sy);
                const float v = alpha ? q[3] : kKr * q[0] + kKg * q[1] + kKb * q[2];
                k[size_t(y) * size_t(w) + size_t(x)] = std::clamp(v, 0.0f, 1.0f);
            }
        }
    });
    return k;
}

struct Runner {
    const Sequence& s;
    const GradeGraph& root;
    const std::vector<Effect>& effects;
    Id owner;
    FrameTime lt;
    double pixelScale, sourceSeconds;
    const std::function<bool(const Effect&)>& skip;
    bool colourOnly;
    std::vector<std::string>* skipped;
    int W = 0, H = 0;
    size_t N = 0;
    std::map<int, Stream> out;  // (keys are unique through compounds' insides, so one map holds every node's)

    bool capturing() const { return tCapture && tCapture->owner == owner; }

    void capture(int key, const Image& pic) {
        if (capturing()) tCapture->pictures[key] = pic;
    }
    void captureKey(int key, const std::vector<float>& k) {
        if (!capturing()) return;
        Image grey(W, H, Image::Uninitialized{});
        for (size_t i = 0; i < N; ++i) {
            float* p = &grey.px[i * 4];
            p[0] = p[1] = p[2] = keyAt(k, i);
            p[3] = 1;
        }
        tCapture->pictures[key] = std::move(grey);
    }

    // A corrector's effects on `pic`, in its own colour space when it has one.
    void runEffects(int key, Image& pic) {
        std::vector<const Effect*> run;
        for (const Effect* e : gradeNodeEffects(s, root, effects, key)) {
            if (!e->enabled || (skip && skip(*e))) continue;
            if (colourOnly && !isColorOnlyEffect(*e, lt)) {
                if (skipped) skipped->push_back(effectName(*e));
                continue;
            }
            run.push_back(e);
        }
        if (run.empty()) return;
        const ColorSpace& working = currentWorkingSpace();
        const std::string label = gradeNodeSpace(effects, key);
        const ColorSpace* space = label.empty() ? nullptr : spaceLabelled(label);
        if (space && space->id == working.id) space = nullptr;
        if (space) convertStraight(pic, working, *space);
        for (const Effect* e : run) applyVideoEffect(*e, lt, pic, pixelScale, sourceSeconds);
        if (space) convertStraight(pic, *space, working);
    }

    // The graph `g` (the clip's, or a compound's inside) on `source`: its output's picture and the key of the node
    // feeding it.
    Stream runScope(const GradeGraph& g, const Image& source) {
        auto pictureFrom = [&](const GradeLink* l) -> const Image& {
            if (l && l->from) {
                auto it = out.find(l->from);
                if (it != out.end() && it->second.hasPic) {
                    if (l->output <= 0) return it->second.pic;
                    if (size_t(l->output - 1) < it->second.more.size()) return it->second.more[size_t(l->output - 1)];
                }
            }
            return source;
        };
        auto wholeFrom = [&](const GradeLink* l) {
            if (!l || !l->from) return false;
            auto it = out.find(l->from);
            return it != out.end() && it->second.whole;
        };
        auto keyFrom = [&](const GradeLink* l) -> const std::vector<float>* {
            if (!l || !l->from) return nullptr;
            auto it = out.find(l->from);
            return it == out.end() ? nullptr : &it->second.key;
        };
        // A mixer's inputs in order.
        auto inputsOf = [&](int key) {
            std::vector<const GradeLink*> ins;
            for (const GradeLink& l : g.links)
                if (l.to == key) ins.push_back(&l);
            std::sort(ins.begin(), ins.end(), [](const GradeLink* a, const GradeLink* b) { return a->input < b->input; });
            return ins;
        };
        auto fromMatte = [&](const GradeLink* l) {
            const GradeNode* m = l && l->from ? findGradeNode(g, l->from) : nullptr;
            return m && m->kind == "matte" && m->enabled;
        };
        for (int key : gradeOrder(g)) {
            const GradeNode* n = findGradeNode(g, key);
            if (!n) continue;
            Stream st;
            if (n->kind == "corrector") {
                const GradeLink* in = gradeLinkInto(g, key, 0);
                st.pic = pictureFrom(in);
                st.hasPic = true;
                st.whole = wholeFrom(in);
                if (!n->enabled) {
                    capture(key, st.pic);
                    out[key] = std::move(st);
                    continue;
                }
                const Effect* settings = gradeNodeSettings(effects, key);
                const bool on = settings && settings->enabled;
                const GradeLink* kl = gradeLinkInto(g, key, 1);
                if (colourOnly && ((on && (settings->p("mask.shape", lt) > 0.5 || settings->p("mask.depth", lt) > 0.5 || settings->p("mask.volume", lt) > 0.5)) || fromMatte(kl))) {
                    // (a window, depth or matte is about where a colour is, which a LUT cannot hold)
                    if (skipped) skipped->push_back(gradeNodeName(*n));
                    out[key] = std::move(st);
                    continue;
                }
                // Its matte: its own window, qualifier and depth, joined with its key input, by its mix.
                std::vector<float> m = on && hasMask(*settings, lt) ? effectMatte(*settings, lt, st.pic, pixelScale, sourceSeconds) : std::vector<float>{};
                if (kl) {
                    const std::vector<float>* k = keyFrom(kl);
                    const float gain = on ? float(std::clamp(settings->p("key_gain", lt, 100) / 100, 0.0, 1.0)) : 1.0f;
                    const bool invert = on && settings->p("key_invert", lt) > 0.5;
                    const int mode = on ? int(std::lround(settings->p("key_mode", lt))) : 0;
                    std::vector<float> joined(N);
                    for (size_t i = 0; i < N; ++i) {
                        float kin = k ? keyAt(*k, i) : 1.0f;
                        if (invert) kin = 1 - kin;
                        kin *= gain;
                        const float own = keyAt(m, i);
                        joined[i] = mode == 1 ? std::min(1.0f, own + kin) : mode == 2 ? std::max(0.0f, (m.empty() ? 1.0f : own) - kin)
                                  : mode == 3 ? kin : own * kin;
                    }
                    m = std::move(joined);
                }
                const double mix = on ? std::clamp(settings->p("mix", lt, 100) / 100, 0.0, 1.0) : 1.0;
                if (mix < 1) {
                    if (m.empty()) m.assign(N, 1.0f);
                    for (float& v : m) v *= float(mix);
                }
                if (on && settings->p("mask.show", lt) > 0.5) {
                    // The node's matte as grey, as an effect's Show Mask does.
                    for (size_t i = 0; i < N; ++i) {
                        float* p = &st.pic.px[i * 4];
                        p[0] = p[1] = p[2] = keyAt(m, i) * p[3];
                    }
                    st.key = std::move(m);
                    capture(key, st.pic);
                    out[key] = std::move(st);
                    continue;
                }
                if (m.empty()) {
                    runEffects(key, st.pic);
                } else {
                    const Image before = st.pic;
                    runEffects(key, st.pic);
                    for (size_t i = 0; i < N; ++i) {
                        float* p = &st.pic.px[i * 4];
                        const float* o = &before.px[i * 4];
                        for (int ch = 0; ch < 4; ++ch) p[ch] = o[ch] + (p[ch] - o[ch]) * m[i];
                    }
                }
                st.key = std::move(m);
                capture(key, st.pic);
            } else if (n->kind == "key_mixer") {
                // Its keys added (where any of them is); none: no key (everywhere).
                const std::vector<const GradeLink*> ins = inputsOf(key);
                std::vector<float> k(ins.empty() ? 0 : N, 0.0f);
                for (const GradeLink* l : ins) {
                    const std::vector<float>* in = keyFrom(l);
                    for (size_t i = 0; i < N; ++i) k[i] = std::min(1.0f, k[i] + (in ? keyAt(*in, i) : 1.0f));
                }
                st.key = std::move(k);
                captureKey(key, st.key);
            } else if (n->kind == "matte") {
                // Its media's key (switched off, or for a LUT: none, everywhere).
                if (n->enabled && !colourOnly) st.key = matteKey(s, *n, lt, W, H);
                captureKey(key, st.key);
            } else if (n->kind == "splitter") {
                // Each channel a grey picture (Y′CbCr: the colour differences about a half grey), alpha kept.
                const Image& in = pictureFrom(gradeLinkInto(g, key, 0));
                st.hasPic = true;
                if (!n->enabled) {
                    st.pic = in;
                    st.more = {in, in};
                    st.whole = true;
                } else {
                    const bool ycc = gradeChannels(*n) == "ycbcr";
                    Image ch[3] = {Image(W, H, Image::Uninitialized{}), Image(W, H, Image::Uninitialized{}), Image(W, H, Image::Uninitialized{})};
                    for (size_t i = 0; i < N; ++i) {
                        const float* p = &in.px[i * 4];
                        const float a = p[3], inv = a > 0 ? 1 / a : 0;
                        float v[3] = {p[0] * inv, p[1] * inv, p[2] * inv};
                        if (ycc) {
                            const float y = kKr * v[0] + kKg * v[1] + kKb * v[2];
                            const float cb = (v[2] - y) / (2 * (1 - kKb)), cr = (v[0] - y) / (2 * (1 - kKr));
                            v[0] = y, v[1] = cb + 0.5f, v[2] = cr + 0.5f;
                        }
                        for (int c = 0; c < 3; ++c) {
                            float* d = &ch[c].px[i * 4];
                            d[0] = d[1] = d[2] = a > 0 ? v[c] * a : p[c];
                            d[3] = a;
                        }
                    }
                    st.pic = std::move(ch[0]);
                    st.more = {std::move(ch[1]), std::move(ch[2])};
                }
                capture(key, st.pic);
            } else if (n->kind == "combiner") {
                // Each input gives its channel (R, G, B, or Y′, Cb, Cr from its grey); the first its alpha.
                const Image* in[3];
                bool whole[3];
                for (int c = 0; c < 3; ++c) {
                    in[c] = &pictureFrom(gradeLinkInto(g, key, c));
                    whole[c] = wholeFrom(gradeLinkInto(g, key, c));
                }
                st.hasPic = true;
                if (!n->enabled) {
                    // Switched off: the picture its splitter took (found back along its first input through the
                    // correctors and compounds between), so the split's work is left out and the picture passes as it
                    // came; with no splitter before it, its first input.
                    st.pic = *in[0];
                    const GradeLink* l = gradeLinkInto(g, key, 0);
                    for (int steps = 0; l && l->from && steps <= int(g.nodes.size()); ++steps) {
                        const GradeNode* up = findGradeNode(g, l->from);
                        if (!up) break;
                        if (up->kind == "splitter") {
                            st.pic = pictureFrom(gradeLinkInto(g, up->key, 0));
                            st.whole = wholeFrom(gradeLinkInto(g, up->key, 0));
                            break;
                        }
                        if (up->kind != "corrector" && up->kind != "compound") break;
                        l = gradeLinkInto(g, up->key, 0);
                    }
                } else {
                    const bool ycc = gradeChannels(*n) == "ycbcr";
                    st.pic = Image(W, H, Image::Uninitialized{});
                    for (size_t i = 0; i < N; ++i) {
                        float v[3];
                        for (int c = 0; c < 3; ++c) {
                            const float* p = &in[c]->px[i * 4];
                            const float inv = p[3] > 0 ? 1 / p[3] : 0;
                            if (!ycc) {
                                v[c] = p[c] * inv;
                            } else if (!whole[c]) {
                                v[c] = (kKr * p[0] + kKg * p[1] + kKb * p[2]) * inv;  // (a channel's grey)
                            } else {
                                // (a whole picture: its own Y′, Cb or Cr, the colour differences about a half grey)
                                const float y = kKr * p[0] + kKg * p[1] + kKb * p[2];
                                v[c] = (c == 0 ? y : c == 1 ? (p[2] - y) / (2 * (1 - kKb)) + 0.5f * p[3] : (p[0] - y) / (2 * (1 - kKr)) + 0.5f * p[3]) * inv;
                            }
                        }
                        if (ycc) {
                            const float y = v[0], cb = v[1] - 0.5f, cr = v[2] - 0.5f;
                            const float r = y + 2 * (1 - kKr) * cr, b = y + 2 * (1 - kKb) * cb;
                            v[0] = r, v[1] = (y - kKr * r - kKb * b) / kKg, v[2] = b;
                        }
                        const float a = in[0]->px[i * 4 + 3];
                        float* d = &st.pic.px[i * 4];
                        for (int c = 0; c < 3; ++c) d[c] = v[c] * a;
                        d[3] = a;
                    }
                }
                capture(key, st.pic);
            } else if (n->kind == "compound") {
                // Its inside on its picture; its key the key of the node its inside's output takes.
                const Image& in = pictureFrom(gradeLinkInto(g, key, 0));
                const bool wholeIn = wholeFrom(gradeLinkInto(g, key, 0));
                if (!n->enabled) {
                    st.pic = in;
                    st.hasPic = true;
                } else {
                    st = runScope(n->inner, in);
                }
                st.whole = wholeIn;
                capture(key, st.pic);
            } else {
                // Parallel: each branch where its key is, else their average. Layer: each over the ones before it, with its
                // blend mode, where its key is.
                const std::vector<const GradeLink*> ins = inputsOf(key);
                st.hasPic = true;
                if (ins.empty() || !n->enabled) {
                    // (switched off: its first input as it comes, with its key)
                    const GradeLink* first = ins.empty() ? nullptr : ins.front();
                    st.pic = pictureFrom(first);
                    st.whole = wholeFrom(first);
                    if (first && first->from)
                        if (auto it = out.find(first->from); it != out.end()) st.key = it->second.key;
                    capture(key, st.pic);
                    out[key] = std::move(st);
                    continue;
                }
                std::vector<const Image*> pics;
                std::vector<const std::vector<float>*> keys;
                for (const GradeLink* l : ins) {
                    pics.push_back(&pictureFrom(l));
                    auto it = l->from ? out.find(l->from) : out.end();
                    keys.push_back(it == out.end() ? nullptr : &it->second.key);
                }
                st.pic = *pics.front();
                st.whole = std::all_of(ins.begin(), ins.end(), [&](const GradeLink* l) { return wholeFrom(l); });
                // Its key, for an outside node or a key mixer: where any input's is (an input straight from the picture
                // coming in changes nothing, so adds none; a node with no key of its own makes it everywhere).
                {
                    bool everywhere = false;
                    for (size_t j = 0; j < keys.size(); ++j) everywhere = everywhere || (ins[j]->from && (!keys[j] || keys[j]->empty()));
                    if (!everywhere) {
                        st.key.assign(N, 0.0f);
                        for (size_t j = 0; j < keys.size(); ++j)
                            if (ins[j]->from)
                                for (size_t i = 0; i < N; ++i) st.key[i] = std::min(1.0f, st.key[i] + (*keys[j])[i]);
                    }
                }
                if (n->kind == "parallel") {
                    for (size_t i = 0; i < N; ++i) {
                        float sum[4] = {0, 0, 0, 0}, mean[4] = {0, 0, 0, 0}, w = 0;
                        for (size_t j = 0; j < pics.size(); ++j) {
                            const float* p = &pics[j]->px[i * 4];
                            const float wj = keys[j] ? keyAt(*keys[j], i) : 1.0f;
                            for (int ch = 0; ch < 4; ++ch) sum[ch] += p[ch] * wj, mean[ch] += p[ch];
                            w += wj;
                        }
                        float* d = &st.pic.px[i * 4];
                        for (int ch = 0; ch < 4; ++ch) d[ch] = w > 1e-6f ? sum[ch] / w : mean[ch] / float(pics.size());
                    }
                } else {
                    for (size_t j = 1; j < pics.size(); ++j) {
                        const int mode = blendModeIndex(j - 1 < n->blend.size() ? n->blend[j - 1] : "normal");
                        for (size_t i = 0; i < N; ++i) {
                            float* d = &st.pic.px[i * 4];
                            const float* b = &pics[j]->px[i * 4];
                            const float w = keys[j] ? keyAt(*keys[j], i) : 1.0f;
                            if (w <= 0) continue;
                            // (straight colour under the picture's own alpha: the branches come from one picture)
                            const float a = d[3], ab = b[3];
                            const float ia = a > 0 ? 1 / a : 0, ib = ab > 0 ? 1 / ab : 0;
                            for (int ch = 0; ch < 3; ++ch) {
                                const float cb = d[ch] * ia, cs = b[ch] * ib;
                                d[ch] = (cb + (blendModeChannel(mode, cb, cs) - cb) * w) * a;
                            }
                        }
                    }
                }
                capture(key, st.pic);
            }
            out[key] = std::move(st);
        }
        Stream result;
        const GradeLink* last = gradeLinkInto(g, 0, 0);
        result.pic = pictureFrom(last);
        result.hasPic = true;
        if (last && last->from)
            if (auto it = out.find(last->from); it != out.end()) result.key = it->second.key;
        return result;
    }
};

}  // namespace

GradeProjectScope::GradeProjectScope(const Project* p) : previous_(tProject) { tProject = p; }
GradeProjectScope::~GradeProjectScope() { tProject = previous_; }

GradeCaptureScope::GradeCaptureScope(Id o) : owner(o), previous_(tCapture) { tCapture = this; }
GradeCaptureScope::~GradeCaptureScope() { tCapture = previous_; }

void applyGradeGraph(const Sequence& s, const Clip& c, FrameTime lt, Image& img, double pixelScale, double sourceSeconds,
                     const std::function<bool(const Effect&)>& skip, bool colourOnly, std::vector<std::string>* skipped) {
    applyGradeGraph(s, c.grade, c.effects, c.id, lt, img, pixelScale, sourceSeconds, skip, colourOnly, skipped);
}

void applyGradeGraph(const Sequence& s, const GradeGraph& g, const std::vector<Effect>& effects, Id owner, FrameTime lt, Image& img,
                     double pixelScale, double sourceSeconds, const std::function<bool(const Effect&)>& skip, bool colourOnly,
                     std::vector<std::string>* skipped) {
    if (g.empty() || img.empty() || !validGrade(g)) return;
    Runner run{s, g, effects, owner, lt, pixelScale, sourceSeconds, skip, colourOnly, skipped,
               img.width, img.height, size_t(img.width) * size_t(img.height), {}};
    // A plain chain with nothing limiting its nodes (or showing a node's key): each node's effects in turn, in place.
    if (serialGrade(g)) {
        bool plain = true;
        for (const GradeNode& n : g.nodes) {
            const Effect* st = gradeNodeSettings(effects, n.key);
            if (st && st->enabled && (hasMask(*st, lt) || st->p("mix", lt, 100) < 100 || st->p("mask.show", lt) > 0.5)) plain = false;
        }
        if (plain) {
            for (int key : gradeOrder(g)) {
                if (const GradeNode* n = findGradeNode(g, key); n && n->enabled) run.runEffects(key, img);
                run.capture(key, img);
            }
            return;
        }
    }
    Stream result = run.runScope(g, img);
    img = std::move(result.pic);
    // The clip's alpha times the key linked to the output's alpha.
    if (const GradeLink* a = gradeLinkInto(g, 0, 1); a && a->from && !colourOnly)
        if (auto it = run.out.find(a->from); it != run.out.end() && !it->second.key.empty() && it->second.key.size() == run.N)
            for (size_t i = 0; i < run.N; ++i) {
                const float k = std::clamp(it->second.key[i], 0.0f, 1.0f);
                float* p = &img.px[i * 4];
                for (int ch = 0; ch < 4; ++ch) p[ch] *= k;
            }
}

std::map<int, Image> gradeNodeThumbnails(const Project& p, const Sequence& seq, Id clip, Id owner, FrameTime t, int width) {
    int track = -1;
    const Clip* c = nullptr;
    for (size_t i = 0; i < seq.videoTracks.size() && !c; ++i)
        for (const Clip& k : seq.videoTracks[i].clips)
            if (k.id == clip) c = &k, track = int(i);
    if (!c || seq.width <= 0 || width <= 0) return {};
    RenderOptions o;
    o.scale = std::min(1.0, double(width) / seq.width);
    o.soloVideoTrack = track;
    GradeCaptureScope capture(owner);
    renderSequenceFrame(p, seq, std::clamp(t, c->start, c->start + std::max<FrameTime>(c->duration, 1) - 1), o);
    std::map<int, Image> shown = std::move(capture.pictures);
    for (auto& [key, img] : shown) convertColor(img, sequenceColorSpace(seq), rec709Space());
    return shown;
}

}  // namespace montage
