// The network's layers follow Video Depth Anything Small as scripts/gen-vda-graph.py transcribes it (video_depth_anything/
// dinov2.py, dpt.py, dpt_temporal.py, util/blocks.py and motion_module/ at DepthAnything/Video-Depth-Anything, Copyright
// (2025) Bytedance Ltd. and/or its affiliates, licensed under the Apache License, Version 2.0 (LICENSES/Apache-2.0.txt);
// modified: rewritten as GPU compute steps for Montage.
#include "VideoDepthGpu.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include "GpuCompositor.h"

namespace montage {

namespace {

using Values = std::shared_ptr<const std::vector<float>>;

constexpr int kWindow = 32;
constexpr int kChannels[4] = {48, 96, 192, 384};
constexpr int kDim = 384, kHeads = 6, kFeatures = 64;

std::atomic<bool> gTiled{true};  // (the tiled steps, gpunet.comp's 13 and 14, for the convolutions and linear layers)

// A program built step by step. Working buffers are named from kWorking up until the program is finished (the constants'
// count is known only then); one no step needs any more is used again for a later step's output of a size it holds.
class Builder {
public:
    static constexpr int kWorking = 1 << 24;
    int constant(const Values& v) {
        auto it = index_.find(v.get());
        if (it != index_.end()) return it->second;
        const int k = int(program_.constants.size());
        program_.constants.push_back(v);
        index_[v.get()] = k;
        return k;
    }
    int buffer(size_t floats) {
        for (size_t i = 0; i < free_.size(); ++i)
            if (sizes_[size_t(free_[i] - kWorking)] >= floats) {
                const int b = free_[i];
                free_.erase(free_.begin() + std::ptrdiff_t(i));
                return b;
            }
        sizes_.push_back(floats);
        return kWorking + int(sizes_.size()) - 1;
    }
    // A buffer kept from reuse (an input or output of the run): not let go.
    int pinned(size_t floats) {
        sizes_.push_back(floats);
        pinned_.push_back(kWorking + int(sizes_.size()) - 1);
        return pinned_.back();
    }
    void let(int b) {
        if (b >= kWorking && std::find(pinned_.begin(), pinned_.end(), b) == pinned_.end() &&
            std::find(free_.begin(), free_.end(), b) == free_.end())
            free_.push_back(b);
    }
    // One step: its output made here (of `floats`; pinned where `kept`, a run's output, read back whole), its inputs
    // a, b, c (-1 none), `threads`, its settings p[1..3].
    int step(int op, size_t threads, size_t floats, int a, int b, int c, std::initializer_list<float> p, bool kept = false) {
        const int out = kept ? pinned(floats) : buffer(floats);
        gpu::NetStep s;
        s.op = op, s.a = a, s.b = b, s.c = c, s.out = out, s.threads = threads;
        std::copy(p.begin(), p.end(), s.p + 4);
        program_.steps.push_back(s);
        return out;
    }
    int whereIs(int b) const { return b >= kWorking ? int(program_.constants.size()) + (b - kWorking) : b; }
    gpu::NetProgram finish() {
        auto at = [&](int b) { return b < 0 ? -1 : whereIs(b); };
        for (gpu::NetStep& s : program_.steps) s.a = at(s.a), s.b = at(s.b), s.c = at(s.c), s.out = at(s.out);
        program_.buffers = sizes_;
        return std::move(program_);
    }

private:
    gpu::NetProgram program_;
    std::map<const std::vector<float>*, int> index_;
    std::vector<size_t> sizes_;
    std::vector<int> free_, pinned_;
};

float whole(int v) { return gpu::NetStep::whole(v); }

// PyTorch's bicubic (A = -0.75, edges clamped) from n_in to n_out samples at scale (n_out + 0.1) / n_in, as a matrix
// [n_out][n_in], in float as the graph works it out (cubic_weights in scripts/gen-vda-graph.py).
std::vector<float> cubicWeights(int out, int in) {
    const float a = -0.75f;
    const float scale = (float(out - 1) + 1.1f) / float(in);
    std::vector<float> m(size_t(out) * size_t(in), 0.0f);
    for (int i = 0; i < out; ++i) {
        const float src = (float(i) + 0.5f) / scale - 0.5f;
        const float x0 = std::floor(src), t = src - x0;
        for (int k = 0; k < 4; ++k) {
            const float d = std::fabs(t - float(k - 1));
            const float w = d <= 1 ? ((a + 2) * d - (a + 3)) * d * d + 1 : ((a * d - 5 * a) * d + 8 * a) * d - 4 * a;
            const int idx = std::clamp(int(x0) + k - 1, 0, in - 1);
            m[size_t(i) * size_t(in) + size_t(idx)] += w;
        }
    }
    return m;
}

class GpuStages : public VideoDepthStages {
public:
    std::map<std::string, VideoDepthTensor> weights;

    bool tooLarge() const override { return tooLarge_; }

    // A weight by its name, of the shape given; where the graphs hold one tensor for several equal ones (the temporal
    // modules' positions, and only those: a layer's own weights are never another layer's), another of the same name
    // but its numbers and of that shape. Null where there is none.
    Values weight(const std::string& name, std::vector<int64_t> dims, std::string* error) {
        auto it = weights.find(name);
        static const std::string shared = ".pos_encoder.pe";
        if (it == weights.end() && name.size() > shared.size() && name.compare(name.size() - shared.size(), shared.size(), shared) == 0) {
            const std::string pattern = withoutNumbers(name);
            for (auto i = weights.begin(); i != weights.end(); ++i)
                if (i->second.dims == dims && withoutNumbers(i->first) == pattern) {
                    it = i;
                    break;
                }
        }
        if (it == weights.end() || it->second.dims != dims) {
            if (error) *error = "the video depth model has no weight " + name + " of the expected shape";
            return nullptr;
        }
        return it->second.values;
    }

    bool encode(const float* frames, int n, int h, int w, std::vector<float> (&layers)[4], std::string* error) override {
        std::string why;
        Builder b;
        const int hw = h * w, tokens = 1 + hw;
        const size_t pixels = size_t(14 * h) * size_t(14 * w);
        const int in = b.pinned(size_t(n) * 3 * pixels);
        const std::string pre = "net.pretrained.";
        auto W = [&](const std::string& name, std::vector<int64_t> dims) { return weight(name, std::move(dims), &why); };
        Values patchW = W(pre + "patch_embed.proj.weight", {kDim, 3, 14, 14}), patchB = W(pre + "patch_embed.proj.bias", {kDim});
        Values cls = W(pre + "cls_token", {1, 1, kDim});
        Values pos = positions(h, w, &why);
        Values normW = W(pre + "norm.weight", {kDim}), normB = W(pre + "norm.bias", {kDim});
        if (!patchW || !patchB || !cls || !pos || !normW || !normB) return fail(error, why);
        int x = conv(b, in, n, 3, 14 * h, 14 * w, kDim, 14, 14, 0, patchW, patchB, 0);
        const size_t rows = size_t(n) * size_t(tokens), tokenFloats = rows * kDim;
        const int t0 = b.step(7, tokenFloats, tokenFloats, x, b.constant(cls), b.constant(pos), {0, whole(hw), whole(kDim), 0});
        b.let(x);
        x = t0;
        int out[4] = {-1, -1, -1, -1}, taken = 0;
        for (int i = 0; i < 12; ++i) {
            const std::string blk = pre + "blocks." + std::to_string(i) + ".";
            Values n1w = W(blk + "norm1.weight", {kDim}), n1b = W(blk + "norm1.bias", {kDim});
            Values qkvW = W(blk + "attn.qkv.weight", {3 * kDim, kDim}), qkvB = W(blk + "attn.qkv.bias", {3 * kDim});
            Values projW = W(blk + "attn.proj.weight", {kDim, kDim}), projB = W(blk + "attn.proj.bias", {kDim});
            Values ls1 = W(blk + "ls1.gamma", {kDim}), ls2 = W(blk + "ls2.gamma", {kDim});
            Values n2w = W(blk + "norm2.weight", {kDim}), n2b = W(blk + "norm2.bias", {kDim});
            Values fc1W = W(blk + "mlp.fc1.weight", {4 * kDim, kDim}), fc1B = W(blk + "mlp.fc1.bias", {4 * kDim});
            Values fc2W = W(blk + "mlp.fc2.weight", {kDim, 4 * kDim}), fc2B = W(blk + "mlp.fc2.bias", {kDim});
            if (!n1w || !n1b || !qkvW || !qkvB || !projW || !projB || !ls1 || !ls2 || !n2w || !n2b || !fc1W || !fc1B || !fc2W || !fc2B)
                return fail(error, why);
            // x + ls1 attn(norm1 x), then + ls2 mlp(norm2 x)
            int y = layerNorm(b, x, rows, kDim, n1w, n1b, 1e-6f);
            const int q = linear(b, y, rows, kDim, kDim, qkvW, qkvB, 0, 0), k = linear(b, y, rows, kDim, kDim, qkvW, qkvB, kDim, kDim),
                      v = linear(b, y, rows, kDim, kDim, qkvW, qkvB, 2 * kDim, 2 * kDim);
            b.let(y);
            const int d = kDim / kHeads;
            const int o = attention(b, q, k, v, tokenFloats, n, tokens, kHeads, d, tokens * kDim, kDim);
            b.let(q), b.let(k), b.let(v);
            int a = linear(b, o, rows, kDim, kDim, projW, projB);
            b.let(o);
            const int x1 = b.step(6, tokenFloats, tokenFloats, x, a, b.constant(ls1), {0, whole(1), whole(kDim), 0});
            b.let(a), b.let(x);
            y = layerNorm(b, x1, rows, kDim, n2w, n2b, 1e-6f);
            const int hidden = linear(b, y, rows, kDim, 4 * kDim, fc1W, fc1B);
            b.let(y);
            const int g = b.step(6, rows * 4 * kDim, rows * 4 * kDim, hidden, -1, -1, {0, whole(2), whole(1), 0});
            b.let(hidden);
            a = linear(b, g, rows, 4 * kDim, kDim, fc2W, fc2B);
            b.let(g);
            x = b.step(6, tokenFloats, tokenFloats, x1, a, b.constant(ls2), {0, whole(1), whole(kDim), 0});
            b.let(a), b.let(x1);
            if (i == 2 || i == 5 || i == 8 || i == 11) {
                // the tokens normed, the class token dropped, as a picture [n, 384, h, w], projected
                const int normed = layerNorm(b, x, rows, kDim, normW, normB, 1e-6f);
                const size_t picture = size_t(n) * kDim * size_t(hw);
                const int grid = b.step(8, picture, picture, normed, -1, -1, {0, whole(hw), whole(kDim), 0});
                b.let(normed);
                const std::string p = "net.head.projects." + std::to_string(taken) + ".";
                const int c = kChannels[taken];
                Values pw = W(p + "weight", {c, kDim, 1, 1}), pb = W(p + "bias", {c});
                if (!pw || !pb) return fail(error, why);
                out[taken] = conv(b, grid, n, kDim, h, w, c, 1, 1, 0, pw, pb, 0, true);
                b.let(grid);
                ++taken;
            }
        }
        b.let(x);
        int where[4];
        for (int k = 0; k < 4; ++k) where[k] = b.whereIs(out[k]);
        const int input = b.whereIs(in);
        gpu::NetProgram program = b.finish();
        for (int k = 0; k < 4; ++k) layers[k].resize(size_t(n) * size_t(kChannels[k]) * size_t(hw));
        return run(program, {{input, frames}},
                   {{where[0], layers[0].data()}, {where[1], layers[1].data()}, {where[2], layers[2].data()}, {where[3], layers[3].data()}},
                   error);
    }

    bool temporal(const float* layer3, const float* layer4, int h, int w, std::vector<float>& path3, std::string* error) override {
        std::string why;
        Builder b;
        const int hw = h * w;
        const int in3 = b.pinned(size_t(kWindow) * kChannels[2] * size_t(hw)), in4 = b.pinned(size_t(kWindow) * kChannels[3] * size_t(hw));
        const std::string head = "net.head.", s = head + "scratch.";
        auto W = [&](const std::string& name, std::vector<int64_t> dims) { return weight(name, std::move(dims), &why); };
        Values rn3 = W(s + "layer3_rn.weight", {kFeatures, kChannels[2], 3, 3}), rn4 = W(s + "layer4_rn.weight", {kFeatures, kChannels[3], 3, 3});
        Values r4w = W(head + "resize_layers.3.weight", {kChannels[3], kChannels[3], 3, 3}), r4b = W(head + "resize_layers.3.bias", {kChannels[3]});
        if (!rn3 || !rn4 || !r4w || !r4b) return fail(error, why);
        // l3 = layer3_rn(motion 0 (layer3)); l4 = layer4_rn(motion 1 (resize_layers 3 (layer4)))
        int m = motion(b, 0, in3, kChannels[2], hw, why);
        if (m < 0) return fail(error, why);
        const int l3 = conv(b, m, kWindow, kChannels[2], h, w, kFeatures, 3, 1, 1, rn3, nullptr, 0);
        b.let(m);
        const int h2 = (h - 1) / 2 + 1, w2 = (w - 1) / 2 + 1;
        const int r4 = conv(b, in4, kWindow, kChannels[3], h, w, kChannels[3], 3, 2, 1, r4w, r4b, 0);
        m = motion(b, 1, r4, kChannels[3], h2 * w2, why);
        if (m < 0) return fail(error, why);
        b.let(r4);
        const int l4 = conv(b, m, kWindow, kChannels[3], h2, w2, kFeatures, 3, 1, 1, rn4, nullptr, 0);
        b.let(m);
        // path4 = motion 2 (refinenet4(l4) at l3's size); path3 = motion 3 (refinenet3(path4, l3) at twice that)
        int p = fusion(b, 4, l4, -1, kWindow, h2, w2, h, w, why);
        if (p < 0) return fail(error, why);
        b.let(l4);
        m = motion(b, 2, p, kFeatures, hw, why);
        if (m < 0) return fail(error, why);
        b.let(p);
        p = fusion(b, 3, m, l3, kWindow, h, w, 2 * h, 2 * w, why);
        if (p < 0) return fail(error, why);
        b.let(m), b.let(l3);
        const int out = motion(b, 3, p, kFeatures, 4 * hw, why, true);
        if (out < 0) return fail(error, why);
        const int a = b.whereIs(in3), c = b.whereIs(in4), o = b.whereIs(out);
        gpu::NetProgram program = b.finish();
        path3.resize(size_t(kWindow) * kFeatures * size_t(hw) * 4);
        return run(program, {{a, layer3}, {c, layer4}}, {{o, path3.data()}}, error);
    }

    bool decode(const float* path3, const float* layer2, const float* layer1, int n, int h, int w, std::vector<float>& depth,
                std::string* error) override {
        std::string why;
        Builder b;
        const int hw = h * w;
        const int p3 = b.pinned(size_t(n) * kFeatures * size_t(hw) * 4), in2 = b.pinned(size_t(n) * kChannels[1] * size_t(hw)),
                  in1 = b.pinned(size_t(n) * kChannels[0] * size_t(hw));
        const std::string head = "net.head.", s = head + "scratch.";
        auto W = [&](const std::string& name, std::vector<int64_t> dims) { return weight(name, std::move(dims), &why); };
        Values r0w = W(head + "resize_layers.0.weight", {kChannels[0], kChannels[0], 4, 4}), r0b = W(head + "resize_layers.0.bias", {kChannels[0]});
        Values r1w = W(head + "resize_layers.1.weight", {kChannels[1], kChannels[1], 2, 2}), r1b = W(head + "resize_layers.1.bias", {kChannels[1]});
        Values rn1 = W(s + "layer1_rn.weight", {kFeatures, kChannels[0], 3, 3}), rn2 = W(s + "layer2_rn.weight", {kFeatures, kChannels[1], 3, 3});
        Values o1w = W(s + "output_conv1.weight", {kFeatures / 2, kFeatures, 3, 3}), o1b = W(s + "output_conv1.bias", {kFeatures / 2});
        Values o2w = W(s + "output_conv2.0.weight", {32, kFeatures / 2, 3, 3}), o2b = W(s + "output_conv2.0.bias", {32});
        Values o3w = W(s + "output_conv2.2.weight", {1, 32, 1, 1}), o3b = W(s + "output_conv2.2.bias", {1});
        if (!r0w || !r0b || !r1w || !r1b || !rn1 || !rn2 || !o1w || !o1b || !o2w || !o2b || !o3w || !o3b) return fail(error, why);
        // l1 = layer1_rn(resize_layers 0 (layer1)), l2 = layer2_rn(resize_layers 1 (layer2))
        int t = convT(b, in1, n, kChannels[0], h, w, kChannels[0], 4, r0w, r0b);
        const int l1 = conv(b, t, n, kChannels[0], 4 * h, 4 * w, kFeatures, 3, 1, 1, rn1, nullptr, 0);
        b.let(t);
        t = convT(b, in2, n, kChannels[1], h, w, kChannels[1], 2, r1w, r1b);
        const int l2 = conv(b, t, n, kChannels[1], 2 * h, 2 * w, kFeatures, 3, 1, 1, rn2, nullptr, 0);
        b.let(t);
        // path2 = refinenet2(path3, l2) at l1's size, path1 = refinenet1(path2, l1) at twice that
        const int p2 = fusion(b, 2, p3, l2, n, 2 * h, 2 * w, 4 * h, 4 * w, why);
        if (p2 < 0) return fail(error, why);
        b.let(l2);
        const int p1 = fusion(b, 1, p2, l1, n, 4 * h, 4 * w, 8 * h, 8 * w, why);
        if (p1 < 0) return fail(error, why);
        b.let(p2), b.let(l1);
        // output_conv1, resized to the picture, output_conv2 (3 x 3, ReLU, 1 x 1, ReLU)
        t = conv(b, p1, n, kFeatures, 8 * h, 8 * w, kFeatures / 2, 3, 1, 1, o1w, o1b, 0);
        b.let(p1);
        const int H = 14 * h, Wd = 14 * w;
        const size_t resized = size_t(n) * (kFeatures / 2) * size_t(H) * size_t(Wd);
        const int r = b.step(2, resized, resized, t, -1, -1, {0, whole(8 * h), whole(8 * w), 0, 0, 0, 0, 0, whole(H), whole(Wd), 0, 0});
        b.let(t);
        t = conv(b, r, n, kFeatures / 2, H, Wd, 32, 3, 1, 1, o2w, o2b, 4);
        b.let(r);
        const int d = conv(b, t, n, 32, H, Wd, 1, 1, 1, 0, o3w, o3b, 4, true);
        const int a = b.whereIs(p3), c = b.whereIs(in2), e = b.whereIs(in1), o = b.whereIs(d);
        gpu::NetProgram program = b.finish();
        depth.resize(size_t(n) * size_t(H) * size_t(Wd));
        return run(program, {{a, path3}, {c, layer2}, {e, layer1}}, {{o, depth.data()}}, error);
    }

private:
    std::mutex mutex_;
    std::map<std::pair<int, int>, Values> positions_;  // (by the patches' grid)
    std::map<int, Values> groupNorms_;                // (each temporal module's scale and shift together)
    std::atomic<bool> tooLarge_{false};

    bool fail(std::string* error, const std::string& why) {
        tooLarge_ = false;
        if (error) *error = why;
        return false;
    }
    static std::string withoutNumbers(const std::string& name) {
        std::string out;
        bool digits = false;
        for (char c : name) {
            const bool d = c >= '0' && c <= '9';
            if (!d) out += c;
            else if (!digits) out += '#';
            digits = d;
        }
        return out;
    }
    bool run(const gpu::NetProgram& program, const std::vector<std::pair<int, const float*>>& inputs,
             const std::vector<std::pair<int, float*>>& outputs, std::string* error) {
        tooLarge_ = false;
        if (gpu::runNet(program, inputs, outputs, error)) return true;
        const size_t limit = gpu::storageBufferLimit() / sizeof(float);
        tooLarge_ = limit > 0 && (std::any_of(program.buffers.begin(), program.buffers.end(), [&](size_t n) { return n > limit; }) ||
                                  std::any_of(program.constants.begin(), program.constants.end(), [&](const Values& v) { return v && v->size() > limit; }));
        return false;
    }

    // The positions for an h x w grid of patches: the class token's, then the 37 x 37 grid's resized (rows, then columns;
    // as it is where both are 37).
    Values positions(int h, int w, std::string* error) {
        std::lock_guard lock(mutex_);
        if (auto it = positions_.find({h, w}); it != positions_.end()) return it->second;
        const Values pe = weight("net.pretrained.pos_embed", {1, 1370, kDim}, error);
        if (!pe) return nullptr;
        constexpr int n = 37;
        const bool same = h == n && w == n;
        const std::vector<float> rows = cubicWeights(h, n), cols = cubicWeights(w, n);
        std::vector<float> byRows(size_t(h) * n * kDim, 0.0f);  // [h][37][C]
        for (int r = 0; r < h; ++r)
            for (int i = 0; i < n; ++i) {
                const float k = same ? (r == i ? 1.0f : 0.0f) : rows[size_t(r) * n + size_t(i)];
                if (k == 0) continue;
                for (int j = 0; j < n; ++j)
                    for (int c = 0; c < kDim; ++c)
                        byRows[(size_t(r) * n + size_t(j)) * kDim + size_t(c)] += k * (*pe)[(1 + size_t(i) * n + size_t(j)) * kDim + size_t(c)];
            }
        auto out = std::make_shared<std::vector<float>>(size_t(1 + h * w) * kDim, 0.0f);
        std::copy(pe->begin(), pe->begin() + kDim, out->begin());
        for (int r = 0; r < h; ++r)
            for (int sx = 0; sx < w; ++sx)
                for (int j = 0; j < n; ++j) {
                    const float k = same ? (sx == j ? 1.0f : 0.0f) : cols[size_t(sx) * n + size_t(j)];
                    if (k == 0) continue;
                    for (int c = 0; c < kDim; ++c)
                        (*out)[(1 + size_t(r) * size_t(w) + size_t(sx)) * kDim + size_t(c)] += k * byRows[(size_t(r) * n + size_t(j)) * kDim + size_t(c)];
                }
        positions_[{h, w}] = out;
        return out;
    }

    // A temporal module's group norm's scale then shift, as one constant.
    Values groupNorm(int module, int c, std::string* error) {
        std::lock_guard lock(mutex_);
        if (auto it = groupNorms_.find(module); it != groupNorms_.end()) return it->second;
        const std::string pre = "net.head.motion_modules." + std::to_string(module) + ".temporal_transformer.norm.";
        const Values scale = weight(pre + "weight", {c}, error), shift = weight(pre + "bias", {c}, error);
        if (!scale || !shift) return nullptr;
        auto out = std::make_shared<std::vector<float>>(*scale);
        out->insert(out->end(), shift->begin(), shift->end());
        groupNorms_[module] = out;
        return out;
    }

    // Steps: a convolution of n pictures (flags: 2 ReLU first, 4 ReLU after; no bias where it is null), and with
    // `kept` its output pinned (a run's output).
    // (In tiles where they fit: a stride of 1 and a kernel up to 3 x 3.)
    static int conv(Builder& b, int in, int n, int cin, int h, int w, int cout, int k, int stride, int pad, const Values& weight,
                    const Values& bias, int flags, bool kept = false) {
        const int ho = (h + 2 * pad - k) / stride + 1, wo = (w + 2 * pad - k) / stride + 1;
        const size_t floats = size_t(n) * size_t(cout) * size_t(ho) * size_t(wo);
        const int tx = (wo + 7) / 8, ty = (ho + 7) / 8;
        const bool tiled = gTiled.load() && stride == 1 && k <= 3;
        return b.step(tiled ? 14 : 0, tiled ? size_t(n) * size_t(cout) * size_t(tx) * size_t(ty) * 64 : floats, floats, in, b.constant(weight),
                      bias ? b.constant(bias) : -1,
                      {whole(cin), whole(h), whole(w), whole(cout), whole(k), whole(stride), whole(pad), whole(flags | (bias ? 1 : 0)),
                       whole(ho), whole(wo), whole(tx), whole(ty)},
                      kept);
    }
    static int convT(Builder& b, int in, int n, int cin, int h, int w, int cout, int k, const Values& weight, const Values& bias) {
        const size_t floats = size_t(n) * size_t(cout) * size_t(h * k) * size_t(w * k);
        return b.step(1, floats, floats, in, b.constant(weight), b.constant(bias), {whole(cin), whole(h), whole(w), whole(cout), whole(k), 0, 0, 0});
    }
    static int linear(Builder& b, int in, size_t rows, int inner, int outer, const Values& weight, const Values& bias, int row0 = 0,
                      int bias0 = 0) {
        const size_t floats = rows * size_t(outer);
        const size_t across = size_t(outer + 7) / 8, down = (rows + 7) / 8;
        const bool tiled = gTiled.load();
        return b.step(tiled ? 13 : 3, tiled ? across * down * 64 : floats, floats, in, b.constant(weight), bias ? b.constant(bias) : -1,
                      {whole(int(rows)), whole(inner), whole(outer), whole(bias ? 1 : 0), whole(row0), whole(bias0), 0, 0,
                       whole(int(across)), 0, 0, 0});
    }
    static int layerNorm(Builder& b, int in, size_t rows, int c, const Values& scale, const Values& shift, float epsilon) {
        return b.step(4, rows, rows * size_t(c), in, b.constant(scale), b.constant(shift), {0, whole(c), 0, 0, epsilon, 0, 0, 0});
    }
    static int attention(Builder& b, int q, int k, int v, size_t floats, int batches, int tokens, int heads, int d, int strideB, int strideT) {
        return b.step(5, size_t(batches) * size_t(tokens) * size_t(heads), floats, q, k, v,
                      {whole(batches), whole(tokens), whole(heads), whole(d), whole(strideB), whole(strideT), 0, 0,
                       float(1.0 / std::sqrt(double(d))), 0, 0, 0});
    }

    // A residual conv unit: conv2(relu(conv1(relu(x)))) + x.
    int residual(Builder& b, const std::string& name, int x, int n, int h, int w, std::string& why) {
        const std::vector<int64_t> dims = {kFeatures, kFeatures, 3, 3};
        const Values w1 = weight(name + "conv1.weight", dims, &why), b1 = weight(name + "conv1.bias", {kFeatures}, &why);
        const Values w2 = weight(name + "conv2.weight", dims, &why), b2 = weight(name + "conv2.bias", {kFeatures}, &why);
        if (!w1 || !b1 || !w2 || !b2) return -1;
        const int a = conv(b, x, n, kFeatures, h, w, kFeatures, 3, 1, 1, w1, b1, 2);
        const int c = conv(b, a, n, kFeatures, h, w, kFeatures, 3, 1, 1, w2, b2, 2);
        b.let(a);
        const size_t floats = size_t(n) * kFeatures * size_t(h) * size_t(w);
        const int out = b.step(6, floats, floats, c, x, -1, {0, whole(0), whole(1), 0});
        b.let(c);
        return out;
    }
    // A fusion block: x (+ its skip through the first unit), the second unit, resized to ho x wo (corners aligned), out_conv.
    int fusion(Builder& b, int which, int x, int skip, int n, int h, int w, int ho, int wo, std::string& why) {
        const std::string name = "net.head.scratch.refinenet" + std::to_string(which) + ".";
        int cur = x;
        if (skip >= 0) {
            const int r = residual(b, name + "resConfUnit1.", skip, n, h, w, why);
            if (r < 0) return -1;
            const size_t floats = size_t(n) * kFeatures * size_t(h) * size_t(w);
            cur = b.step(6, floats, floats, x, r, -1, {0, whole(0), whole(1), 0});
            b.let(r);
        }
        const int r2 = residual(b, name + "resConfUnit2.", cur, n, h, w, why);
        if (r2 < 0) return -1;
        if (cur != x) b.let(cur);
        const size_t floats = size_t(n) * kFeatures * size_t(ho) * size_t(wo);
        const int up = b.step(2, floats, floats, r2, -1, -1, {0, whole(h), whole(w), 0, 0, 0, 0, 0, whole(ho), whole(wo), 0, 0});
        b.let(r2);
        const Values ow = weight(name + "out_conv.weight", {kFeatures, kFeatures, 1, 1}, &why), ob = weight(name + "out_conv.bias", {kFeatures}, &why);
        if (!ow || !ob) return -1;
        const int out = conv(b, up, n, kFeatures, ho, wo, kFeatures, 1, 1, 0, ow, ob, 0);
        b.let(up);
        return out;
    }
    // A temporal module on x [32, c, hw]: group norm, proj_in, two attentions across the frames (each position on its
    // own, after a layer norm and the frames' positions), the feed-forward (GEGLU), proj_out, plus x.
    int motion(Builder& b, int module, int x, int c, int hw, std::string& why, bool kept = false) {
        const std::string pre = "net.head.motion_modules." + std::to_string(module) + ".temporal_transformer.";
        const std::string blk = pre + "transformer_blocks.0.";
        const Values gn = groupNorm(module, c, &why);
        const Values inW = weight(pre + "proj_in.weight", {c, c}, &why), inB = weight(pre + "proj_in.bias", {c}, &why);
        const Values outW = weight(pre + "proj_out.weight", {c, c}, &why), outB = weight(pre + "proj_out.bias", {c}, &why);
        const Values ffnW = weight(blk + "ff_norm.weight", {c}, &why), ffnB = weight(blk + "ff_norm.bias", {c}, &why);
        const Values f0W = weight(blk + "ff.net.0.proj.weight", {8 * c, c}, &why), f0B = weight(blk + "ff.net.0.proj.bias", {8 * c}, &why);
        const Values f2W = weight(blk + "ff.net.2.weight", {c, 4 * c}, &why), f2B = weight(blk + "ff.net.2.bias", {c}, &why);
        if (!gn || !inW || !inB || !outW || !outB || !ffnW || !ffnB || !f0W || !f0B || !f2W || !f2B) return -1;
        constexpr int groups = 32, heads = 8;
        const size_t whole_ = size_t(kWindow) * size_t(c) * size_t(hw), rows = size_t(kWindow) * size_t(hw);
        const int stats = b.step(11, size_t(kWindow) * groups, size_t(kWindow) * groups * 2, x, -1, -1,
                                 {0, whole(c), whole(hw), whole(groups), 1e-6f, 0, 0, 0});
        const int normed = b.step(12, whole_, whole_, x, stats, b.constant(gn), {0, whole(c), whole(hw), whole(groups)});
        b.let(stats);
        const int tokens = b.step(9, whole_, whole_, normed, -1, -1, {0, whole(c), whole(hw), 0});
        b.let(normed);
        int z = linear(b, tokens, rows, c, c, inW, inB);
        b.let(tokens);
        for (int k = 0; k < 2; ++k) {
            const std::string at = blk + "attention_blocks." + std::to_string(k) + ".";
            const std::string nm = blk + "norms." + std::to_string(k) + ".";
            const Values nw = weight(nm + "weight", {c}, &why), nb = weight(nm + "bias", {c}, &why);
            const Values pe = weight(at + "pos_encoder.pe", {1, kWindow, c}, &why);
            const Values qW = weight(at + "to_q.weight", {c, c}, &why), kW = weight(at + "to_k.weight", {c, c}, &why),
                         vW = weight(at + "to_v.weight", {c, c}, &why);
            const Values oW = weight(at + "to_out.0.weight", {c, c}, &why), oB = weight(at + "to_out.0.bias", {c}, &why);
            if (!nw || !nb || !pe || !qW || !kW || !vW || !oW || !oB) return -1;
            const int ln = layerNorm(b, z, rows, c, nw, nb, 1e-5f);
            const int e = b.step(6, whole_, whole_, ln, b.constant(pe), -1, {0, whole(5), whole(c), whole(hw)});
            b.let(ln);
            const int q = linear(b, e, rows, c, c, qW, nullptr), kk = linear(b, e, rows, c, c, kW, nullptr), v = linear(b, e, rows, c, c, vW, nullptr);
            b.let(e);
            // (each position a batch: its frames hw c apart)
            const int o = attention(b, q, kk, v, whole_, hw, kWindow, heads, c / heads, c, hw * c);
            b.let(q), b.let(kk), b.let(v);
            const int a = linear(b, o, rows, c, c, oW, oB);
            b.let(o);
            const int z2 = b.step(6, whole_, whole_, z, a, -1, {0, whole(0), whole(1), 0});
            b.let(a), b.let(z);
            z = z2;
        }
        const int ln = layerNorm(b, z, rows, c, ffnW, ffnB, 1e-5f);
        const int proj = linear(b, ln, rows, c, 8 * c, f0W, f0B);
        b.let(ln);
        const int gated = b.step(6, rows * 4 * size_t(c), rows * 4 * size_t(c), proj, -1, -1, {0, whole(4), whole(1), whole(4 * c)});
        b.let(proj);
        const int a = linear(b, gated, rows, 4 * c, c, f2W, f2B);
        b.let(gated);
        const int z2 = b.step(6, whole_, whole_, z, a, -1, {0, whole(0), whole(1), 0});
        b.let(a), b.let(z);
        const int po = linear(b, z2, rows, c, c, outW, outB);
        b.let(z2);
        const int out = b.step(10, whole_, whole_, po, x, -1, {0, whole(c), whole(hw), 0}, kept);
        b.let(po);
        return out;
    }
};

}  // namespace

void setTiledVideoDepthForTesting(bool tiled) { gTiled = tiled; }

std::shared_ptr<VideoDepthStages> videoDepthGpu(const std::string& folder, std::string* error) {
    if (!gpu::runsNets(error)) return nullptr;
    static std::mutex m;
    static auto* kept = new std::pair<std::string, std::shared_ptr<GpuStages>>();  // (the session's, never torn down)
    std::lock_guard lock(m);
    if (kept->second && kept->first == folder) return kept->second;
    auto stages = std::make_shared<GpuStages>();
    if (!videoDepthWeights(folder, stages->weights, error)) return nullptr;
    *kept = {folder, stages};
    return stages;
}

std::shared_ptr<VideoDepthStages> videoDepthGpu(std::map<std::string, VideoDepthTensor> weights, std::string* error) {
    if (!gpu::runsNets(error)) return nullptr;
    auto stages = std::make_shared<GpuStages>();
    stages->weights = std::move(weights);
    return stages;
}

}  // namespace montage
