// Temporary: a million splats blended by the compositor's shader on Direct3D's software device, step by step beside the
// same steps on the processor.
#include "render/SplatRender.h"
#include "media/Splats.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <d3dcompiler.h>
#endif
namespace montage {
static void shBasis(double x, double y, double z, double* b) {
    constexpr double C1 = 0.4886025119029199;
    constexpr double C2[5] = {1.0925484305920792, -1.0925484305920792, 0.31539156525252005, -1.0925484305920792, 0.5462742152960396};
    constexpr double C3[7] = {-0.5900435899266435, 2.890611442640554, -0.4570457994644658, 0.3731763325901154,
                              -0.4570457994644658, 1.445305721320277, -0.5900435899266435};
    const double xx = x * x, yy = y * y, zz = z * z;
    b[0] = -C1 * y, b[1] = C1 * z, b[2] = -C1 * x;
    b[3] = C2[0] * x * y, b[4] = C2[1] * y * z, b[5] = C2[2] * (2 * zz - xx - yy), b[6] = C2[3] * x * z, b[7] = C2[4] * (xx - yy);
    b[8] = C3[0] * y * (3 * xx - yy), b[9] = C3[1] * x * y * z, b[10] = C3[2] * y * (4 * zz - xx - yy),
    b[11] = C3[3] * z * (2 * zz - 3 * xx - 3 * yy), b[12] = C3[4] * x * (4 * zz - xx - yy), b[13] = C3[5] * z * (xx - yy),
    b[14] = C3[6] * x * (xx - 3 * yy);
}
std::array<float, 3> splatColor(const SplatCloud& c, size_t i, const std::array<double, 3>& dir) {
    std::array<double, 3> v{0.5 + kSplatSh0 * c.colors[i * 3], 0.5 + kSplatSh0 * c.colors[i * 3 + 1], 0.5 + kSplatSh0 * c.colors[i * 3 + 2]};
    const size_t K = size_t(c.shCoefficients());
    if (K) {
        double b[15];
        shBasis(dir[0], dir[1], dir[2], b);
        const float* s = &c.sh[i * K * 3];
        for (size_t j = 0; j < K; ++j)
            for (size_t ch = 0; ch < 3; ++ch) v[ch] += b[j] * s[j * 3 + ch];
    }
    return {float(std::max(0.0, v[0])), float(std::max(0.0, v[1])), float(std::max(0.0, v[2]))};
}
Mat4 identity4() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; }

Mat4 operator*(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) {
            double s = 0;
            for (int k = 0; k < 4; ++k) s += a[size_t(k * 4 + row)] * b[size_t(c * 4 + k)];
            r[size_t(c * 4 + row)] = s;
        }
    return r;
}
std::array<double, 3> transformPoint(const Mat4& m, const std::array<double, 3>& p) {
    return {m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12], m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13],
            m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14]};
}
std::array<double, 3> transformDirection(const Mat4& m, const std::array<double, 3>& d) {
    return {m[0] * d[0] + m[4] * d[1] + m[8] * d[2], m[1] * d[0] + m[5] * d[1] + m[9] * d[2], m[2] * d[0] + m[6] * d[1] + m[10] * d[2]};
}
Mat4 inverse4(const Mat4& m) {
    // The 3x3 part inverted by its cofactors, the translation taken back through it.
    const double a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];
    const double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const double det = a * A + b * B + c * C;
    const double k = std::fabs(det) > 1e-300 ? 1 / det : 0;
    Mat4 r = identity4();
    r[0] = A * k, r[4] = -(b * i - c * h) * k, r[8] = (b * f - c * e) * k;
    r[1] = B * k, r[5] = (a * i - c * g) * k, r[9] = -(a * f - c * d) * k;
    r[2] = C * k, r[6] = -(a * h - b * g) * k, r[10] = (a * e - b * d) * k;
    const std::array<double, 3> t = transformDirection(r, {m[12], m[13], m[14]});
    r[12] = -t[0], r[13] = -t[1], r[14] = -t[2];
    return r;
}

void parallelRows(int height, const std::function<void(int, int)>& fn) { fn(0, height); }
bool lightReaching(const ModelLight&, const std::array<double, 3>&, std::array<double, 3>&, double*) { return false; }
double shadowMapLight(const ModelShadowMap&, const std::array<double, 3>&, double) { return 1; }
}  // namespace montage
using namespace montage;
#ifdef _WIN32
struct Dev {
    ID3D11Device* d = nullptr;
    ID3D11DeviceContext* c = nullptr;
    ID3D11ComputeShader* cs = nullptr;
    struct Buf { ID3D11Buffer* b = nullptr; ID3D11UnorderedAccessView* v = nullptr; UINT size = 0; };
    Buf make(size_t bytes) {
        Buf r; r.size = UINT(std::max<size_t>(16, bytes));
        D3D11_BUFFER_DESC q = {}; q.ByteWidth = r.size, q.BindFlags = D3D11_BIND_UNORDERED_ACCESS, q.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        if (FAILED(d->CreateBuffer(&q, nullptr, &r.b))) std::puts("no buffer");
        D3D11_UNORDERED_ACCESS_VIEW_DESC u = {}; u.Format = DXGI_FORMAT_R32_TYPELESS, u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = r.size / 4, u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (FAILED(d->CreateUnorderedAccessView(r.b, &u, &r.v))) std::puts("no view");
        return r;
    }
    void put(const Buf& b, const void* data, size_t bytes) { D3D11_BOX box = {0, 0, 0, UINT(bytes), 1, 1}; c->UpdateSubresource(b.b, 0, &box, data, 0, 0); }
    template <class T> std::vector<T> get(const Buf& b, size_t n) {
        D3D11_BUFFER_DESC q = {}; q.ByteWidth = b.size, q.Usage = D3D11_USAGE_STAGING, q.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Buffer* s = nullptr; d->CreateBuffer(&q, nullptr, &s); c->CopyResource(s, b.b);
        D3D11_MAPPED_SUBRESOURCE m = {}; std::vector<T> r(n);
        if (SUCCEEDED(c->Map(s, 0, D3D11_MAP_READ, 0, &m))) std::memcpy(r.data(), m.pData, n * sizeof(T)), c->Unmap(s, 0); else std::puts("no map");
        s->Release(); return r;
    }
    void run(const float (&q)[64], std::array<ID3D11UnorderedAccessView*, 8> v, UINT gx, UINT gy = 1) {
        D3D11_BUFFER_DESC bd = {}; bd.ByteWidth = 256, bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; D3D11_SUBRESOURCE_DATA sd = {}; sd.pSysMem = q;
        ID3D11Buffer* cb = nullptr; d->CreateBuffer(&bd, &sd, &cb);
        c->CSSetShader(cs, nullptr, 0), c->CSSetConstantBuffers(0, 1, &cb), c->CSSetUnorderedAccessViews(0, 8, v.data(), nullptr);
        c->Dispatch(gx, gy, 1);
        ID3D11UnorderedAccessView* none[8] = {}; c->CSSetUnorderedAccessViews(0, 8, none, nullptr); cb->Release();
    }
};
#endif
int main(int argc, char** argv) {
        auto lookAt = [](std::array<double, 3> C, std::array<double, 3> at, double f, int w, int h) {
            auto unit = [](std::array<double, 3> v) {
                const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                return std::array<double, 3>{v[0] / l, v[1] / l, v[2] / l};
            };
            const auto fw = unit({at[0] - C[0], at[1] - C[1], at[2] - C[2]});
            const auto right = unit({fw[1] * 0 - fw[2] * 1, fw[2] * 0 - fw[0] * 0, fw[0] * 1 - fw[1] * 0});
            const std::array<double, 3> down{fw[1] * right[2] - fw[2] * right[1], fw[2] * right[0] - fw[0] * right[2], fw[0] * right[1] - fw[1] * right[0]};
            ModelCamera cam;
            cam.R = {right[0], right[1], right[2], down[0], down[1], down[2], fw[0], fw[1], fw[2]};
            cam.C = C;
            cam.screen = {f, 0, w / 2.0, 0, f, h / 2.0};
            return cam;
        };
        uint32_t seed = 17;
        auto rnd = [&] {
            seed = seed * 1664525u + 1013904223u;
            return double(seed >> 8) / double(1u << 24);
        };
        auto dcFor = [](double colour) { return float((colour - 0.5) / kSplatSh0); };
        // The wall: 2,500 large splats with 7,500 small faint ones of detail over it.
        SplatCloud wall;
        wall.count = 10000, wall.shDegree = 0;
        for (size_t i = 0; i < wall.count; ++i) {
            const bool large = i % 4 == 0;
            const double x = large ? double((i / 4) % 50) * 0.2 - 4.9 : rnd() * 10 - 5, y = large ? double((i / 4) / 50) * 0.2 - 4.9 : rnd() * 10 - 5;
            wall.positions.insert(wall.positions.end(), {float(x), float(y), large ? 0.0f : 0.05f});
            const float size = large ? 0.12f : 0.025f;
            wall.scales.insert(wall.scales.end(), {size, size, 0.01f});
            wall.rotations.insert(wall.rotations.end(), {0, 0, 0, 1});
            wall.opacities.push_back(large ? 0.95f : 0.25f);
            const double shade = 0.5 + 0.3 * std::sin(x) * std::cos(y) + (large ? 0 : rnd() * 0.2 - 0.1);
            wall.colors.insert(wall.colors.end(), {dcFor(shade), dcFor(0.5), dcFor(1 - shade)});
        }
        // A capture: 200,000 splats in a shell and a cloud inside it, turned every way, of every size and opacity, their
        // colours changing with the direction they are seen from (degree 3), trained with the screen-space filter.
        auto capture = [&](size_t count, int degree) {
            SplatCloud c;
            c.count = count, c.shDegree = degree, c.antialiased = true;
            const size_t K = size_t(c.shCoefficients());
            for (size_t i = 0; i < count; ++i) {
                const double u = rnd() * 2 - 1, phi = rnd() * 6.283185307, r = i % 3 ? 1.5 + 0.1 * rnd() : 1.4 * std::cbrt(rnd());
                const double sxy = std::sqrt(std::max(0.0, 1 - u * u));
                c.positions.insert(c.positions.end(), {float(r * sxy * std::cos(phi)), float(r * u), float(r * sxy * std::sin(phi))});
                const double big = rnd() < 0.05 ? 4 : 1;
                c.scales.insert(c.scales.end(), {float(big * (0.004 + 0.03 * rnd())), float(big * (0.004 + 0.02 * rnd())), float(0.002 + 0.01 * rnd())});
                double q[4] = {rnd() - 0.5, rnd() - 0.5, rnd() - 0.5, rnd() - 0.5};
                const double ql = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
                c.rotations.insert(c.rotations.end(), {float(q[0] / ql), float(q[1] / ql), float(q[2] / ql), float(q[3] / ql)});
                c.opacities.push_back(float(0.02 + 0.98 * rnd()));
                c.colors.insert(c.colors.end(), {dcFor(rnd()), dcFor(rnd()), dcFor(rnd())});
                for (size_t k = 0; k < K * 3; ++k) c.sh.push_back(float((rnd() - 0.5) * 0.3));
            }
            for (int a = 0; a < 3; ++a) c.lo[size_t(a)] = -1.7f, c.hi[size_t(a)] = 1.7f;
            return c;
        };
        capture(200000, 3);  // (the draws before it, as in the test)

    const SplatCloud million = capture(1000000, 1);
    const ModelCamera cam = lookAt({0.4, 0.3, 4.5}, {0, 0, 0}, 500, 640, 360);
    const int w = 640, h = 360, tX = (w + 15) / 16, tY = (h + 15) / 16;

    const Image cpu = renderSplats(million, identity4(), cam, w, h);
    std::vector<float> rec, dep; std::vector<int32_t> tl;
    splatsForBlending(million, identity4(), cam, w, h, {}, rec, dep, &tl);
    const size_t n = dep.size(), tiles = size_t(tX * tY);
    std::vector<uint32_t> ord(n); std::iota(ord.begin(), ord.end(), 0u);
    std::stable_sort(ord.begin(), ord.end(), [&](uint32_t a, uint32_t b) { return dep[a] < dep[b]; });
    std::printf("%zu splats\n", n);
    auto apart = [&](const std::vector<float>& v, const char* what) {  // (against the CPU's picture)
        double worst = 0; int wx = 0, wy = 0; size_t over = 0;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            const float* g = &v[size_t(y * w + x) * 4]; const float* q = cpu.at(x, y); double p = 0;
            for (int k = 0; k < 4; ++k) p = std::max(p, double(std::fabs(q[k] - (k == 3 ? 1 - std::fabs(g[3]) : g[k]))));
            over += p > 1.0 / 1023;
            if (p > 1.0 / 1023 && over <= 6) std::printf("    %d,%d off by %.7g: %.9g %.9g %.9g T %.9g, the CPU %.9g %.9g %.9g %.9g\n", x, y, p, g[0], g[1], g[2], g[3], q[0], q[1], q[2], q[3]);
            if (p > worst) worst = p, wx = x, wy = y;
        }
        std::printf("%s: worst %.7g at %d,%d, %zu pixels over\n", what, worst, wx, wy, over); std::fflush(stdout);
    };
    auto trace = [&](int x, int y, std::vector<float>& st, const std::vector<uint32_t>& list, bool say) {  // (one batch at one pixel)
        const float cx = float(x) + 0.5f, cy = float(y) + 0.5f; float* s = &st[size_t(y * w + x) * 4];
        if (!(s[3] > 0)) return;
        float T = s[3]; bool stopped = false;
        for (uint32_t i : list) {
            const float* r = &rec[i * 12u]; const float dx = r[0] - cx, dy = r[1] - cy;
            const float power = -0.5f * (r[4] * dx * dx + r[6] * dy * dy) - r[5] * dx * dy;
            if (say && power > -20) std::printf("      splat %u depth %.9g power %.9g cut %.9g opacity %.9g colour %g %g %g, T %.9g; %.9g %.9g %.9g at %.9g %.9g\n", i, dep[i], power, r[7], r[3], r[8], r[9], r[10], T, r[4], r[5], r[6], r[0], r[1]);
            if (power > 0 || power < r[7]) continue;
            const float alpha = std::min(0.99f, r[3] * std::exp(power)), next = T * (1 - alpha);
            if (next < 1e-4f) { stopped = true; break; }
            const float wg = alpha * T; for (int k = 0; k < 3; ++k) s[k] += wg * r[8 + k];
            T = next;
        }
        s[3] = stopped ? -T : T;
    };
#ifdef _WIN32
    Dev D; D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &D.d, nullptr, &D.c))) { std::puts("no device"); return 1; }
    for (int arg = 1; arg + 1 < argc; arg += 2) {
    std::ifstream in(argv[arg]); std::stringstream text; text << in.rdbuf(); const std::string hlsl = text.str(); const UINT flags = UINT(std::stoul(argv[arg + 1]));
    std::printf("==== %s, flags %u\n", argv[arg], flags);
    ID3DBlob *code = nullptr, *said = nullptr;
    if (FAILED(D3DCompile(hlsl.data(), hlsl.size(), "shader", nullptr, nullptr, "main", "cs_5_0", flags, 0, &code, &said))) { std::puts(said ? (const char*)said->GetBufferPointer() : "refused"); continue; }
    D.d->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &D.cs);
    if (arg == 1) { ID3DBlob* t = nullptr; if (SUCCEEDED(D3DDisassemble(code->GetBufferPointer(), code->GetBufferSize(), 0, nullptr, &t))) { std::string x((const char*)t->GetBufferPointer()); const size_t at = x.rfind("loop"); std::puts(x.substr(at > 4500 ? at - 4500 : 0).c_str()); } }
#else
    {
#endif
    for (const size_t batch : {size_t(124864), size_t(62208), size_t(499456)}) {
        std::printf("batches of %zu\n", batch);
        std::vector<float> ref(size_t(w * h) * 4, 0.0f); for (size_t i = 3; i < ref.size(); i += 4) ref[i] = 1;
        size_t most = 0;
        for (size_t from = 0; from < n; from += batch) {
            size_t e = 0; for (size_t j = from; j < std::min(n, from + batch); ++j) { const int32_t* t = &tl[ord[j] * 4u]; e += size_t(t[2] - t[0] + 1) * size_t(t[3] - t[1] + 1); }
            most = std::max(most, e);
        }
#ifdef _WIN32
        const size_t mb = (most + 255) / 256;
        const Dev::Buf A = D.make(mb * 2048), B = D.make(mb * 2048), H = D.make(mb * 64), Su = D.make((mb * 16 + 1023) / 1024 * 4), R = D.make(batch * 48),
                       V = D.make(size_t(w * h) * 16), N = D.make(mb * 2048), G = D.make((tiles + 1) * 4);
        D3D11_TEXTURE2D_DESC td = {}; td.Width = UINT(w), td.Height = UINT(h), td.MipLevels = td.ArraySize = 1, td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT, td.SampleDesc.Count = 1, td.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        ID3D11Texture2D* tex = nullptr; D.d->CreateTexture2D(&td, nullptr, &tex); ID3D11UnorderedAccessView* pic = nullptr; D.d->CreateUnorderedAccessView(tex, nullptr, &pic);
#endif
        size_t k = 0;
        for (size_t from = 0; from < n; from += batch, ++k) {
            const size_t nb = std::min(batch, n - from); const bool last = from + batch >= n;
            std::vector<uint32_t> part(ord.begin() + std::ptrdiff_t(from), ord.begin() + std::ptrdiff_t(from + nb));
            std::vector<std::vector<uint32_t>> lists(tiles);  // (nearest first)
            for (uint32_t i : part) for (int ty = tl[i * 4 + 1]; ty <= tl[i * 4 + 3]; ++ty) for (int tx = tl[i * 4]; tx <= tl[i * 4 + 2]; ++tx) lists[size_t(ty * tX + tx)].push_back(i);
            const std::vector<float> before = ref;
            for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) trace(x, y, ref, lists[size_t(y / 16 * tX + x / 16)], false);
#ifdef _WIN32
            std::sort(part.begin(), part.end());  // (in the cloud's order, as the compositor uploads them)
            std::vector<uint32_t> keys, ents, starts(tiles + 1, 0); std::vector<float> rc;
            for (uint32_t j = 0; j < nb; ++j) {
                const uint32_t i = part[j]; rc.insert(rc.end(), rec.begin() + i * 12u, rec.begin() + i * 12u + 12); uint32_t bits; std::memcpy(&bits, &dep[i], 4);
                for (int ty = tl[i * 4 + 1]; ty <= tl[i * 4 + 3]; ++ty) for (int tx = tl[i * 4]; tx <= tl[i * 4 + 2]; ++tx) {
                    const uint32_t tile = uint32_t(ty * tX + tx); keys.push_back(bits | 0x80000000u), keys.push_back(uint32_t(ents.size() / 2)), ents.push_back(tile), ents.push_back(j), ++starts[tile + 1];
                }
            }
            const size_t E = ents.size() / 2, blocks = (E + 255) / 256, digits = blocks * 16, scans = (digits + 1023) / 1024;
            keys.resize(blocks * 512, 0xffffffffu), ents.resize(blocks * 512, 0); for (size_t t = 1; t <= tiles; ++t) starts[t] += starts[t - 1];
            D.put(A, keys.data(), keys.size() * 4), D.put(R, rc.data(), rc.size() * 4), D.put(N, ents.data(), ents.size() * 4), D.put(G, starts.data(), starts.size() * 4);
            auto go = [&](float mode, float shift, float count, size_t gx, bool fromA, std::initializer_list<float> more = {}, int gy = 1) {
                float q[64] = {mode, shift, float(blocks), count}; std::copy(more.begin(), more.end(), q + 4);
                D.run(q, {Su.v, mode == 7 ? G.v : H.v, fromA ? A.v : B.v, fromA ? B.v : A.v, V.v, R.v, N.v, pic}, UINT(gx), UINT(gy));
            };
            auto sortBy = [&](int passes, bool fromA) {
                for (int p = 0; p < passes; ++p, fromA = !fromA) { const float sh = float(p * 4); go(0, sh, 0, blocks, fromA), go(1, sh, float(digits), scans, fromA), go(2, sh, float(scans), 1, fromA), go(3, sh, float(digits), (digits + 255) / 256, fromA), go(4, sh, 0, blocks, fromA); }
                return fromA;
            };
            sortBy(8, true); go(6, 0, 0, blocks, true); int passes = 1; while ((size_t(1) << (4 * passes)) <= tiles) ++passes;
            const bool inA = sortBy(passes, false);
            const std::vector<uint32_t> got = D.get<uint32_t>(inA ? A : B, blocks * 512);
            size_t wrong = 0, at = 0;
            for (size_t t = 0; t < tiles; ++t) for (uint32_t i : lists[t]) { const uint32_t e = got[at * 2 + 1]; if (got[at * 2] != t || e >= E || part[ents[e * 2 + 1]] != i) ++wrong; ++at; }
            go(7, 0, 0, size_t(tX), inA, {float(tX), float(w), float(h), k == 0 ? 1.0f : 0.0f, last ? 1.0f : 0.0f}, tY);
            const std::vector<float> st = D.get<float>(V, size_t(w * h) * 4);
            double worst = 0; int wx = 0, wy = 0; size_t over = 0;
            for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { double p = 0; for (int c = 0; c < 4; ++c) p = std::max(p, double(std::fabs(st[size_t(y * w + x) * 4 + size_t(c)] - ref[size_t(y * w + x) * 4 + size_t(c)]))); over += p > 1e-3; if (p > worst) worst = p, wx = x, wy = y; }
            const float *g = &st[size_t(wy * w + wx) * 4], *q = &ref[size_t(wy * w + wx) * 4];
            std::printf("  batch %zu: %zu splats, %zu entries, %zu out of place; worst %.7g at %d,%d (%.9g %.9g %.9g %.9g, wanted %.9g %.9g %.9g %.9g), %zu over 0.001\n", k, nb, E, wrong, worst, wx, wy, g[0], g[1], g[2], g[3], q[0], q[1], q[2], q[3], over); std::fflush(stdout);
            int told = 0;  // (the pixels off, with the 8 by 1 they are in: what each held before and holds now)
            for (int y = 0; y < h && told < 4 && arg == 1 && k < 4; ++y) for (int x = 0; x < w && told < 4; ++x) {
                const size_t at4 = size_t(y * w + x) * 4 + 3; if (std::fabs(st[at4] - ref[at4]) < 1e-3) continue;
                ++told; const int x0 = x / 8 * 8; std::printf("    %d,%d (tile's %d,%d):\n", x, y, x % 16, y % 16);
                for (int xx = x0; xx < std::min(w, x0 + 8); ++xx) { const size_t c = size_t(y * w + xx) * 4 + 3; std::printf("      %d: before %.9g, now %.9g, wanted %.9g\n", xx, before[c], st[c], ref[c]); }
            }
            if (last) apart(st, "  Direct3D");
#else
            (void)last, (void)before;
#endif
        }
        apart(ref, "  the same steps on the processor");
    }
    }
}
