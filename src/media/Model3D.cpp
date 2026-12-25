#include "Model3D.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <tuple>

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"
#define TINYOBJLOADER_IMPLEMENTATION
#include "tiny_obj_loader.h"
#include "media/Splats.h"

namespace montage {

// ---- Matrices ------------------------------------------------------------------------------------------------------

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

Mat4 trsMatrix(const std::array<double, 3>& t, const std::array<double, 4>& q, const std::array<double, 3>& s) {
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    Mat4 m = identity4();
    m[0] = (1 - 2 * (y * y + z * z)) * s[0];
    m[1] = (2 * (x * y + z * w)) * s[0];
    m[2] = (2 * (x * z - y * w)) * s[0];
    m[4] = (2 * (x * y - z * w)) * s[1];
    m[5] = (1 - 2 * (x * x + z * z)) * s[1];
    m[6] = (2 * (y * z + x * w)) * s[1];
    m[8] = (2 * (x * z + y * w)) * s[2];
    m[9] = (2 * (y * z - x * w)) * s[2];
    m[10] = (1 - 2 * (x * x + y * y)) * s[2];
    m[12] = t[0], m[13] = t[1], m[14] = t[2];
    return m;
}

Mat4 ModelXformOp::matrix() const {
    constexpr double kDeg = 3.14159265358979323846 / 180;
    auto v = [&](size_t i, double fallback) { return i < value.size() && std::isfinite(value[i]) ? value[i] : fallback; };
    auto axis = [&](int a, double deg) {
        std::array<double, 4> q{0, 0, 0, std::cos(deg * kDeg / 2)};
        q[size_t(a)] = std::sin(deg * kDeg / 2);
        return trsMatrix({0, 0, 0}, q, {1, 1, 1});
    };
    Mat4 m = identity4();
    switch (kind) {
        case Kind::Translate: m = trsMatrix({v(0, 0), v(1, 0), v(2, 0)}, {0, 0, 0, 1}, {1, 1, 1}); break;
        case Kind::Scale: m = trsMatrix({0, 0, 0}, {0, 0, 0, 1}, {v(0, 1), v(1, 1), v(2, 1)}); break;
        case Kind::RotateX: m = axis(0, v(0, 0)); break;
        case Kind::RotateY: m = axis(1, v(0, 0)); break;
        case Kind::RotateZ: m = axis(2, v(0, 0)); break;
        case Kind::Orient: {
            std::array<double, 4> q{v(0, 0), v(1, 0), v(2, 0), v(3, 1)};
            const double l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            for (double& c : q) c = l > 0 ? c / l : 0;
            if (l <= 0) q[3] = 1;
            m = trsMatrix({0, 0, 0}, q, {1, 1, 1});
            break;
        }
        case Kind::Transform:
            for (size_t i = 0; i < 16; ++i) m[i] = v(i, m[i]);
            break;
        default: {
            // rotateABC turns about A first, then B, then C: C * B * A on column vectors. The angles are always (x, y, z).
            static const int order[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
            const int* o = order[int(kind) - int(Kind::RotateXYZ)];
            m = axis(o[2], v(size_t(o[2]), 0)) * axis(o[1], v(size_t(o[1]), 0)) * axis(o[0], v(size_t(o[0]), 0));
        }
    }
    if (!inverse) return m;
    // (any of these is affine; a projective transform is taken as affine)
    return inverse4(m);
}

double ModelCameraInfo::focalAt(double seconds) const {
    if (focalTimes.empty() || focalTimes.size() != focalLengths.size()) return focalLength;
    if (seconds <= focalTimes.front()) return focalLengths.front();
    if (seconds >= focalTimes.back()) return focalLengths.back();
    const size_t hi = size_t(std::upper_bound(focalTimes.begin(), focalTimes.end(), seconds) - focalTimes.begin());
    const double t0 = focalTimes[hi - 1], t1 = focalTimes[hi];
    const double u = t1 > t0 ? (seconds - t0) / (t1 - t0) : 0;
    return focalLengths[hi - 1] + (focalLengths[hi] - focalLengths[hi - 1]) * u;
}

void modelCameraLens(const ModelCameraInfo& c, double seconds, double w, double h, double& f, double& cx, double& cy) {
    const double ha = c.horizontalAperture > 0 ? c.horizontalAperture : 20.955, va = c.verticalAperture > 0 ? c.verticalAperture : 15.2908;
    const double k = w / h >= ha / va ? h / va : w / ha;  // pixels a unit of film
    const double focal = c.focalAt(seconds);
    f = (focal > 0 ? focal : 50) * k;
    cx = w / 2 - c.horizontalOffset * k;
    cy = h / 2 + c.verticalOffset * k;  // (the film's offset is up, the picture's y down)
}

bool modelCameraPlace(const ModelPose& pose, const ModelCameraInfo& c, std::array<double, 3>& position,
                      std::array<std::array<double, 3>, 3>& axes) {
    if (c.node < 0 || size_t(c.node) >= pose.world.size()) return false;
    const Mat4& m = pose.world[size_t(c.node)];
    // Made square to each other (under a sheared or unevenly scaled parent), the way it looks kept exactly.
    auto unit = [](std::array<double, 3> v, bool& ok) {
        const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        ok = ok && l > 1e-12 && std::isfinite(l);
        return ok ? std::array<double, 3>{v[0] / l, v[1] / l, v[2] / l} : v;
    };
    auto cross = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        return std::array<double, 3>{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    };
    bool ok = true;
    const std::array<double, 3> back = unit({m[8], m[9], m[10]}, ok);
    const std::array<double, 3> right = unit(cross({m[4], m[5], m[6]}, back), ok);
    if (!ok) return false;
    axes = {right, cross(back, right), back};
    position = {m[12], m[13], m[14]};
    return true;
}

size_t Model::triangles() const {
    size_t n = 0;
    for (const ModelMesh& m : meshes)
        for (const ModelPrimitive& p : m.primitives) n += p.indices.size() / 3;
    return n;
}

float ModelTexture::linear(uint8_t v, int c) const {
    static const std::array<float, 256> fromSrgb = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) {
            const float x = float(i) / 255;
            t[size_t(i)] = x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    return srgb && c < 3 ? fromSrgb[v] : float(v) * (1.0f / 255);
}

namespace {

// A picture's bytes decoded into a texture with its mip levels (its colour sRGB when `srgb`).
bool decodeTexture(const QByteArray& bytes, bool srgb, ModelTexture& out) {
    QImage img = QImage::fromData(bytes);
    if (img.isNull()) return false;
    img = img.convertToFormat(QImage::Format_RGBA8888);
    out.srgb = srgb;
    ModelTexture::Level l;
    l.width = img.width(), l.height = img.height();
    l.rgba.resize(size_t(l.width) * size_t(l.height) * 4);
    for (int y = 0; y < l.height; ++y) std::memcpy(l.rgba.data() + size_t(y) * size_t(l.width) * 4, img.constScanLine(y), size_t(l.width) * 4);
    out.levels.push_back(std::move(l));
    buildModelTextureMips(out);
    return true;
}

}  // namespace

ModelTexture linearModelTexture(int w, int h, std::vector<float> rgba) {
    ModelTexture out;
    if (w <= 0 || h <= 0 || rgba.size() != size_t(w) * size_t(h) * 4) return out;
    ModelTexture::Level l;
    l.width = w, l.height = h;
    l.rgbaLinear = std::move(rgba);
    out.levels.push_back(std::move(l));
    while (out.levels.back().width > 1 || out.levels.back().height > 1) {
        const ModelTexture::Level& a = out.levels.back();
        ModelTexture::Level b;
        b.width = std::max(1, a.width / 2), b.height = std::max(1, a.height / 2);
        b.rgbaLinear.resize(size_t(b.width) * size_t(b.height) * 4);
        for (int y = 0; y < b.height; ++y)
            for (int x = 0; x < b.width; ++x)
                for (int c = 0; c < 4; ++c) {
                    float sum = 0;
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx) {
                            const int sx = std::min(a.width - 1, x * 2 + dx), sy = std::min(a.height - 1, y * 2 + dy);
                            sum += a.rgbaLinear[(size_t(sy) * size_t(a.width) + size_t(sx)) * 4 + size_t(c)];
                        }
                    b.rgbaLinear[(size_t(y) * size_t(b.width) + size_t(x)) * 4 + size_t(c)] = sum / 4;
                }
        out.levels.push_back(std::move(b));
    }
    return out;
}

void buildModelTextureMips(ModelTexture& out) {
    if (out.levels.empty()) return;
    out.levels.resize(1);
    const bool srgb = out.srgb;
    // Each level averaged from the last in linear light, then put back in 8 bits.
    std::array<uint8_t, 4096> encode{};  // linear 0..1 in 4096 steps to sRGB
    for (int i = 0; i < 4096; ++i) {
        const float v = float(i) / 4095;
        encode[size_t(i)] = uint8_t(std::lround(255 * (v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f)));
    }
    while (out.levels.back().width > 1 || out.levels.back().height > 1) {
        const ModelTexture::Level& a = out.levels.back();
        ModelTexture::Level b;
        b.width = std::max(1, a.width / 2), b.height = std::max(1, a.height / 2);
        b.rgba.resize(size_t(b.width) * size_t(b.height) * 4);
        for (int y = 0; y < b.height; ++y)
            for (int x = 0; x < b.width; ++x)
                for (int c = 0; c < 4; ++c) {
                    float s = 0;
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx) {
                            const int sx = std::min(a.width - 1, x * 2 + dx), sy = std::min(a.height - 1, y * 2 + dy);
                            s += out.linear(a.rgba[(size_t(sy) * size_t(a.width) + size_t(sx)) * 4 + size_t(c)], c);
                        }
                    s /= 4;
                    b.rgba[(size_t(y) * size_t(b.width) + size_t(x)) * 4 + size_t(c)] =
                        srgb && c < 3 ? encode[size_t(std::lround(std::clamp(s, 0.0f, 1.0f) * 4095))] : uint8_t(std::lround(std::clamp(s, 0.0f, 1.0f) * 255));
                }
        out.levels.push_back(std::move(b));
    }
}

namespace {

// The files read while a model loads (for its cache to see when one changes), when asked for.
thread_local std::vector<std::string>* filesRead = nullptr;

// The sizes of the buffer files read for a glTF, by where they were put (to check them against what the file says).
thread_local std::map<const void*, size_t>* buffersRead = nullptr;

// Canonical parent directory of the glTF currently loading external buffers (readFile keeps to it and gltfRoot).
thread_local QString* gltfBaseDir = nullptr;

bool hasUriScheme(const std::string& uri) {
    if (uri.find("://") != std::string::npos) return true;
    const size_t sep = uri.find_first_of("/\\?#");
    const size_t colon = uri.find(':');
    return colon != std::string::npos && (sep == std::string::npos || colon < sep);
}

bool isSafeRelativeGltfUri(const std::string& decodedUri) {
    if (decodedUri.empty() || decodedUri.find('\0') != std::string::npos) return false;
    if (decodedUri[0] == '/' || decodedUri[0] == '\\') return false;
    if (hasUriScheme(decodedUri)) return false;
    // ("../textures/wood.png", a folder beside the model's own, is how many are exported: once, at the start, and only
    // where gltfRoot allows it)
    size_t pos = decodedUri.starts_with("../") ? 3 : 0;
    while (pos <= decodedUri.size()) {
        const size_t next = decodedUri.find_first_of("/\\", pos);
        const size_t len = (next == std::string::npos ? decodedUri.size() : next) - pos;
        if (len == 2 && decodedUri[pos] == '.' && decodedUri[pos + 1] == '.') return false;
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    return true;
}

QString resolveContainedPath(const QString& baseDirCanonical, const QString& candidatePath) {
    if (baseDirCanonical.isEmpty() || candidatePath.isEmpty()) return {};
    const QString resolved = QFileInfo(candidatePath).canonicalFilePath();
    if (resolved.isEmpty()) return {};
    const QString prefix = baseDirCanonical.endsWith('/') ? baseDirCanonical : baseDirCanonical + '/';
    if (!resolved.startsWith(prefix)) return {};
    return resolved;
}

// The folder a model's files may be in: the one its own folder is in, for textures and buffers shared beside it; its own
// alone where that would be the whole disk, the user's home folder or one above it.
QString gltfRoot(const QString& baseDirCanonical) {
    QDir up(baseDirCanonical);
    if (baseDirCanonical.isEmpty() || !up.cdUp() || up.isRoot()) return baseDirCanonical;
    const QString root = up.canonicalPath(), home = QDir(QDir::homePath()).canonicalPath();
    if (root.isEmpty() || (home + '/').startsWith(root + '/', Qt::CaseInsensitive)) return baseDirCanonical;
    return root;
}

QString resolveGltfUri(const QString& baseDirCanonical, const char* rawUri) {
    if (!rawUri || !*rawUri || baseDirCanonical.isEmpty()) return {};
    const std::string raw(rawUri);
    if (hasUriScheme(raw)) return {};
    std::string decoded = raw;
    decoded.resize(cgltf_decode_uri(decoded.data()));
    if (!isSafeRelativeGltfUri(decoded)) return {};
    const QString candidate = QDir(baseDirCanonical).filePath(QString::fromUtf8(decoded.data(), qsizetype(decoded.size())));
    return resolveContainedPath(gltfRoot(baseDirCanonical), candidate);
}

struct GltfLoadScope {
    std::map<const void*, size_t>* prevBuffers;
    QString* prevBaseDir;
    GltfLoadScope(std::map<const void*, size_t>* sizes, QString* baseDir)
        : prevBuffers(buffersRead), prevBaseDir(gltfBaseDir) {
        buffersRead = sizes;
        gltfBaseDir = baseDir;
    }
    ~GltfLoadScope() {
        buffersRead = prevBuffers;
        gltfBaseDir = prevBaseDir;
    }
};

// What a model's file holds that is not drawn, each said once (a model of thousands of missing pictures: the first ones).
void addNote(Model& m, const std::string& n) {
    if (m.notes.size() < 64 && std::find(m.notes.begin(), m.notes.end(), n) == m.notes.end()) m.notes.push_back(n);
}

// The largest file a model reads (its .gltf, .bin, .obj, .mtl or a texture), and the most values it may unpack.
constexpr qint64 kMaxModelFile = qint64(1) << 30;
constexpr cgltf_size kMaxAccessorValues = cgltf_size(1) << 26, kMaxModelValues = cgltf_size(1) << 28;

// A model file whole: regular files only (not a device, a pipe or a socket, which could be endless or never end), and
// none larger than kMaxModelFile.
QByteArray readWhole(const QString& path) {
    if (filesRead) filesRead->push_back(path.toStdString());
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::u8path(path.toStdString());
    if (!std::filesystem::is_regular_file(p, ec) || std::filesystem::file_size(p, ec) > uintmax_t(kMaxModelFile) || ec) return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    // As much as the file holds: QIODevice::read sizes its buffer to what it is asked for, not to what is there.
    QByteArray bytes = f.read(std::min(f.size(), kMaxModelFile) + 1);
    return bytes.size() > kMaxModelFile ? QByteArray() : bytes;
}

// cgltf makes a buffer the size the model gives it before reading into it: a size no model file could have, or a
// buffer in the model's own text (a data: URI) larger than that text holds, is refused before it is made.
bool buffersCanBeMade(const cgltf_data* data) {
    for (cgltf_size i = 0; i < data->buffers_count; ++i) {
        const cgltf_buffer& b = data->buffers[i];
        if (b.size > cgltf_size(kMaxModelFile)) return false;
        if (b.uri && std::strncmp(b.uri, "data:", 5) == 0)
            if (const char* comma = std::strchr(b.uri, ','); comma && b.size > (std::strlen(comma + 1) + 3) / 4 * 3) return false;
    }
    return true;
}

// Normals for a primitive without them: flat, each triangle its own corners.
void flatNormals(ModelPrimitive& p) {
    auto expand = [&](std::vector<float>& v, size_t n) {
        if (v.empty()) return;
        std::vector<float> out;
        out.reserve(p.indices.size() * n);
        for (uint32_t i : p.indices)
            for (size_t k = 0; k < n; ++k) out.push_back(v[size_t(i) * n + k]);
        v = std::move(out);
    };
    auto expand16 = [&](std::vector<uint16_t>& v) {
        if (v.empty()) return;
        std::vector<uint16_t> out;
        for (uint32_t i : p.indices)
            for (size_t k = 0; k < 4; ++k) out.push_back(v[size_t(i) * 4 + k]);
        v = std::move(out);
    };
    expand(p.positions, 3), expand(p.uvs, 2), expand(p.tangents, 4), expand(p.colors, 4), expand(p.weights, 4), expand16(p.joints);
    for (ModelPrimitive::Target& t : p.targets) expand(t.positions, 3), expand(t.normals, 3);
    for (uint32_t i = 0; i < p.indices.size(); ++i) p.indices[i] = i;
    p.normals.assign(p.positions.size(), 0);
    for (size_t t = 0; t + 2 < p.indices.size(); t += 3) {
        const float* a = &p.positions[t * 3];
        const float *b = a + 3, *c = a + 6;
        const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        float n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        for (float& k : n) k = l > 0 ? k / l : 0;
        for (size_t k = 0; k < 3; ++k) std::copy(n, n + 3, &p.normals[(t + k) * 3]);
    }
}

// Tangents from the uvs' directions across each triangle, averaged at each corner and squared up to its normal.
void makeTangents(ModelPrimitive& p) {
    const size_t n = p.positions.size() / 3;
    if (p.uvs.size() != n * 2 || p.normals.size() != n * 3) return;
    std::vector<double> t(n * 3, 0), b(n * 3, 0);
    for (size_t i = 0; i + 2 < p.indices.size(); i += 3) {
        const uint32_t v[3] = {p.indices[i], p.indices[i + 1], p.indices[i + 2]};
        const float* P[3] = {&p.positions[v[0] * 3], &p.positions[v[1] * 3], &p.positions[v[2] * 3]};
        const float* U[3] = {&p.uvs[v[0] * 2], &p.uvs[v[1] * 2], &p.uvs[v[2] * 2]};
        const double e1[3] = {P[1][0] - P[0][0], P[1][1] - P[0][1], P[1][2] - P[0][2]};
        const double e2[3] = {P[2][0] - P[0][0], P[2][1] - P[0][1], P[2][2] - P[0][2]};
        const double du1 = U[1][0] - U[0][0], dv1 = U[1][1] - U[0][1], du2 = U[2][0] - U[0][0], dv2 = U[2][1] - U[0][1];
        const double det = du1 * dv2 - du2 * dv1;
        if (std::fabs(det) < 1e-20) continue;
        const double r = 1 / det;
        for (int k = 0; k < 3; ++k) {
            const double tk = (e1[k] * dv2 - e2[k] * dv1) * r, bk = (e2[k] * du1 - e1[k] * du2) * r;
            for (uint32_t c : v) t[c * 3 + size_t(k)] += tk, b[c * 3 + size_t(k)] += bk;
        }
    }
    p.tangents.assign(n * 4, 0);
    for (size_t i = 0; i < n; ++i) {
        const float* N = &p.normals[i * 3];
        double T[3] = {t[i * 3], t[i * 3 + 1], t[i * 3 + 2]};
        const double d = T[0] * N[0] + T[1] * N[1] + T[2] * N[2];
        for (int k = 0; k < 3; ++k) T[k] -= N[k] * d;
        double l = std::sqrt(T[0] * T[0] + T[1] * T[1] + T[2] * T[2]);
        if (l < 1e-12) {  // (no uv change: any direction across the normal)
            const double a[3] = {std::fabs(N[0]) < 0.9 ? 1.0 : 0.0, std::fabs(N[0]) < 0.9 ? 0.0 : 1.0, 0};
            T[0] = a[1] * N[2] - a[2] * N[1], T[1] = a[2] * N[0] - a[0] * N[2], T[2] = a[0] * N[1] - a[1] * N[0];
            l = std::sqrt(T[0] * T[0] + T[1] * T[1] + T[2] * T[2]);
        }
        const double c[3] = {N[1] * T[2] - N[2] * T[1], N[2] * T[0] - N[0] * T[2], N[0] * T[1] - N[1] * T[0]};
        const double s = c[0] * b[i * 3] + c[1] * b[i * 3 + 1] + c[2] * b[i * 3 + 2];
        for (int k = 0; k < 3; ++k) p.tangents[i * 4 + size_t(k)] = float(T[k] / l);
        p.tangents[i * 4 + 3] = s < 0 ? -1.0f : 1.0f;
    }
}

// Every primitive given normals, and tangents where its material has a normal map.
void finish(Model& m) {
    for (ModelMesh& mesh : m.meshes)
        for (ModelPrimitive& p : mesh.primitives) {
            if (p.normals.size() != p.positions.size()) flatNormals(p);
            const bool mapped = p.material >= 0 && size_t(p.material) < m.materials.size() && m.materials[size_t(p.material)].normalTexture >= 0;
            if (mapped && p.tangents.size() != p.positions.size() / 3 * 4) makeTangents(p);
        }
}

// ---- glTF ----------------------------------------------------------------------------------------------------------

cgltf_result readFile(const cgltf_memory_options*, const cgltf_file_options*, const char* path, cgltf_size* size, void** data) {
    if (!path || !gltfBaseDir || gltfBaseDir->isEmpty()) return cgltf_result_file_not_found;
    const QString resolved = resolveContainedPath(gltfRoot(*gltfBaseDir), QString::fromUtf8(path));
    if (resolved.isEmpty()) return cgltf_result_file_not_found;
    const QByteArray bytes = readWhole(resolved);
    if (bytes.isEmpty()) return cgltf_result_file_not_found;
    void* p = std::malloc(size_t(bytes.size()));
    if (!p) return cgltf_result_out_of_memory;
    std::memcpy(p, bytes.constData(), size_t(bytes.size()));
    *size = cgltf_size(bytes.size());
    *data = p;
    if (buffersRead) (*buffersRead)[p] = size_t(bytes.size());
    return cgltf_result_success;
}
void releaseFile(const cgltf_memory_options*, const cgltf_file_options*, void* data) { std::free(data); }

std::vector<float> floats(const cgltf_accessor* a) {
    if (!a) return {};
    std::vector<float> v(cgltf_accessor_unpack_floats(a, nullptr, 0));
    cgltf_accessor_unpack_floats(a, v.data(), v.size());
    return v;
}

ModelTexture::Wrap wrapOf(int mode) {
    return mode == 33071 ? ModelTexture::Wrap::Clamp : mode == 33648 ? ModelTexture::Wrap::Mirror : ModelTexture::Wrap::Repeat;
}

bool loadGltf(const std::string& path, const QByteArray& bytes, Model& out, std::string* error) {
    cgltf_options options{};
    options.file.read = readFile;
    options.file.release = releaseFile;
    cgltf_data* data = nullptr;
    auto fail = [&](const std::string& why) {
        if (data) cgltf_free(data);
        if (error) *error = why;
        return false;
    };
    if (cgltf_parse(&options, bytes.constData(), cgltf_size(bytes.size()), &data) != cgltf_result_success)
        return fail(path + " is not a glTF model Montage can read");
    if (!buffersCanBeMade(data)) return fail("The buffers of " + path + " cannot be read");
    QString baseDirCanonical = QFileInfo(QString::fromStdString(path)).absoluteDir().canonicalPath();
    for (cgltf_size i = 0; i < data->buffers_count; ++i) {
        const char* uri = data->buffers[i].uri;
        if (!uri || std::strncmp(uri, "data:", 5) == 0) continue;
        if (resolveGltfUri(baseDirCanonical, uri).isEmpty())
            return fail("A buffer URI of " + path + " is missing, or outside the folders beside the model");
    }
    std::map<const void*, size_t> sizes;
    cgltf_result loaded = cgltf_result_file_not_found;
    {
        GltfLoadScope scope(&sizes, &baseDirCanonical);
        loaded = cgltf_load_buffers(&options, data, path.c_str());
    }
    if (loaded != cgltf_result_success) return fail("The buffers of " + path + " cannot be read");
    // cgltf keeps the size the model gives each buffer, not its file's: a file shorter than that is refused (its
    // views would be read past its end).
    for (cgltf_size i = 0; i < data->buffers_count; ++i)
        if (const auto it = sizes.find(data->buffers[i].data); it != sizes.end() && it->second < data->buffers[i].size)
            return fail("A buffer of " + path + " is shorter than the model says");
    if (cgltf_validate(data) != cgltf_result_success) return fail(path + " is not a valid glTF model");
    // Accessors with no data behind them are zeros of any length: none may unpack to more than a model can hold.
    cgltf_size values = 0;
    for (cgltf_size i = 0; i < data->accessors_count; ++i) {
        const cgltf_size n = data->accessors[i].count * std::max<cgltf_size>(1, cgltf_num_components(data->accessors[i].type));
        if (data->accessors[i].count > kMaxAccessorValues || n > kMaxAccessorValues || (values += n) > kMaxModelValues)
            return fail(path + " is larger than Montage can load");
    }

    // Textures: one for each image and colour use (base colour and emissive are sRGB, the rest linear).
    // (Keyed by the image, so one picture used by several textures is decoded once.)
    std::map<std::tuple<const cgltf_image*, bool, int, int>, int> made;
    auto texture = [&](const cgltf_texture_view& view, bool srgb) -> int {
        const cgltf_texture* t = view.texture;
        if (!t || !t->image) return -1;
        const auto key = std::make_tuple(t->image, srgb, t->sampler ? int(t->sampler->wrap_s) : 10497, t->sampler ? int(t->sampler->wrap_t) : 10497);
        if (auto it = made.find(key); it != made.end()) return it->second;
        const cgltf_image* im = t->image;
        QByteArray b;
        // (a picture that is not read leaves its surface plain: said, with why)
        std::string note = "Cannot read the texture " + std::string(im->uri && std::strncmp(im->uri, "data:", 5) != 0 ? im->uri
                                                                    : im->name                                       ? im->name
                                                                                                                     : "in the file");
        if (im->buffer_view) {
            b = QByteArray(reinterpret_cast<const char*>(cgltf_buffer_view_data(im->buffer_view)), qsizetype(im->buffer_view->size));
        } else if (im->uri && std::strncmp(im->uri, "data:", 5) == 0) {
            const char* comma = std::strchr(im->uri, ',');
            if (comma && std::strstr(im->uri, ";base64,")) b = QByteArray::fromBase64(QByteArray(comma + 1));
        } else if (im->uri) {
            const QString resolved = resolveGltfUri(baseDirCanonical, im->uri);
            if (!resolved.isEmpty()) b = readWhole(resolved);
            else note += ": it is missing, or outside the folders beside the model";
        }
        ModelTexture tex;
        int id = -1;
        if (!b.isEmpty() && decodeTexture(b, srgb, tex)) {
            if (t->sampler) tex.wrapS = wrapOf(t->sampler->wrap_s), tex.wrapT = wrapOf(t->sampler->wrap_t);
            id = int(out.textures.size());
            out.textures.push_back(std::move(tex));
        } else {
            addNote(out, note);
        }
        made[key] = id;
        return id;
    };

    for (cgltf_size i = 0; i < data->materials_count; ++i) {
        const cgltf_material& g = data->materials[i];
        ModelMaterial m;
        if (g.name) m.name = g.name;
        if (g.has_pbr_metallic_roughness) {
            const cgltf_pbr_metallic_roughness& r = g.pbr_metallic_roughness;
            std::copy(r.base_color_factor, r.base_color_factor + 4, m.baseColor.begin());
            m.metallic = r.metallic_factor, m.roughness = r.roughness_factor;
            m.baseTexture = texture(r.base_color_texture, true);
            m.metallicRoughnessTexture = texture(r.metallic_roughness_texture, false);
        } else if (g.has_pbr_specular_glossiness) {
            const cgltf_pbr_specular_glossiness& s = g.pbr_specular_glossiness;
            std::copy(s.diffuse_factor, s.diffuse_factor + 4, m.baseColor.begin());
            m.metallic = 0, m.roughness = 1 - s.glossiness_factor;
            m.baseTexture = texture(s.diffuse_texture, true);
        }
        std::copy(g.emissive_factor, g.emissive_factor + 3, m.emissive.begin());
        if (g.has_emissive_strength)
            for (float& e : m.emissive) e *= g.emissive_strength.emissive_strength;
        m.emissiveTexture = texture(g.emissive_texture, true);
        m.normalTexture = texture(g.normal_texture, false);
        m.normalScale = g.normal_texture.texture ? g.normal_texture.scale : 1;
        m.alpha = g.alpha_mode == cgltf_alpha_mode_mask ? ModelMaterial::Alpha::Mask
                  : g.alpha_mode == cgltf_alpha_mode_blend ? ModelMaterial::Alpha::Blend
                                                           : ModelMaterial::Alpha::Opaque;
        m.alphaCutoff = g.alpha_cutoff;
        m.doubleSided = g.double_sided;
        if (g.has_pbr_metallic_roughness && (g.has_clearcoat || g.has_transmission || g.has_ior || g.has_specular)) {
            // Its coat, transmission, index of refraction and specular (Khronos's material extensions) drawn as an
            // open surface: the base and emission as above, the extensions' factors and textures in their inputs.
            auto o = std::make_shared<OpenPbrMaterial>();
            auto set = [&](OpenPbrMaterial::Input i, float a, int tex = -1, int channel = -1, float b = 0, float c = 0) {
                OpenPbrInput& in = o->inputs[i];
                in.value = {a, b, c};
                in.texture = tex, in.channel = channel;
            };
            set(OpenPbrMaterial::BaseColor, m.baseColor[0], m.baseTexture, -1, m.baseColor[1], m.baseColor[2]);
            set(OpenPbrMaterial::BaseMetalness, m.metallic, m.metallicRoughnessTexture, 2);
            set(OpenPbrMaterial::SpecularRoughness, m.roughness, m.metallicRoughnessTexture, 1);
            set(OpenPbrMaterial::GeometryOpacity, m.baseColor[3]);
            set(OpenPbrMaterial::GeometryNormal, m.normalScale, m.normalTexture);
            set(OpenPbrMaterial::EmissionColor, g.emissive_factor[0], m.emissiveTexture, -1, g.emissive_factor[1], g.emissive_factor[2]);
            set(OpenPbrMaterial::EmissionLuminance, 100 * (g.has_emissive_strength ? g.emissive_strength.emissive_strength : 1));
            if (g.has_ior) set(OpenPbrMaterial::SpecularIor, g.ior.ior);
            if (g.has_specular) {
                const cgltf_specular& sp = g.specular;
                set(OpenPbrMaterial::SpecularWeight, sp.specular_factor, texture(sp.specular_texture, false), 3);
                set(OpenPbrMaterial::SpecularColor, sp.specular_color_factor[0], texture(sp.specular_color_texture, true), -1,
                    sp.specular_color_factor[1], sp.specular_color_factor[2]);
            }
            if (g.has_transmission) {
                // (thin glass tinted by its base colour, as the extension has it)
                set(OpenPbrMaterial::TransmissionWeight, g.transmission.transmission_factor, texture(g.transmission.transmission_texture, false), 0);
                set(OpenPbrMaterial::TransmissionColor, m.baseColor[0], m.baseTexture, -1, m.baseColor[1], m.baseColor[2]);
            }
            if (g.has_clearcoat) {
                const cgltf_clearcoat& cc = g.clearcoat;
                set(OpenPbrMaterial::CoatWeight, cc.clearcoat_factor, texture(cc.clearcoat_texture, false), 0);
                set(OpenPbrMaterial::CoatRoughness, cc.clearcoat_roughness_factor, texture(cc.clearcoat_roughness_texture, false), 1);
                set(OpenPbrMaterial::CoatIor, 1.5f);
            }
            m.open = std::move(o);
        }
        out.materials.push_back(m);
    }

    int defaultMaterial = -1;
    // (Each use of an accessor is unpacked again: counted before any is, so many primitives or targets sharing a large
    // one cannot add up to more than a model may.)
    cgltf_size unpacked = 0;
    auto unpack = [&](const cgltf_accessor* a, cgltf_size per) {
        if (!a) return true;
        const cgltf_size v = a->count * std::max<cgltf_size>(per, cgltf_num_components(a->type));
        return (unpacked += v) <= kMaxModelValues;
    };
    for (cgltf_size i = 0; i < data->meshes_count; ++i)
        for (cgltf_size j = 0; j < data->meshes[i].primitives_count; ++j) {
            const cgltf_primitive& gp = data->meshes[i].primitives[j];
            bool fits = unpack(gp.indices, 3);
            for (cgltf_size k = 0; k < gp.attributes_count; ++k) fits = fits && unpack(gp.attributes[k].data, 4);
            for (cgltf_size t = 0; t < gp.targets_count; ++t)
                for (cgltf_size k = 0; k < gp.targets[t].attributes_count; ++k) fits = fits && unpack(gp.targets[t].attributes[k].data, 1);
            if (!fits) return fail(path + " is larger than Montage can load");
        }
    // (and the skins' matrices and the animations' times and values, unpacked once each)
    for (cgltf_size i = 0; i < data->skins_count; ++i)
        if (!unpack(data->skins[i].inverse_bind_matrices, 16)) return fail(path + " is larger than Montage can load");
    for (cgltf_size i = 0; i < data->animations_count; ++i)
        for (cgltf_size k = 0; k < data->animations[i].samplers_count; ++k)
            if (!unpack(data->animations[i].samplers[k].input, 1) || !unpack(data->animations[i].samplers[k].output, 1))
                return fail(path + " is larger than Montage can load");
    for (cgltf_size i = 0; i < data->meshes_count; ++i) {
        const cgltf_mesh& gm = data->meshes[i];
        ModelMesh mesh;
        if (gm.name) mesh.name = gm.name;
        mesh.weights.assign(gm.weights, gm.weights + gm.weights_count);
        for (cgltf_size j = 0; j < gm.primitives_count; ++j) {
            const cgltf_primitive& gp = gm.primitives[j];
            if (gp.type != cgltf_primitive_type_triangles && gp.type != cgltf_primitive_type_triangle_strip &&
                gp.type != cgltf_primitive_type_triangle_fan)
                continue;  // (points and lines: not drawn)
            ModelPrimitive p;
            for (cgltf_size k = 0; k < gp.attributes_count; ++k) {
                const cgltf_attribute& a = gp.attributes[k];
                if (a.type == cgltf_attribute_type_position) p.positions = floats(a.data);
                else if (a.type == cgltf_attribute_type_normal) p.normals = floats(a.data);
                else if (a.type == cgltf_attribute_type_texcoord && a.index == 0) p.uvs = floats(a.data);
                else if (a.type == cgltf_attribute_type_tangent) p.tangents = floats(a.data);
                else if (a.type == cgltf_attribute_type_color && a.index == 0) {
                    const std::vector<float> c = floats(a.data);
                    const size_t n = cgltf_num_components(a.data->type);
                    if (n == 3 || n == 4)
                        for (size_t v = 0; v + n <= c.size(); v += n) p.colors.insert(p.colors.end(), {c[v], c[v + 1], c[v + 2], n == 4 ? c[v + 3] : 1.0f});
                } else if (a.type == cgltf_attribute_type_joints && a.index == 0) {
                    p.joints.resize(a.data->count * 4);
                    for (cgltf_size v = 0; v < a.data->count; ++v) {
                        cgltf_uint u[4] = {0, 0, 0, 0};
                        cgltf_accessor_read_uint(a.data, v, u, 4);
                        for (int c = 0; c < 4; ++c) p.joints[v * 4 + size_t(c)] = uint16_t(u[c]);
                    }
                } else if (a.type == cgltf_attribute_type_weights && a.index == 0) {
                    p.weights = floats(a.data);
                }
            }
            const size_t n = p.positions.size() / 3;
            if (n == 0) continue;
            p.positions.resize(n * 3);
            for (cgltf_size t = 0; t < gp.targets_count; ++t) {
                ModelPrimitive::Target target;
                for (cgltf_size k = 0; k < gp.targets[t].attributes_count; ++k) {
                    const cgltf_attribute& a = gp.targets[t].attributes[k];
                    if (a.type == cgltf_attribute_type_position) target.positions = floats(a.data);
                    else if (a.type == cgltf_attribute_type_normal) target.normals = floats(a.data);
                }
                if (target.positions.size() != n * 3) target.positions.clear();  // (not one a vertex: left out)
                if (target.normals.size() != n * 3) target.normals.clear();
                p.targets.push_back(std::move(target));
            }
            std::vector<uint32_t> order;
            if (gp.indices) {
                order.resize(gp.indices->count);
                for (cgltf_size k = 0; k < gp.indices->count; ++k) order[k] = uint32_t(cgltf_accessor_read_index(gp.indices, k));
            } else {
                order.resize(n);
                for (size_t k = 0; k < n; ++k) order[k] = uint32_t(k);
            }
            if (gp.type == cgltf_primitive_type_triangles) {
                p.indices = std::move(order);
                p.indices.resize(p.indices.size() / 3 * 3);
            } else {
                for (size_t k = 2; k < order.size(); ++k) {
                    if (gp.type == cgltf_primitive_type_triangle_fan) p.indices.insert(p.indices.end(), {order[0], order[k - 1], order[k]});
                    else if (k % 2 == 0) p.indices.insert(p.indices.end(), {order[k - 2], order[k - 1], order[k]});
                    else p.indices.insert(p.indices.end(), {order[k - 1], order[k - 2], order[k]});
                }
            }
            if (std::any_of(p.indices.begin(), p.indices.end(), [&](uint32_t v) { return v >= n; })) return fail(path + " has a mesh whose indices run past its vertices");
            if (p.normals.size() != n * 3) p.normals.clear();
            if (p.uvs.size() != n * 2) p.uvs.clear();
            if (p.tangents.size() != n * 4) p.tangents.clear();
            if (p.colors.size() != n * 4) p.colors.clear();
            if (p.joints.size() != n * 4 || p.weights.size() != n * 4) p.joints.clear(), p.weights.clear();
            if (gp.material) {
                p.material = int(cgltf_material_index(data, gp.material));
            } else {  // glTF's default material (metallic and rough), added once
                if (defaultMaterial < 0) defaultMaterial = int(out.materials.size()), out.materials.push_back(ModelMaterial{});
                p.material = defaultMaterial;
            }
            mesh.primitives.push_back(std::move(p));
        }
        out.meshes.push_back(std::move(mesh));
    }

    out.nodes.resize(data->nodes_count);
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        const cgltf_node& g = data->nodes[i];
        ModelNode& n = out.nodes[i];
        if (g.name) n.name = g.name;
        n.parent = g.parent ? int(cgltf_node_index(data, g.parent)) : -1;
        for (cgltf_size k = 0; k < g.children_count; ++k) n.children.push_back(int(cgltf_node_index(data, g.children[k])));
        if (g.has_matrix) {
            n.hasMatrix = true;
            std::copy(g.matrix, g.matrix + 16, n.matrix.begin());
        }
        if (g.has_translation) std::copy(g.translation, g.translation + 3, n.translation.begin());
        if (g.has_rotation) std::copy(g.rotation, g.rotation + 4, n.rotation.begin());
        if (g.has_scale) std::copy(g.scale, g.scale + 3, n.scale.begin());
        n.mesh = g.mesh ? int(cgltf_mesh_index(data, g.mesh)) : -1;
        n.skin = g.skin ? int(cgltf_skin_index(data, g.skin)) : -1;
        n.weights.assign(g.weights, g.weights + g.weights_count);
    }
    // Cameras, and lights (KHR_lights_punctual), where the nodes hold them.
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        const cgltf_node& g = data->nodes[i];
        if (const cgltf_camera* gc = g.camera) {
            ModelCameraInfo c;
            c.name = gc->name ? gc->name : (g.name ? g.name : "Camera " + std::to_string(out.cameras.size() + 1));
            c.node = int(i);
            if (gc->type == cgltf_camera_type_perspective) {
                const cgltf_camera_perspective& pc = gc->data.perspective;
                c.verticalAperture = 24;
                c.focalLength = 12 / std::tan(std::clamp(double(pc.yfov), 1e-3, 3.1) / 2);
                c.horizontalAperture = pc.has_aspect_ratio && pc.aspect_ratio > 0 ? 24 * double(pc.aspect_ratio) : 36;
                c.nearClip = pc.znear > 0 ? pc.znear : 0.01;
                c.farClip = pc.has_zfar && pc.zfar > c.nearClip ? pc.zfar : 1e6;
            } else {
                c.orthographic = true;
            }
            out.cameras.push_back(c);
        }
        if (const cgltf_light* gl = g.light) {
            ModelLightInfo l;
            l.name = gl->name ? gl->name : (g.name ? g.name : "Light " + std::to_string(out.lights.size() + 1));
            l.node = int(i);
            l.kind = gl->type == cgltf_light_type_directional ? ModelLightInfo::Kind::Distant : ModelLightInfo::Kind::Point;
            for (int k = 0; k < 3; ++k) l.color[size_t(k)] = gl->color[k] * gl->intensity;
            if (gl->type == cgltf_light_type_spot && gl->spot_outer_cone_angle > 0) {
                l.coneAngle = double(gl->spot_outer_cone_angle) * 180 / 3.14159265358979323846;
                l.coneSoftness = std::clamp(1 - double(gl->spot_inner_cone_angle / gl->spot_outer_cone_angle), 0.0, 1.0);
            }
            out.lights.push_back(l);
        }
    }
    const cgltf_scene* scene = data->scene ? data->scene : data->scenes_count ? &data->scenes[0] : nullptr;
    if (scene)
        for (cgltf_size k = 0; k < scene->nodes_count; ++k) out.roots.push_back(int(cgltf_node_index(data, scene->nodes[k])));
    else
        for (size_t k = 0; k < out.nodes.size(); ++k)
            if (out.nodes[k].parent < 0) out.roots.push_back(int(k));

    for (cgltf_size i = 0; i < data->skins_count; ++i) {
        const cgltf_skin& g = data->skins[i];
        ModelSkin s;
        for (cgltf_size k = 0; k < g.joints_count; ++k) s.joints.push_back(int(cgltf_node_index(data, g.joints[k])));
        const std::vector<float> ib = floats(g.inverse_bind_matrices);
        for (size_t k = 0; k < s.joints.size(); ++k) {
            Mat4 m = identity4();
            if (ib.size() >= (k + 1) * 16) std::copy(ib.begin() + long(k * 16), ib.begin() + long(k * 16 + 16), m.begin());
            s.inverseBind.push_back(m);
        }
        out.skins.push_back(std::move(s));
    }

    for (cgltf_size i = 0; i < data->animations_count; ++i) {
        const cgltf_animation& g = data->animations[i];
        ModelAnimation a;
        a.name = g.name ? g.name : "Animation " + std::to_string(i + 1);
        for (cgltf_size k = 0; k < g.samplers_count; ++k) {
            const cgltf_animation_sampler& gs = g.samplers[k];
            ModelAnimation::Sampler s;
            s.times = floats(gs.input);
            s.values = floats(gs.output);
            s.interpolation = gs.interpolation == cgltf_interpolation_type_step           ? ModelAnimation::Sampler::Interpolation::Step
                              : gs.interpolation == cgltf_interpolation_type_cubic_spline ? ModelAnimation::Sampler::Interpolation::CubicSpline
                                                                                          : ModelAnimation::Sampler::Interpolation::Linear;
            const size_t keys = std::max<size_t>(1, s.times.size()) * (s.interpolation == ModelAnimation::Sampler::Interpolation::CubicSpline ? 3 : 1);
            s.components = int(s.values.size() / keys);
            if (!s.times.empty()) a.duration = std::max(a.duration, double(s.times.back()));
            a.samplers.push_back(std::move(s));
        }
        for (cgltf_size k = 0; k < g.channels_count; ++k) {
            const cgltf_animation_channel& gc = g.channels[k];
            if (!gc.target_node || !gc.sampler) continue;
            ModelAnimation::Channel c;
            c.node = int(cgltf_node_index(data, gc.target_node));
            c.sampler = int(cgltf_animation_sampler_index(&g, gc.sampler));
            switch (gc.target_path) {
                case cgltf_animation_path_type_translation: c.path = ModelAnimation::Channel::Path::Translation; break;
                case cgltf_animation_path_type_rotation: c.path = ModelAnimation::Channel::Path::Rotation; break;
                case cgltf_animation_path_type_scale: c.path = ModelAnimation::Channel::Path::Scale; break;
                case cgltf_animation_path_type_weights: c.path = ModelAnimation::Channel::Path::Weights; break;
                default: continue;
            }
            a.channels.push_back(c);
        }
        out.animations.push_back(std::move(a));
    }
    cgltf_free(data);
    return true;
}

// ---- OBJ -----------------------------------------------------------------------------------------------------------

bool loadObj(const std::string& path, const QByteArray& bytes, Model& out, std::string* error) {
    const QDir dir = QFileInfo(QString::fromStdString(path)).absoluteDir();
    // Its material libraries read here (so paths in any script work) and handed over as one.
    // (each library once, and no more than a model file in all: a model naming one large library many times cannot
    // read it each time)
    std::string mtl;
    std::set<QByteArray> libraries;
    for (const QByteArray& line : bytes.split('\n')) {
        const QByteArray l = line.trimmed();
        if (l.startsWith("mtllib")) {
            const QByteArray name = l.mid(6).trimmed();
            if (!libraries.insert(name).second) continue;
            const QByteArray lib = readWhole(dir.filePath(QString::fromUtf8(name)));
            if (qint64(mtl.size()) + lib.size() > kMaxModelFile) {
                if (error) *error = path + "'s material libraries are larger than Montage reads";
                return false;
            }
            mtl += lib.toStdString() + "\n";
        }
    }
    tinyobj::ObjReader reader;
    tinyobj::ObjReaderConfig config;
    config.triangulate = true;
    config.vertex_color = false;
    if (!reader.ParseFromString(bytes.toStdString(), mtl, config) || reader.GetShapes().empty()) {
        if (error) *error = path + " is not an OBJ model Montage can read" + (reader.Error().empty() ? "" : ": " + reader.Error());
        return false;
    }
    std::map<std::string, int> textures;
    auto texture = [&](const std::string& name, bool srgb) -> int {
        if (name.empty()) return -1;
        const std::string key = name + (srgb ? "|s" : "|l");
        if (auto it = textures.find(key); it != textures.end()) return it->second;
        ModelTexture t;
        const int id = decodeTexture(readWhole(dir.filePath(QString::fromStdString(name))), srgb, t) ? int(out.textures.size()) : -1;
        if (id >= 0) out.textures.push_back(std::move(t));
        else addNote(out, "Cannot read the texture " + name);
        return textures[key] = id;
    };
    for (const tinyobj::material_t& o : reader.GetMaterials()) {
        ModelMaterial m;
        m.name = o.name;
        m.baseColor = {float(o.diffuse[0]), float(o.diffuse[1]), float(o.diffuse[2]), float(o.dissolve)};
        m.metallic = float(o.metallic);
        // A roughness of its own (PBR extension), else from the specular exponent (Blinn-Phong to GGX).
        m.roughness = o.roughness > 0 ? float(o.roughness) : float(std::clamp(std::sqrt(2.0 / (double(o.shininess) + 2)), 0.05, 1.0));
        m.emissive = {float(o.emission[0]), float(o.emission[1]), float(o.emission[2])};
        m.baseTexture = texture(o.diffuse_texname, true);
        m.emissiveTexture = texture(o.emissive_texname, true);
        m.normalTexture = texture(o.normal_texname, false);
        if (o.dissolve < 1) m.alpha = ModelMaterial::Alpha::Blend;
        m.doubleSided = true;  // (OBJ says nothing of sides)
        out.materials.push_back(m);
    }
    const tinyobj::attrib_t& at = reader.GetAttrib();
    ModelMesh mesh;
    mesh.name = QFileInfo(QString::fromStdString(path)).completeBaseName().toStdString();
    // A primitive for each material, vertices shared where position, normal and uv all are.
    std::map<int, ModelPrimitive> byMaterial;
    std::map<int, std::map<std::tuple<int, int, int>, uint32_t>> seen;
    const size_t positions = at.vertices.size() / 3, normals = at.normals.size() / 3, uvs = at.texcoords.size() / 2;
    bool withNormals = true;
    for (const tinyobj::shape_t& s : reader.GetShapes()) {
        size_t offset = 0;
        for (size_t f = 0; f < s.mesh.num_face_vertices.size(); ++f) {
            const size_t fv = s.mesh.num_face_vertices[f];
            const int mat = f < s.mesh.material_ids.size() ? s.mesh.material_ids[f] : -1;
            ModelPrimitive& p = byMaterial[mat];
            p.material = mat >= 0 && size_t(mat) < out.materials.size() ? mat : -1;
            bool whole = fv == 3 && offset + 3 <= s.mesh.indices.size();  // (a face with a corner out of range: left out)
            for (size_t v = 0; v < 3 && whole; ++v) {
                const int vi = s.mesh.indices[offset + v].vertex_index;
                whole = vi >= 0 && size_t(vi) < positions;
            }
            for (size_t v = 0; v < 3 && whole; ++v) {
                const tinyobj::index_t ix = s.mesh.indices[offset + v];
                const int ni = ix.normal_index >= 0 && size_t(ix.normal_index) < normals ? ix.normal_index : -1;
                const int ti = ix.texcoord_index >= 0 && size_t(ix.texcoord_index) < uvs ? ix.texcoord_index : -1;
                if (ni < 0) withNormals = false;
                const auto key = std::make_tuple(ix.vertex_index, ni, ti);
                auto& known = seen[mat];
                auto it = known.find(key);
                if (it == known.end()) {
                    it = known.emplace(key, uint32_t(p.positions.size() / 3)).first;
                    for (int k = 0; k < 3; ++k) p.positions.push_back(at.vertices[size_t(ix.vertex_index) * 3 + size_t(k)]);
                    for (int k = 0; k < 3; ++k) p.normals.push_back(ni >= 0 ? at.normals[size_t(ni) * 3 + size_t(k)] : 0.0f);
                    p.uvs.push_back(ti >= 0 ? at.texcoords[size_t(ti) * 2] : 0.0f);
                    p.uvs.push_back(ti >= 0 ? 1 - at.texcoords[size_t(ti) * 2 + 1] : 0.0f);  // (OBJ's v counts up)
                }
                p.indices.push_back(it->second);
            }
            offset += fv;
        }
    }
    for (auto& [mat, p] : byMaterial) {
        if (p.indices.size() < 3) continue;
        p.indices.resize(p.indices.size() / 3 * 3);
        if (!withNormals) p.normals.clear();
        if (uvs == 0) p.uvs.clear();
        mesh.primitives.push_back(std::move(p));
    }
    out.meshes.push_back(std::move(mesh));
    ModelNode node;
    node.name = out.meshes.back().name;
    node.mesh = 0;
    out.nodes.push_back(node);
    out.roots = {0};
    return true;
}

}  // namespace

bool isModelPath(const std::string& path) {
    const QString s = QFileInfo(QString::fromStdString(path)).suffix().toLower();
    return s == "gltf" || s == "glb" || s == "obj" || s == "usd" || s == "usda" || s == "usdc" || s == "usdz";
}

std::string readModelFile(const std::string& path) { return readWhole(QString::fromStdString(path)).toStdString(); }

bool decodeModelTexture(const std::string& bytes, bool srgb, ModelTexture& out) {
    return decodeTexture(QByteArray::fromStdString(bytes), srgb, out);
}

// Gaussian splats in a glTF file: its point primitives with the KHR_gaussian_splatting extension's ellipse kernel,
// each placed by its node. Unpacked through the accessors (floats, or the whole-number types the extension allows).
bool loadGltfSplats(const std::string& path, SplatCloud& out, std::string* error) {
    out = SplatCloud{};
    out.path = path;
    cgltf_data* data = nullptr;
    auto fail = [&](const std::string& why) {
        if (data) cgltf_free(data);
        out = SplatCloud{};
        out.path = path;
        if (error) *error = why;
        return false;
    };
    const QByteArray bytes = readWhole(QString::fromStdString(path));
    if (bytes.isEmpty()) return fail("Cannot read " + path);
    cgltf_options options{};
    options.file.read = readFile;
    options.file.release = releaseFile;
    if (cgltf_parse(&options, bytes.constData(), cgltf_size(bytes.size()), &data) != cgltf_result_success)
        return fail(path + " is not a glTF file Montage can read");
    if (!buffersCanBeMade(data)) return fail("The buffers of " + path + " cannot be read");
    QString baseDirCanonical = QFileInfo(QString::fromStdString(path)).absoluteDir().canonicalPath();
    for (cgltf_size i = 0; i < data->buffers_count; ++i) {
        const char* uri = data->buffers[i].uri;
        if (!uri || std::strncmp(uri, "data:", 5) == 0) continue;
        if (resolveGltfUri(baseDirCanonical, uri).isEmpty())
            return fail("A buffer URI of " + path + " is missing, or outside the folders beside the model");
    }
    std::map<const void*, size_t> sizes;
    cgltf_result loaded = cgltf_result_file_not_found;
    {
        GltfLoadScope scope(&sizes, &baseDirCanonical);
        loaded = cgltf_load_buffers(&options, data, path.c_str());
    }
    if (loaded != cgltf_result_success) return fail("The buffers of " + path + " cannot be read");
    for (cgltf_size i = 0; i < data->buffers_count; ++i)
        if (const auto it = sizes.find(data->buffers[i].data); it != sizes.end() && it->second < data->buffers[i].size)
            return fail("A buffer of " + path + " is shorter than the file says");
    if (cgltf_validate(data) != cgltf_result_success) return fail(path + " is not a valid glTF file");
    constexpr cgltf_size kMostSplats = cgltf_size(1) << 24;
    // Accessors with no data behind them (no buffer view) are zeros of any length: what they unpack to is held to what
    // a small file may make (64 MB of values in all), as the mesh loader holds its accessors.
    constexpr cgltf_size kMostUnbacked = cgltf_size(1) << 24;
    {
        cgltf_size unbacked = 0;
        for (cgltf_size i = 0; i < data->accessors_count; ++i) {
            if (data->accessors[i].buffer_view) continue;
            const cgltf_size n = data->accessors[i].count * std::max<cgltf_size>(1, cgltf_num_components(data->accessors[i].type));
            if (data->accessors[i].count > kMostUnbacked || n > kMostUnbacked || (unbacked += n) > kMostUnbacked)
                return fail(path + " is larger than Montage can load");
        }
    }
    cgltf_size unbacked = 0;  // (the zeros unpacked so far)

    std::vector<SplatCloud> parts;
    std::vector<std::string> notes;
    auto note = [&](const std::string& n) {
        if (std::find(notes.begin(), notes.end(), n) == notes.end()) notes.push_back(n);
    };
    size_t total = 0;
    bool linear = false, spaceKnown = false;
    for (cgltf_size ni = 0; ni < data->nodes_count; ++ni) {
        const cgltf_node& node = data->nodes[ni];
        if (!node.mesh) continue;
        for (cgltf_size pi = 0; pi < node.mesh->primitives_count; ++pi) {
            const cgltf_primitive& gp = node.mesh->primitives[pi];
            const cgltf_extension* ext = nullptr;
            for (cgltf_size e = 0; e < gp.extensions_count; ++e)
                if (gp.extensions[e].name && std::strcmp(gp.extensions[e].name, "KHR_gaussian_splatting") == 0) ext = &gp.extensions[e];
            if (!ext) continue;
            const QJsonObject about = QJsonDocument::fromJson(QByteArray(ext->data ? ext->data : "{}")).object();
            if (about.value("kernel").toString() != QLatin1String("ellipse")) {
                note("Splats of a kernel not known here are left out");
                continue;
            }
            if (gp.type != cgltf_primitive_type_points) {
                note("Splats that are not a point primitive are left out");
                continue;
            }
            const QString space = about.value("colorSpace").toString();
            const bool partLinear = space == QLatin1String("lin_rec709_display");
            if (!partLinear && space != QLatin1String("srgb_rec709_display")) note("A colour space not known here is read as sRGB");
            if (spaceKnown && partLinear != linear) {
                note("Splats in a second colour space are left out");
                continue;
            }
            auto find = [&](const char* name, cgltf_type type) -> const cgltf_accessor* {
                for (cgltf_size a = 0; a < gp.attributes_count; ++a)
                    if (gp.attributes[a].name && std::strcmp(gp.attributes[a].name, name) == 0 && gp.attributes[a].data &&
                        gp.attributes[a].data->type == type)
                        return gp.attributes[a].data;
                return nullptr;
            };
            const cgltf_accessor* position = find("POSITION", cgltf_type_vec3);
            const cgltf_accessor* rotation = find("KHR_gaussian_splatting:ROTATION", cgltf_type_vec4);
            const cgltf_accessor* scale = find("KHR_gaussian_splatting:SCALE", cgltf_type_vec3);
            const cgltf_accessor* opacity = find("KHR_gaussian_splatting:OPACITY", cgltf_type_scalar);
            const cgltf_accessor* constant = find("KHR_gaussian_splatting:SH_DEGREE_0_COEF_0", cgltf_type_vec3);
            if (!position || !rotation || !scale || !opacity || !constant) {
                note("Splats without a position, rotation, scale, opacity or colour are left out");
                continue;
            }
            const cgltf_size n = position->count;
            if (n == 0) continue;
            if (n > kMostSplats || total + n > kMostSplats) return fail(path + " has more than 16,777,216 splats");
            if (rotation->count != n || scale->count != n || opacity->count != n || constant->count != n)
                return fail(path + " has splats whose values are not all there");
            // The harmonics: every coefficient of a degree and of those below it, or the degree is left out.
            std::vector<const cgltf_accessor*> higher;
            int degree = 0;
            for (int d = 1; d <= 3; ++d) {
                std::vector<const cgltf_accessor*> these;
                for (int k = 0; k < 2 * d + 1; ++k) {
                    const std::string name = "KHR_gaussian_splatting:SH_DEGREE_" + std::to_string(d) + "_COEF_" + std::to_string(k);
                    const cgltf_accessor* a = find(name.c_str(), cgltf_type_vec3);
                    if (a && a->count == n) these.push_back(a);
                }
                if (int(these.size()) != 2 * d + 1) break;
                higher.insert(higher.end(), these.begin(), these.end());
                degree = d;
            }
            if (find("KHR_gaussian_splatting:SH_DEGREE_4_COEF_0", cgltf_type_vec3)) note("The colour's fourth-degree harmonics are left out");
            SplatCloud part;
            part.count = size_t(n), part.shDegree = degree;
            // (Each time zeros are unpacked counts towards the same 64 MB: one accessor can serve every value of a
            // primitive, and many nodes can show one mesh, so counting each accessor once does not hold them.)
            bool tooLarge = false;
            auto unpack = [&](const cgltf_accessor* a, size_t components, std::vector<float>& to) {
                if (!a->buffer_view && (unbacked += cgltf_size(n) * components) > kMostUnbacked) return !(tooLarge = true);
                to.assign(size_t(n) * components, 0.0f);
                return cgltf_accessor_unpack_floats(a, to.data(), cgltf_size(to.size())) == cgltf_size(to.size());
            };
            bool whole = unpack(position, 3, part.positions) && unpack(rotation, 4, part.rotations) && unpack(scale, 3, part.scales) &&
                         unpack(opacity, 1, part.opacities) && unpack(constant, 3, part.colors);
            const size_t K = size_t(part.shCoefficients());
            std::vector<float> one;
            if (whole) part.sh.assign(size_t(n) * K * 3, 0.0f);
            for (size_t j = 0; j < higher.size() && whole; ++j) {
                whole = unpack(higher[j], 3, one);
                for (size_t i = 0; i < size_t(n) && whole; ++i)
                    for (size_t ch = 0; ch < 3; ++ch) part.sh[(i * K + j) * 3 + ch] = one[i * 3 + ch];
            }
            if (tooLarge) return fail(path + " is larger than Montage can load");
            if (!whole) return fail(path + " has splats whose values cannot be read");
            for (float& v : part.scales) v = v >= 0 ? v : 0.0f;                              // (never negative; not a number hidden later)
            for (float& v : part.opacities) v = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
            if (gp.extras.data && QJsonDocument::fromJson(QByteArray(gp.extras.data)).object().value("antialiased").toBool()) part.antialiased = true;

            // Its node's place: the centres through the whole matrix; the axes turned and (by an even scale) sized.
            float m[16];
            cgltf_node_transform_world(&node, m);
            static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            if (!std::equal(m, m + 16, identity)) {
                double len[3], r[9];
                for (int c = 0; c < 3; ++c) len[c] = std::sqrt(double(m[c * 4]) * m[c * 4] + double(m[c * 4 + 1]) * m[c * 4 + 1] + double(m[c * 4 + 2]) * m[c * 4 + 2]);
                const double det = double(m[0]) * (double(m[5]) * m[10] - double(m[6]) * m[9]) - double(m[4]) * (double(m[1]) * m[10] - double(m[2]) * m[9]) +
                                   double(m[8]) * (double(m[1]) * m[6] - double(m[2]) * m[5]);
                if (!(len[0] > 0 && len[1] > 0 && len[2] > 0) || !std::isfinite(det) || !(det > 0)) {
                    note("Splats under a node that flattens or mirrors them are left out");
                    continue;
                }
                const double size = std::cbrt(det);
                if (std::abs(len[0] - size) > 1e-4 * size || std::abs(len[1] - size) > 1e-4 * size || std::abs(len[2] - size) > 1e-4 * size)
                    note("A node's uneven scale moves its splats but sizes them evenly");
                for (int row = 0; row < 3; ++row)
                    for (int c = 0; c < 3; ++c) r[row * 3 + c] = m[c * 4 + row] / len[c];
                // The rotation as a quaternion (x, y, z, w).
                double q[4];
                const double trace = r[0] + r[4] + r[8];
                if (trace > 0) {
                    const double k = std::sqrt(trace + 1) * 2;
                    q[3] = k / 4, q[0] = (r[7] - r[5]) / k, q[1] = (r[2] - r[6]) / k, q[2] = (r[3] - r[1]) / k;
                } else if (r[0] > r[4] && r[0] > r[8]) {
                    const double k = std::sqrt(1 + r[0] - r[4] - r[8]) * 2;
                    q[3] = (r[7] - r[5]) / k, q[0] = k / 4, q[1] = (r[1] + r[3]) / k, q[2] = (r[2] + r[6]) / k;
                } else if (r[4] > r[8]) {
                    const double k = std::sqrt(1 + r[4] - r[0] - r[8]) * 2;
                    q[3] = (r[2] - r[6]) / k, q[0] = (r[1] + r[3]) / k, q[1] = k / 4, q[2] = (r[5] + r[7]) / k;
                } else {
                    const double k = std::sqrt(1 + r[8] - r[0] - r[4]) * 2;
                    q[3] = (r[3] - r[1]) / k, q[0] = (r[2] + r[6]) / k, q[1] = (r[5] + r[7]) / k, q[2] = k / 4;
                }
                for (size_t i = 0; i < part.count; ++i) {
                    float* p = &part.positions[i * 3];
                    const double x = p[0], y = p[1], z = p[2];
                    for (int row = 0; row < 3; ++row) p[row] = float(m[row] * x + m[4 + row] * y + m[8 + row] * z + m[12 + row]);
                    float* s = &part.rotations[i * 4];
                    const double bx = s[0], by = s[1], bz = s[2], bw = s[3];  // q ⊗ s
                    s[0] = float(q[3] * bx + q[0] * bw + q[1] * bz - q[2] * by);
                    s[1] = float(q[3] * by - q[0] * bz + q[1] * bw + q[2] * bx);
                    s[2] = float(q[3] * bz + q[0] * by - q[1] * bx + q[2] * bw);
                    s[3] = float(q[3] * bw - q[0] * bx - q[1] * by - q[2] * bz);
                    for (int a = 0; a < 3; ++a) part.scales[i * 3 + size_t(a)] = float(part.scales[i * 3 + size_t(a)] * size);
                }
                rotateSplatHarmonics(part, {r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8]});
            }
            linear = partLinear, spaceKnown = true;
            total += part.count;
            parts.push_back(std::move(part));
        }
    }
    cgltf_free(data);
    data = nullptr;
    if (parts.empty()) return fail(notes.empty() ? path + " has no Gaussian splats" : path + " has no Gaussian splats Montage can read: " + notes.front());
    int degree = 0;
    for (const SplatCloud& part : parts) degree = std::max(degree, part.shDegree);
    out.count = total, out.shDegree = degree, out.linearColor = linear, out.notes = notes;
    out.antialiased = std::all_of(parts.begin(), parts.end(), [](const SplatCloud& part) { return part.antialiased; });
    const size_t K = size_t(out.shCoefficients());
    out.sh.assign(total * K * 3, 0.0f);
    size_t at = 0;
    for (const SplatCloud& part : parts) {
        out.positions.insert(out.positions.end(), part.positions.begin(), part.positions.end());
        out.rotations.insert(out.rotations.end(), part.rotations.begin(), part.rotations.end());
        out.scales.insert(out.scales.end(), part.scales.begin(), part.scales.end());
        out.opacities.insert(out.opacities.end(), part.opacities.begin(), part.opacities.end());
        out.colors.insert(out.colors.end(), part.colors.begin(), part.colors.end());
        const size_t k = size_t(part.shCoefficients());
        for (size_t i = 0; i < part.count; ++i)
            std::copy(part.sh.begin() + std::ptrdiff_t(i * k * 3), part.sh.begin() + std::ptrdiff_t((i + 1) * k * 3), out.sh.begin() + std::ptrdiff_t((at + i) * K * 3));
        at += part.count;
    }
    return true;
}

bool loadModel(const std::string& path, Model& out, std::string* error) {
    out = Model{};
    out.path = path;
    const QByteArray bytes = readWhole(QString::fromStdString(path));
    if (bytes.isEmpty()) {
        if (error) *error = "Cannot read " + path;
        return false;
    }
    const QString suffix = QFileInfo(QString::fromStdString(path)).suffix().toLower();
    const bool usd = bytes.startsWith("#usda") || bytes.startsWith("PXR-USDC") || suffix == "usdz" || suffix == "usd" || suffix == "usda" || suffix == "usdc";
    if (usd) {
        if (!loadUsdModel(path, out, error)) return false;
        finish(out);
        if (out.triangles() == 0 && out.cameras.empty()) {  // (a scene of a camera alone is looked through)
            if (error) *error = path + " has no meshes to draw";
            return false;
        }
        return true;
    }
    const bool gltf = bytes.startsWith("glTF") || suffix == "gltf" || suffix == "glb" || bytes.trimmed().startsWith("{");
    if (!(gltf ? loadGltf(path, bytes, out, error) : loadObj(path, bytes, out, error))) return false;
    finish(out);
    if (out.triangles() == 0) {
        if (error) *error = path + " has no triangles to draw";
        return false;
    }
    return true;
}

namespace {

// A file's size and time of change, as the cache compares them.
std::string fileStamp(const std::string& path) {
    const QFileInfo fi(QString::fromStdString(path));
    return std::to_string(fi.exists() ? fi.size() : -1) + "|" + std::to_string(fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0);
}

}  // namespace

std::shared_ptr<const Model> cachedModel(const std::string& path, std::string* error) {
    // Kept by path, with every file it was read from (its buffers, pictures and material libraries) as they were; a
    // file that would not load is kept too (with its error), so it is not read again each frame until it changes.
    struct Entry {
        std::string path;
        std::vector<std::pair<std::string, std::string>> stamps;
        std::shared_ptr<const Model> model;
        std::string error;
    };
    static std::mutex m;
    static std::list<Entry> recent;
    {
        std::lock_guard lock(m);
        for (auto it = recent.begin(); it != recent.end(); ++it)
            if (it->path == path) {
                const bool same = std::all_of(it->stamps.begin(), it->stamps.end(), [](const auto& s) { return fileStamp(s.first) == s.second; });
                if (!same) {
                    recent.erase(it);
                    break;
                }
                recent.splice(recent.begin(), recent, it);
                if (!it->model && error) *error = it->error;
                return it->model;
            }
    }
    Entry e;
    e.path = path;
    std::vector<std::string> files{path};
    const std::string before = fileStamp(path);
    auto model = std::make_shared<Model>();
    filesRead = &files;
    const bool ok = loadModel(path, *model, &e.error);
    filesRead = nullptr;
    if (ok) e.model = model;
    if (error && !ok) *error = e.error;
    for (const std::string& f : files) e.stamps.emplace_back(f, f == path ? before : fileStamp(f));
    std::lock_guard lock(m);
    recent.push_front(std::move(e));
    if (recent.size() > 4) recent.pop_back();
    return ok ? model : nullptr;
}

// ---- Posing --------------------------------------------------------------------------------------------------------

namespace {

std::array<double, 4> slerp(std::array<double, 4> a, std::array<double, 4> b, double t) {
    double d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (d < 0) {
        d = -d;
        for (double& v : b) v = -v;
    }
    std::array<double, 4> r;
    if (d > 0.9995) {
        for (int k = 0; k < 4; ++k) r[size_t(k)] = a[size_t(k)] + (b[size_t(k)] - a[size_t(k)]) * t;
    } else {
        const double th = std::acos(std::clamp(d, -1.0, 1.0)), s = std::sin(th);
        const double wa = std::sin((1 - t) * th) / s, wb = std::sin(t * th) / s;
        for (int k = 0; k < 4; ++k) r[size_t(k)] = a[size_t(k)] * wa + b[size_t(k)] * wb;
    }
    const double l = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3]);
    for (double& v : r) v = l > 0 ? v / l : 0;
    return r;
}

// A sampler's value at `time` (`components` values), rotations taken the short way round.
std::vector<double> sample(const ModelAnimation::Sampler& s, double time, bool rotation) {
    const size_t n = size_t(std::max(1, s.components));
    std::vector<double> out(n, 0);
    if (s.times.empty()) return out;
    const bool cubic = s.interpolation == ModelAnimation::Sampler::Interpolation::CubicSpline;
    auto value = [&](size_t key, size_t part) {  // part: 0 in-tangent, 1 value, 2 out-tangent (cubic)
        std::vector<double> v(n);
        const size_t base = cubic ? (key * 3 + part) * n : key * n;
        for (size_t k = 0; k < n; ++k) v[k] = base + k < s.values.size() ? s.values[base + k] : 0;
        return v;
    };
    if (time <= s.times.front()) return value(0, 1);
    if (time >= s.times.back()) return value(s.times.size() - 1, 1);
    const size_t hi = std::min(s.times.size() - 1, size_t(std::upper_bound(s.times.begin(), s.times.end(), time,
                                                                           [](double t, float key) { return t < double(key); }) -
                                                          s.times.begin()));
    const size_t lo = hi - 1;
    const double t0 = s.times[lo], t1 = s.times[hi], dt = t1 - t0, u = dt > 0 ? (time - t0) / dt : 0;
    if (s.interpolation == ModelAnimation::Sampler::Interpolation::Step) return value(lo, 1);
    if (cubic) {
        const std::vector<double> v0 = value(lo, 1), b0 = value(lo, 2), v1 = value(hi, 1), a1 = value(hi, 0);
        const double u2 = u * u, u3 = u2 * u;
        for (size_t k = 0; k < n; ++k)
            out[k] = (2 * u3 - 3 * u2 + 1) * v0[k] + (u3 - 2 * u2 + u) * dt * b0[k] + (-2 * u3 + 3 * u2) * v1[k] + (u3 - u2) * dt * a1[k];
        if (rotation && n == 4) {
            const double l = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
            for (double& v : out) v = l > 0 ? v / l : 0;
        }
        return out;
    }
    const std::vector<double> a = value(lo, 1), b = value(hi, 1);
    if (rotation && n == 4) {
        const std::array<double, 4> r = slerp({a[0], a[1], a[2], a[3]}, {b[0], b[1], b[2], b[3]}, u);
        return {r[0], r[1], r[2], r[3]};
    }
    for (size_t k = 0; k < n; ++k) out[k] = a[k] + (b[k] - a[k]) * u;
    return out;
}

}  // namespace

ModelPose poseModel(const Model& m, int animation, double seconds) {
    std::vector<ModelNode> nodes = m.nodes;
    ModelPose pose;
    pose.weights.resize(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].mesh >= 0) pose.weights[i] = !nodes[i].weights.empty() ? nodes[i].weights : m.meshes[size_t(nodes[i].mesh)].weights;
    if (animation >= 0 && size_t(animation) < m.animations.size()) {
        const ModelAnimation& a = m.animations[size_t(animation)];
        for (const ModelAnimation::Channel& c : a.channels) {
            if (c.node < 0 || size_t(c.node) >= nodes.size() || c.sampler < 0 || size_t(c.sampler) >= a.samplers.size()) continue;
            ModelNode& n = nodes[size_t(c.node)];
            const bool orient = c.path == ModelAnimation::Channel::Path::Op && c.op >= 0 && size_t(c.op) < n.ops.size() &&
                                n.ops[size_t(c.op)].kind == ModelXformOp::Kind::Orient;
            const std::vector<double> v = sample(a.samplers[size_t(c.sampler)], seconds, c.path == ModelAnimation::Channel::Path::Rotation || orient);
            switch (c.path) {
                case ModelAnimation::Channel::Path::Translation:
                    if (v.size() >= 3) n.translation = {v[0], v[1], v[2]}, n.hasMatrix = false;
                    break;
                case ModelAnimation::Channel::Path::Rotation:
                    if (v.size() >= 4) n.rotation = {v[0], v[1], v[2], v[3]}, n.hasMatrix = false;
                    break;
                case ModelAnimation::Channel::Path::Scale:
                    if (v.size() >= 3) n.scale = {v[0], v[1], v[2]}, n.hasMatrix = false;
                    break;
                case ModelAnimation::Channel::Path::Weights:
                    pose.weights[size_t(c.node)].assign(v.begin(), v.end());
                    break;
                case ModelAnimation::Channel::Path::Op:
                    if (c.op >= 0 && size_t(c.op) < n.ops.size()) n.ops[size_t(c.op)].value = v;
                    break;
            }
        }
    }
    pose.world.assign(nodes.size(), identity4());
    std::vector<char> done(nodes.size(), 0);
    // Parents before children (a node's parent chain, walked up then back down; a loop is broken where it closes).
    for (size_t i = 0; i < nodes.size(); ++i) {
        std::vector<size_t> chain;
        for (size_t k = i; !done[k];) {
            chain.push_back(k);
            done[k] = 2;  // (on the chain)
            const int p = nodes[k].parent;
            if (p < 0 || size_t(p) >= nodes.size() || done[size_t(p)] == 2) break;
            k = size_t(p);
        }
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            const ModelNode& n = nodes[*it];
            Mat4 local = n.hasMatrix ? n.matrix : trsMatrix(n.translation, n.rotation, n.scale);
            if (!n.ops.empty()) {
                local = identity4();
                for (const ModelXformOp& op : n.ops) local = local * op.matrix();
            }
            const int p = n.parent;
            pose.world[*it] = p >= 0 && size_t(p) < nodes.size() && done[size_t(p)] == 1 && !n.resetsParent ? pose.world[size_t(p)] * local : local;
            done[*it] = 1;
        }
    }
    return pose;
}

PosedTriangles posedTriangles(const Model& m, const ModelPose& pose) {
    PosedTriangles out;
    // Only the nodes the scene reaches.
    std::vector<int> stack(m.roots.rbegin(), m.roots.rend()), order;
    std::vector<char> seen(m.nodes.size(), 0);
    while (!stack.empty()) {
        const int n = stack.back();
        stack.pop_back();
        if (n < 0 || size_t(n) >= m.nodes.size() || seen[size_t(n)]) continue;
        seen[size_t(n)] = 1;
        order.push_back(n);
        for (auto it = m.nodes[size_t(n)].children.rbegin(); it != m.nodes[size_t(n)].children.rend(); ++it) stack.push_back(*it);
    }
    for (const int ni : order) {
        const ModelNode& node = m.nodes[size_t(ni)];
        if (node.mesh < 0 || size_t(node.mesh) >= m.meshes.size()) continue;
        const ModelMesh& mesh = m.meshes[size_t(node.mesh)];
        const std::vector<float>& weights = pose.weights[size_t(ni)];
        const ModelSkin* skin = node.skin >= 0 && size_t(node.skin) < m.skins.size() ? &m.skins[size_t(node.skin)] : nullptr;
        std::vector<Mat4> jointMats;
        if (skin)
            for (size_t j = 0; j < skin->joints.size(); ++j) {
                const int jn = skin->joints[j];
                jointMats.push_back((jn >= 0 && size_t(jn) < pose.world.size() ? pose.world[size_t(jn)] : identity4()) * skin->inverseBind[j]);
            }
        const Mat4& world = pose.world[size_t(ni)];
        for (const ModelPrimitive& p : mesh.primitives) {
            const size_t n = p.positions.size() / 3, base = out.positions.size() / 3;
            const bool skinned = skin && !p.joints.empty();
            bool flip = false;
            for (size_t v = 0; v < n; ++v) {
                std::array<double, 3> pos{p.positions[v * 3], p.positions[v * 3 + 1], p.positions[v * 3 + 2]};
                std::array<double, 3> nor{p.normals[v * 3], p.normals[v * 3 + 1], p.normals[v * 3 + 2]};
                for (size_t t = 0; t < p.targets.size() && t < weights.size(); ++t) {
                    const double w = weights[t];
                    if (w == 0) continue;
                    if (p.targets[t].positions.size() == n * 3)
                        for (int k = 0; k < 3; ++k) pos[size_t(k)] += w * p.targets[t].positions[v * 3 + size_t(k)];
                    if (p.targets[t].normals.size() == n * 3)
                        for (int k = 0; k < 3; ++k) nor[size_t(k)] += w * p.targets[t].normals[v * 3 + size_t(k)];
                }
                Mat4 M = world;
                if (skinned) {
                    M.fill(0);
                    double total = 0;
                    for (int k = 0; k < 4; ++k) {
                        const double w = p.weights[v * 4 + size_t(k)];
                        const size_t j = p.joints[v * 4 + size_t(k)];
                        if (w == 0 || j >= jointMats.size()) continue;
                        total += w;
                        for (int e = 0; e < 16; ++e) M[size_t(e)] += w * jointMats[j][size_t(e)];
                    }
                    if (total <= 0) M = world;
                    else if (std::fabs(total - 1) > 1e-6)
                        for (double& e : M) e /= total;
                }
                const Mat4 inv = inverse4(M);  // normals go through its inverse transpose
                const double det = M[0] * (M[5] * M[10] - M[9] * M[6]) - M[4] * (M[1] * M[10] - M[9] * M[2]) + M[8] * (M[1] * M[6] - M[5] * M[2]);
                const std::array<double, 3> P = transformPoint(M, pos);
                std::array<double, 3> N = {inv[0] * nor[0] + inv[1] * nor[1] + inv[2] * nor[2], inv[4] * nor[0] + inv[5] * nor[1] + inv[6] * nor[2],
                                           inv[8] * nor[0] + inv[9] * nor[1] + inv[10] * nor[2]};
                const double l = std::sqrt(N[0] * N[0] + N[1] * N[1] + N[2] * N[2]);
                for (double& c : N) c = l > 0 ? c / l : 0;
                out.positions.insert(out.positions.end(), {float(P[0]), float(P[1]), float(P[2])});
                out.normals.insert(out.normals.end(), {float(N[0]), float(N[1]), float(N[2])});
                out.uvs.insert(out.uvs.end(), {p.uvs.empty() ? 0.0f : p.uvs[v * 2], p.uvs.empty() ? 0.0f : p.uvs[v * 2 + 1]});
                if (!p.tangents.empty()) {
                    const std::array<double, 3> T = transformDirection(M, {p.tangents[v * 4], p.tangents[v * 4 + 1], p.tangents[v * 4 + 2]});
                    const double tl = std::sqrt(T[0] * T[0] + T[1] * T[1] + T[2] * T[2]);
                    out.tangents.insert(out.tangents.end(), {float(tl > 0 ? T[0] / tl : 1), float(tl > 0 ? T[1] / tl : 0), float(tl > 0 ? T[2] / tl : 0),
                                                             det < 0 ? -p.tangents[v * 4 + 3] : p.tangents[v * 4 + 3]});  // (mirrored: the bitangent too)
                } else {
                    out.tangents.insert(out.tangents.end(), {0, 0, 0, 0});  // (none)
                }
                if (!p.colors.empty()) out.colors.insert(out.colors.end(), p.colors.begin() + long(v * 4), p.colors.begin() + long(v * 4 + 4));
                else out.colors.insert(out.colors.end(), {1, 1, 1, 1});
                if (v == 0) flip = det < 0;  // (a mirrored node: its triangles' winding turns over)
            }
            for (size_t i = 0; i + 2 < p.indices.size(); i += 3) {
                const uint32_t a = uint32_t(base) + p.indices[i], b = uint32_t(base) + p.indices[i + 1], c = uint32_t(base) + p.indices[i + 2];
                if (flip) out.indices.insert(out.indices.end(), {a, c, b});
                else out.indices.insert(out.indices.end(), {a, b, c});
                out.materials.push_back(p.material);
            }
        }
    }
    return out;
}

bool modelBounds(const PosedTriangles& t, std::array<double, 3>& lo, std::array<double, 3>& hi) {
    if (t.indices.empty()) return false;
    lo = {1e300, 1e300, 1e300}, hi = {-1e300, -1e300, -1e300};
    for (uint32_t i : t.indices)
        for (int k = 0; k < 3; ++k) {
            lo[size_t(k)] = std::min(lo[size_t(k)], double(t.positions[size_t(i) * 3 + size_t(k)]));
            hi[size_t(k)] = std::max(hi[size_t(k)], double(t.positions[size_t(i) * 3 + size_t(k)]));
        }
    return true;
}

}  // namespace montage
