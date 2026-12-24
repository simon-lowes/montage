#include "MonitorCalibration.h"

#include <QColor>
#include <QElapsedTimer>
#include <QProcess>
#include <QStringList>
#include <QXmlStreamReader>
#include <QtCore/qfloat16.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <cstring>
#include <thread>

#include "render/Clf.h"
#include "render/ColorSpace.h"
#include "render/Processing.h"

namespace montage {

namespace {

std::filesystem::path fsPath(const std::string& utf8) { return std::filesystem::path(std::u8string(utf8.begin(), utf8.end())); }

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Read files, by path, with the file's time and size when read.
struct Cached {
    std::filesystem::file_time_type time;
    uintmax_t size = 0;
    std::shared_ptr<const Lut3D> lut;
    std::string error;  // (a file that could not be read is not read again until it changes)
};
std::mutex gCacheMutex;
std::map<std::string, Cached> gCache;

std::shared_ptr<const Lut3D> bakeClf(const ClfTransform& clf) {
    auto lut = std::make_shared<Lut3D>();
    const int n = 65;
    lut->size = n;
    lut->data.resize(size_t(n) * n * n * 3);
    parallelRows(n, [&](int b0, int b1) {
        for (int b = b0; b < b1; ++b)
            for (int g = 0; g < n; ++g)
                for (int r = 0; r < n; ++r) {
                    float v[3] = {float(r) / float(n - 1), float(g) / float(n - 1), float(b) / float(n - 1)};
                    clf.apply(v);
                    float* d = &lut->data[((size_t(b) * n + size_t(g)) * n + size_t(r)) * 3];
                    d[0] = v[0], d[1] = v[1], d[2] = v[2];
                }
    });
    return lut;
}

// The lattice position of each 8-bit level along one axis of `lut` (as Lut3D::apply places it).
struct Axis {
    int i0[256];
    float f[256];
};
void axisFor(const Lut3D& lut, int c, Axis& a) {
    const float span = lut.domainMax[c] - lut.domainMin[c];
    for (int v = 0; v < 256; ++v) {
        const float in = float(v) / 255.0f;
        const float u = std::clamp(span > 0 ? (in - lut.domainMin[c]) / span : in, 0.0f, 1.0f) * float(lut.size - 1);
        a.i0[v] = std::min(lut.size - 2, int(u));
        a.f[v] = u - float(a.i0[v]);
    }
}

uint8_t to8(float v) { return uint8_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

}  // namespace

std::shared_ptr<const Lut3D> parse3dl(const std::string& text, std::string* error) {
    auto fail = [&](const std::string& why) -> std::shared_ptr<const Lut3D> {
        if (error) *error = why;
        return nullptr;
    };
    std::istringstream in(text);
    std::string line;
    int meshBits = 0, outBits = 0;
    std::vector<double> shaper;
    std::vector<double> values;
    bool floats = false;
    while (std::getline(in, line)) {
        if (const auto hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        std::istringstream ls(line);
        std::string first;
        if (!(ls >> first)) continue;
        const std::string key = lower(first);
        if (key == "3dmesh") continue;
        if (key == "mesh") {
            ls >> meshBits >> outBits;  // (2^meshBits + 1 points, `outBits` output)
            continue;
        }
        if (!std::isdigit(static_cast<unsigned char>(first[0])) && first[0] != '-' && first[0] != '.') continue;  // (other keywords)
        std::vector<double> row;
        std::istringstream all(line);
        std::string word;
        while (all >> word) {
            if (word.find_first_of(".eE") != std::string::npos) floats = true;
            try {
                row.push_back(std::stod(word));
            } catch (...) {
                return fail("Malformed .3dl LUT: \"" + word + "\" is not a number");
            }
        }
        if (shaper.empty()) shaper = row;  // the input lattice (always the first line of numbers)
        else if (row.size() == 3) values.insert(values.end(), row.begin(), row.end());
        else return fail("Malformed .3dl LUT: a row with " + std::to_string(row.size()) + " values");
    }
    const int n = int(shaper.size());
    if (n < 2) return fail("Malformed .3dl LUT: no input lattice line");
    if (values.size() != size_t(n) * n * n * 3)
        return fail("Malformed .3dl LUT: " + std::to_string(values.size() / 3) + " entries for a " + std::to_string(n) + "-point lattice");
    for (int i = 1; i < n; ++i)
        if (shaper[size_t(i)] <= shaper[size_t(i) - 1]) return fail("Malformed .3dl LUT: the input lattice does not rise");
    // Integer depths: from the header, else the smallest usual one that holds every value (the lattice's last point
    // for the input).
    auto depthMax = [](int bits, double largest) {
        if (bits > 0) return std::pow(2.0, bits) - 1;
        for (double m : {1023.0, 4095.0, 65535.0})
            if (largest <= m) return m;
        return largest;
    };
    if (meshBits > 0 && meshBits < 10 && n != (1 << meshBits) + 1)
        return fail("Malformed .3dl LUT: its header says " + std::to_string((1 << meshBits) + 1) + " points, its lattice has " + std::to_string(n));
    const double inMax = floats ? 1.0 : depthMax(0, shaper.back());
    const double outMax = floats ? 1.0 : depthMax(outBits, *std::max_element(values.begin(), values.end()));
    auto lut = std::make_shared<Lut3D>();
    lut->size = n;
    for (int c = 0; c < 3; ++c) {
        lut->domainMin[c] = float(shaper.front() / inMax);
        lut->domainMax[c] = float(shaper.back() / inMax);
    }
    lut->data.resize(values.size());
    // Blue varies fastest in the file; red does in a Lut3D.
    size_t k = 0;
    for (int r = 0; r < n; ++r)
        for (int g = 0; g < n; ++g)
            for (int b = 0; b < n; ++b, k += 3) {
                float* d = &lut->data[((size_t(b) * n + size_t(g)) * n + size_t(r)) * 3];
                for (int c = 0; c < 3; ++c) d[c] = float(values[k + size_t(c)] / outMax);
            }
    return lut;
}

std::shared_ptr<const Lut3D> loadCalibrationLut(const std::string& path, std::string* error) {
    std::error_code ec;
    const std::filesystem::path p = fsPath(path);
    const auto time = std::filesystem::last_write_time(p, ec);
    const uintmax_t size = ec ? 0 : std::filesystem::file_size(p, ec);
    if (ec) {
        if (error) *error = "Cannot open LUT " + path;
        return nullptr;
    }
    {
        std::lock_guard lock(gCacheMutex);
        auto it = gCache.find(path);
        if (it != gCache.end() && it->second.time == time && it->second.size == size) {
            if (!it->second.lut && error) *error = it->second.error;
            return it->second.lut;
        }
    }
    std::string why;
    const std::u8string e8 = p.extension().u8string();
    const std::string ext = lower(std::string(e8.begin(), e8.end()));
    std::shared_ptr<const Lut3D> lut;
    if (ext == ".cube") {
        forgetCubeLut(path);  // (rewritten by the calibration software since)
        lut = loadCubeLut(path, &why);
    } else if (ext == ".3dl") {
        std::ifstream in(p, std::ios::binary);
        std::stringstream ss;
        if (in) ss << in.rdbuf();
        lut = in ? parse3dl(ss.str(), &why) : nullptr;
        if (!in) why = "Cannot open LUT " + path;
    } else if (ext == ".clf" || ext == ".ctf") {
        if (auto clf = loadClf(path, &why)) lut = bakeClf(*clf);
    } else {
        why = "A calibration LUT is a .cube, .3dl or .clf file";
    }
    if (!lut && error) *error = why;
    std::lock_guard lock(gCacheMutex);
    if (gCache.size() > 32) gCache.clear();
    gCache[path] = {time, size, lut, lut ? std::string() : why};
    return lut;
}

QImage calibratedImage(const QImage& src, const Lut3D& lut) {
    QImage img = src.format() == QImage::Format_RGBA8888 || src.format() == QImage::Format_RGBX8888
                     ? src.copy()
                     : src.convertToFormat(QImage::Format_RGBA8888);
    if (img.isNull() || lut.size < 2) return img;
    const int w = img.width();
    uchar* bits = img.bits();
    const qsizetype bpl = img.bytesPerLine();
    if (lut.is1D) {
        uint8_t table[3][256];
        for (int v = 0; v < 256; ++v) {
            float rgb[3] = {float(v) / 255.0f, float(v) / 255.0f, float(v) / 255.0f};
            lut.apply(rgb[0], rgb[1], rgb[2]);
            for (int c = 0; c < 3; ++c) table[c][v] = to8(rgb[c]);
        }
        parallelRows(img.height(), [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                uchar* d = bits + y * bpl;
                for (int x = 0; x < w; ++x, d += 4)
                    for (int c = 0; c < 3; ++c) d[c] = table[c][d[c]];
            }
        });
        return img;
    }
    Axis ax[3];
    for (int c = 0; c < 3; ++c) axisFor(lut, c, ax[c]);
    const size_t n = size_t(lut.size);
    const float* data = lut.data.data();
    parallelRows(img.height(), [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            uchar* d = bits + y * bpl;
            for (int x = 0; x < w; ++x, d += 4) {
                const int x0 = ax[0].i0[d[0]], yy0 = ax[1].i0[d[1]], z0 = ax[2].i0[d[2]];
                const float fx = ax[0].f[d[0]], fy = ax[1].f[d[1]], fz = ax[2].f[d[2]];
                const float* p000 = data + ((size_t(z0) * n + size_t(yy0)) * n + size_t(x0)) * 3;
                const size_t dx = 3, dy = n * 3, dz = n * n * 3;
                for (int c = 0; c < 3; ++c) {
                    const float c00 = p000[c] * (1 - fx) + p000[dx + c] * fx;
                    const float c10 = p000[dy + c] * (1 - fx) + p000[dy + dx + c] * fx;
                    const float c01 = p000[dz + c] * (1 - fx) + p000[dz + dx + c] * fx;
                    const float c11 = p000[dz + dy + c] * (1 - fx) + p000[dz + dy + dx + c] * fx;
                    const float c0 = c00 * (1 - fy) + c10 * fy, c1 = c01 * (1 - fy) + c11 * fy;
                    d[c] = to8(c0 * (1 - fz) + c1 * fz);
                }
            }
        }
    });
    return img;
}

void calibrateImage(Image& img, const Lut3D& lut) {
    if (lut.size < 2) return;
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* p = img.row(y);
            for (int x = 0; x < img.width; ++x, p += 4) {
                // (premultiplied: the colour shown over black)
                lut.apply(p[0], p[1], p[2]);
                p[3] = 1;
            }
        }
    });
}

void calibrateHdrPicture(std::vector<uint16_t>& rgba, int width, int height, const Lut3D& lut, double sdrWhiteNits) {
    if (lut.size < 2 || rgba.size() < size_t(width) * size_t(height) * 4) return;
    double to2020[9], to709[9];
    primariesMatrix(Primaries::Bt709, Primaries::Bt2020, to2020);
    primariesMatrix(Primaries::Bt2020, Primaries::Bt709, to709);
    // PQ code value <-> linear light relative to SDR white, through tables (the curve is costly per pixel): linear to
    // code over the square root of the light (fine near black), code to linear over the code.
    constexpr int kTable = 4096;
    const double maxLinear = toLinear(Transfer::Pq, 1.0);
    static std::vector<float> encode, decode;
    static std::once_flag once;
    std::call_once(once, [&] {
        encode.resize(kTable + 1);
        decode.resize(kTable + 1);
        for (int i = 0; i <= kTable; ++i) {
            const double s = double(i) / kTable;
            encode[size_t(i)] = float(fromLinear(Transfer::Pq, s * s * maxLinear));
            decode[size_t(i)] = float(toLinear(Transfer::Pq, s));
        }
    });
    auto lookup = [](const std::vector<float>& t, float u) {
        const float x = std::clamp(u, 0.0f, 1.0f) * float(kTable);
        const int i = std::min(kTable - 1, int(x));
        const float f = x - float(i);
        return t[size_t(i)] * (1 - f) + t[size_t(i) + 1] * f;
    };
    const float invMax = float(1.0 / maxLinear);
    // (the picture's 1.0 is the display's SDR white; PQ's transfer here counts 203 nits as 1.0)
    const float toPq = float(std::max(1.0, sdrWhiteNits) / 203.0), fromPq = 1.0f / toPq;
    parallelRows(height, [&](int y0, int y1) {
        std::vector<float> row(size_t(width) * 4);
        for (int y = y0; y < y1; ++y) {
            qfloat16* h = reinterpret_cast<qfloat16*>(&rgba[size_t(y) * size_t(width) * 4]);
            qFloatFromFloat16(row.data(), h, qsizetype(row.size()));
            for (int x = 0; x < width; ++x) {
                float* p = &row[size_t(x) * 4];
                float c[3];
                for (int i = 0; i < 3; ++i)
                    c[i] = float(to2020[i * 3] * p[0] + to2020[i * 3 + 1] * p[1] + to2020[i * 3 + 2] * p[2]);
                for (float& v : c) v = lookup(encode, std::sqrt(std::max(0.0f, v) * toPq * invMax));
                lut.apply(c[0], c[1], c[2]);
                for (float& v : c) v = lookup(decode, v) * fromPq;
                for (int i = 0; i < 3; ++i) p[i] = float(to709[i * 3] * c[0] + to709[i * 3 + 1] * c[1] + to709[i * 3 + 2] * c[2]);
            }
            qFloatToFloat16(h, row.data(), qsizetype(row.size()));
        }
    });
}

// ---------------------------------------------------------------------------

double CalibrationPatch::value(int code) const {
    const double top = std::pow(2.0, std::clamp(bits, 1, 16)) - 1;
    return std::clamp(double(code) / top, 0.0, 1.0);
}

bool parseCalibrationPatch(const std::string& xml, CalibrationPatch& out, std::string* error) {
    QXmlStreamReader r(QByteArray::fromStdString(xml));
    CalibrationPatch p;
    p.shapes.clear();
    int bits = 0;
    int largest = 0;
    bool root = false, haveColour = false;
    CalibrationPatch::Shape single;  // (the colour and geometry given directly under the root)
    CalibrationPatch::Shape* shape = nullptr;
    auto readRgb = [&](int rgb[3]) {
        const auto a = r.attributes();
        rgb[0] = a.value(QLatin1String("red")).toInt();
        rgb[1] = a.value(QLatin1String("green")).toInt();
        rgb[2] = a.value(QLatin1String("blue")).toInt();
        for (int c = 0; c < 3; ++c) largest = std::max(largest, rgb[c]);
        if (a.hasAttribute(QLatin1String("bits"))) bits = a.value(QLatin1String("bits")).toInt();
    };
    auto readGeometry = [&](CalibrationPatch::Shape& s) {
        const auto a = r.attributes();
        s.x = a.value(QLatin1String("x")).toDouble();
        s.y = a.value(QLatin1String("y")).toDouble();
        s.width = a.hasAttribute(QLatin1String("cx")) ? a.value(QLatin1String("cx")).toDouble() : 1.0;
        s.height = a.hasAttribute(QLatin1String("cy")) ? a.value(QLatin1String("cy")).toDouble() : 1.0;
    };
    while (!r.atEnd()) {
        if (r.readNext() != QXmlStreamReader::StartElement) continue;
        const QStringView name = r.name();
        if (!root) {
            if (name != QLatin1String("calibration")) {
                if (error) *error = "Not a calibration message (<" + name.toString().toStdString() + ">)";
                return false;
            }
            root = true;
        } else if (name == QLatin1String("rectangle")) {
            p.shapes.emplace_back();
            shape = &p.shapes.back();
        } else if (name == QLatin1String("color")) {
            readRgb(shape ? shape->rgb : single.rgb);
            if (!shape) haveColour = true;
        } else if (name == QLatin1String("background")) {
            readRgb(p.background);
        } else if (name == QLatin1String("geometry")) {
            readGeometry(shape ? *shape : single);
        }
    }
    if (r.hasError()) {
        if (error) *error = "Malformed calibration message: " + r.errorString().toStdString();
        return false;
    }
    if (!root || (!haveColour && p.shapes.empty())) {
        if (error) *error = "The calibration message names no colour";
        return false;
    }
    if (haveColour) p.shapes.insert(p.shapes.begin(), single);
    // With no depth given, the smallest that holds the values.
    p.bitsGiven = bits > 0;
    p.bits = bits > 0 ? std::clamp(bits, 1, 16) : largest > 1023 ? 12 : largest > 255 ? 10 : 8;
    for (auto& s : p.shapes) {
        s.x = std::clamp(s.x, 0.0, 1.0), s.y = std::clamp(s.y, 0.0, 1.0);
        s.width = std::clamp(s.width, 0.0, 1.0 - s.x), s.height = std::clamp(s.height, 0.0, 1.0 - s.y);
    }
    out = std::move(p);
    return true;
}

std::vector<CalibrationPatch> PatchStream::feed(const char* data, size_t size) {
    std::vector<CalibrationPatch> out;
    if (broken_) return out;
    buffer_.append(data, size);
    size_t at = 0;
    while (buffer_.size() - at >= 4) {
        const auto* b = reinterpret_cast<const unsigned char*>(buffer_.data() + at);
        const uint32_t len = (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | uint32_t(b[3]);
        if (len > (1u << 20)) {  // (not this protocol, or out of step: nothing more can be read from this stream)
            error_ = "A message of " + std::to_string(len) + " bytes";
            broken_ = true;
            buffer_.clear();
            return out;
        }
        if (buffer_.size() - at - 4 < len) break;
        CalibrationPatch p;
        std::string why;
        if (parseCalibrationPatch(buffer_.substr(at + 4, len), p, &why)) {
            // With no depth given, the deepest any message so far needed (a dark 10-bit patch may fit in 8 bits).
            if (!p.bitsGiven) p.bits = guessedBits_ = std::max(guessedBits_, p.bits);
            out.push_back(std::move(p));
        } else {
            error_ = why;
        }
        at += 4 + len;
    }
    buffer_.erase(0, at);
    return out;
}

namespace {

// Each shape's pixel rectangle in a W x H picture.
void shapeRect(const CalibrationPatch::Shape& s, int W, int H, int& x0, int& y0, int& x1, int& y1) {
    x0 = int(std::lround(s.x * W)), y0 = int(std::lround(s.y * H));
    x1 = std::min(W, int(std::lround((s.x + s.width) * W))), y1 = std::min(H, int(std::lround((s.y + s.height) * H)));
}

}  // namespace

Image patchFrame(const CalibrationPatch& p, int width, int height, const Lut3D* lut) {
    Image img(width, height, Image::Uninitialized{});
    auto colour = [&](const int rgb[3], float out[3]) {
        for (int c = 0; c < 3; ++c) out[c] = float(p.value(rgb[c]));
        if (lut) lut->apply(out[0], out[1], out[2]);
    };
    float bg[3];
    colour(p.background, bg);
    img.fill(bg[0], bg[1], bg[2], 1);
    for (const auto& s : p.shapes) {
        float c[3];
        colour(s.rgb, c);
        int x0, y0, x1, y1;
        shapeRect(s, width, height, x0, y0, x1, y1);
        for (int y = y0; y < y1; ++y) {
            float* d = img.at(x0, y);
            for (int x = x0; x < x1; ++x, d += 4) d[0] = c[0], d[1] = c[1], d[2] = c[2], d[3] = 1;
        }
    }
    return img;
}

QImage patchImage(const CalibrationPatch& p, int width, int height, const Lut3D* lut) {
    QImage img(width, height, QImage::Format_RGBA8888);
    auto colour = [&](const int rgb[3]) {
        float c[3];
        for (int i = 0; i < 3; ++i) c[i] = float(p.value(rgb[i]));
        if (lut) lut->apply(c[0], c[1], c[2]);
        return QColor(to8(c[0]), to8(c[1]), to8(c[2]));
    };
    img.fill(colour(p.background));
    for (const auto& s : p.shapes) {
        int x0, y0, x1, y1;
        shapeRect(s, width, height, x0, y0, x1, y1);
        const QColor c = colour(s.rgb);
        for (int y = y0; y < y1; ++y) {
            uchar* d = img.scanLine(y) + x0 * 4;
            for (int x = x0; x < x1; ++x, d += 4) d[0] = uchar(c.red()), d[1] = uchar(c.green()), d[2] = uchar(c.blue()), d[3] = 255;
        }
    }
    return img;
}

// ---- Measuring a display with a probe ---------------------------------------------------------------------------

void ProbeOutput::feed(const char* data, size_t size) {
    // (each line handled as its end arrives, so many short lines cost no more than their bytes; a line that does not
    // end is kept to its first kLongestLine bytes, the rest of it passed over until it ends)
    for (size_t from = 0; from < size;) {
        size_t at = from;
        while (at < size && data[at] != '\r' && data[at] != '\n') ++at;
        if (pending_.size() < kLongestLine) pending_.append(data + from, std::min(at - from, kLongestLine - pending_.size()));
        if (at == size) break;
        line(pending_);
        pending_.clear();
        from = at + 1;
    }
}

void ProbeOutput::finish() {
    if (!pending_.empty()) line(pending_);
    pending_.clear();
}

bool ProbeOutput::result(double xyz[3]) const {
    if (!has_) return false;
    for (int k = 0; k < 3; ++k) xyz[k] = xyz_[k];
    return true;
}

void ProbeOutput::line(const std::string& l) {
    if (l.find_first_not_of(" \t") == std::string::npos) return;
    last_ = l.substr(l.find_first_not_of(" \t"));
    // "Result is XYZ: 95.047000 100.000000 108.883000, D50 Lab: ..." or "Result is Yxy: 100.000000 0.312700 0.329000"
    for (const char* form : {"Result is XYZ:", "Result is Yxy:"}) {
        const size_t at = l.find(form);
        if (at == std::string::npos) continue;
        const char* p = l.c_str() + at + std::strlen(form);
        double v[3];
        bool ok = true;
        for (double& x : v) {
            char* end = nullptr;
            x = std::strtod(p, &end);
            // (a comma straight after a number's digits is a decimal comma, "95,047": refused, not read as two numbers)
            if (end == p || !std::isfinite(x) || (*end == ',' && end[1] >= '0' && end[1] <= '9')) {
                ok = false;
                break;
            }
            p = end;
            while (*p == ' ' || *p == ',' || *p == '\t') ++p;
        }
        if (!ok) continue;
        if (form[10] == 'Y') {  // (Yxy: Y and its chromaticity)
            if (!(v[2] > 0)) continue;
            xyz_[0] = v[1] * v[0] / v[2], xyz_[1] = v[0], xyz_[2] = (1 - v[1] - v[2]) * v[0] / v[2];
        } else {
            for (int k = 0; k < 3; ++k) xyz_[k] = v[k];
        }
        has_ = true;
        return;
    }
}

bool parseProbeResult(const std::string& text, double xyz[3]) {
    ProbeOutput o;
    o.feed(text.data(), text.size());
    o.finish();
    return o.result(xyz);
}

namespace {

bool cancelledProbe(const std::atomic<bool>* cancel) { return cancel && cancel->load(); }

// One run of the program; false (and why) when it cannot start, fails, is cancelled or runs out of time; `got` says
// whether it printed a reading.
bool runProbe(const ProbeProgram& p, bool skipCalibration, double xyz[3], bool& got, const std::atomic<bool>* cancel, std::string* error) {
    got = false;
    QStringList args;
    for (const std::string& a : p.arguments) args << QString::fromStdString(a);
    args << QStringLiteral("-e");
    if (skipCalibration) args << QStringLiteral("-N");
    args << QStringLiteral("-O");  // (last: what follows it would be taken for a file to save the reading in)
    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);
    proc.start(QString::fromStdString(p.program), args, QIODevice::ReadOnly);
    if (!proc.waitForStarted(10000)) {
        if (error) *error = "The measuring program could not be started: " + p.program;
        return false;
    }
    proc.closeWriteChannel();
    ProbeOutput out;
    QElapsedTimer clock;
    clock.start();
    while (proc.state() != QProcess::NotRunning) {
        proc.waitForFinished(50);
        const QByteArray b = proc.readAll();
        out.feed(b.constData(), size_t(b.size()));
        if (cancelledProbe(cancel) || clock.elapsed() > qint64(p.timeoutSeconds * 1000)) {
            proc.kill();
            proc.waitForFinished(5000);
            if (error) *error = cancelledProbe(cancel) ? "Cancelled" : "The measuring program took too long to answer";
            return false;
        }
    }
    const QByteArray rest = proc.readAll();
    out.feed(rest.constData(), size_t(rest.size()));
    out.finish();
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (error)
            *error = "The measuring program failed (exit code " + std::to_string(proc.exitCode()) + ")" +
                     (out.lastLine().empty() ? std::string() : ": " + out.lastLine());
        return false;
    }
    got = out.result(xyz);
    if (!got && error) *error = "The measuring program gave no reading" + (out.lastLine().empty() ? std::string() : ": " + out.lastLine());
    return true;
}

// The cube's points along each side and the ramps' steps (each on an 8-bit code value: 51 and 17 apart).
constexpr int kCube = 6, kSteps = 15;

void matVec(const double m[9], const double v[3], double out[3]) {
    for (int r = 0; r < 3; ++r) out[r] = m[r * 3] * v[0] + m[r * 3 + 1] * v[1] + m[r * 3 + 2] * v[2];
}

// The display as measured: black K, matrix M (columns: each primary less black), each channel's curve (kept as its
// 2.4th root at the ramp's steps, read between them in a straight line), and what the cube's readings add to that.
struct DisplayModel {
    double K[3] = {0, 0, 0}, M[9] = {}, Minv[9] = {};
    double root[3][kSteps + 1] = {};
    double residual[kCube * kCube * kCube][3] = {};
    double curve(int c, double v) const {
        const double x = std::clamp(v, 0.0, 1.0) * kSteps;
        const int i = std::min(kSteps - 1, int(x));
        const double r = root[c][i] + (root[c][i + 1] - root[c][i]) * (x - i);
        return std::pow(std::max(0.0, r), 2.4);
    }
    void base(const double v[3], double xyz[3]) const {
        const double s[3] = {curve(0, v[0]), curve(1, v[1]), curve(2, v[2])};
        matVec(M, s, xyz);
        for (int k = 0; k < 3; ++k) xyz[k] += K[k];
    }
    void forward(const double v[3], double xyz[3]) const {
        base(v, xyz);
        double f[3];
        int i0[3];
        for (int c = 0; c < 3; ++c) {
            const double x = std::clamp(v[c], 0.0, 1.0) * (kCube - 1);
            i0[c] = std::min(kCube - 2, int(x));
            f[c] = x - i0[c];
        }
        for (int corner = 0; corner < 8; ++corner) {
            double w = 1;
            int idx[3];
            for (int c = 0; c < 3; ++c) {
                const int bit = (corner >> c) & 1;
                idx[c] = i0[c] + bit;
                w *= bit ? f[c] : 1 - f[c];
            }
            const double* r = residual[(idx[2] * kCube + idx[1]) * kCube + idx[0]];
            for (int k = 0; k < 3; ++k) xyz[k] += w * r[k];
        }
    }
    // The code values that come closest to `xyz` (Gauss-Newton within the cube 0..1, from the curves' and matrix's own
    // inverse).
    void inverse(const double xyz[3], double v[3]) const {
        const double d[3] = {xyz[0] - K[0], xyz[1] - K[1], xyz[2] - K[2]};
        double s[3];
        matVec(Minv, d, s);
        for (int c = 0; c < 3; ++c) {
            // (the curve read backwards: bisection, it rises)
            const double want = std::max(0.0, s[c]);
            double lo = 0, hi = 1;
            for (int it = 0; it < 40; ++it) (curve(c, 0.5 * (lo + hi)) < want ? lo : hi) = 0.5 * (lo + hi);
            v[c] = 0.5 * (lo + hi);
        }
        for (int it = 0; it < 12; ++it) {
            double f[3];
            forward(v, f);
            const double e[3] = {xyz[0] - f[0], xyz[1] - f[1], xyz[2] - f[2]};
            double J[9];
            for (int c = 0; c < 3; ++c) {
                double w[3] = {v[0], v[1], v[2]};
                const double h = v[c] > 0.5 ? -1e-4 : 1e-4;
                w[c] += h;
                double g[3];
                forward(w, g);
                for (int k = 0; k < 3; ++k) J[k * 3 + c] = (g[k] - f[k]) / h;
            }
            double Ji[9];
            invertMatrix3(J, Ji);
            double step[3];
            matVec(Ji, e, step);
            double moved = 0;
            for (int c = 0; c < 3; ++c) {
                if (!std::isfinite(step[c])) return;
                const double next = std::clamp(v[c] + step[c], 0.0, 1.0);
                moved = std::max(moved, std::fabs(next - v[c]));
                v[c] = next;
            }
            if (moved < 1e-7) break;
        }
    }
};

// CIE L*a*b* of `xyz` against white `w`.
void labOf(const double xyz[3], const double w[3], double lab[3]) {
    auto f = [](double t) { return t > 216.0 / 24389 ? std::cbrt(t) : (24389.0 / 27 * t + 16) / 116; };
    const double fx = f(xyz[0] / w[0]), fy = f(xyz[1] / w[1]), fz = f(xyz[2] / w[2]);
    lab[0] = 116 * fy - 16, lab[1] = 500 * (fx - fy), lab[2] = 200 * (fy - fz);
}

const double kD65[3] = {0.95047, 1.0, 1.08883};

}  // namespace

bool readProbe(const ProbeProgram& p, bool first, double xyz[3], const std::atomic<bool>* cancel, std::string* error) {
    bool got = false;
    if (!runProbe(p, !first, xyz, got, cancel, error)) return false;
    // (a first run may only have calibrated the instrument: once more, for the reading)
    if (!got && first && !runProbe(p, true, xyz, got, cancel, error)) return false;
    return got;
}

void probeTarget(const double rgb[3], double whiteNits, double blackNits, double xyz[3]) {
    // BT.1886: L = a max(V + b, 0)^2.4, from the display's white and black.
    const double w = std::pow(std::max(whiteNits, 1e-6), 1 / 2.4), k = std::pow(std::max(blackNits, 0.0), 1 / 2.4);
    const double a = std::pow(w - k, 2.4), b = k / (w - k);
    double lin[3];
    for (int c = 0; c < 3; ++c) lin[c] = a * std::pow(std::max(std::clamp(rgb[c], 0.0, 1.0) + b, 0.0), 2.4);
    double m[9];
    primariesToXyz(Primaries::Bt709, m);
    matVec(m, lin, xyz);
}

std::vector<std::array<double, 3>> probeVerificationPatches() {
    std::vector<std::array<double, 3>> out;
    for (double g : {0.05, 0.1, 0.2, 0.35, 0.5, 0.65, 0.8, 1.0}) out.push_back({g, g, g});
    for (double v : {0.5, 0.75, 1.0}) {
        out.push_back({v, 0, 0}), out.push_back({0, v, 0}), out.push_back({0, 0, v});
        out.push_back({0, v, v}), out.push_back({v, 0, v}), out.push_back({v, v, 0});
    }
    // (skin, sky, foliage and a few others between)
    for (const auto& c : std::vector<std::array<double, 3>>{{0.76, 0.58, 0.48}, {0.45, 0.32, 0.26}, {0.38, 0.48, 0.61}, {0.35, 0.42, 0.25},
                                                            {0.85, 0.47, 0.17}, {0.31, 0.36, 0.67}, {0.77, 0.32, 0.38}, {0.62, 0.73, 0.25}})
        out.push_back(c);
    return out;
}

bool calibrateWithProbe(const ProbeProgram& p, const std::function<bool(const double rgb[3])>& show, ProbeCalibration& out,
                        const std::atomic<bool>* cancel, std::string* error, const std::function<void(double)>& progress, int lutSize) {
    out = ProbeCalibration();
    const std::vector<std::array<double, 3>> verify = probeVerificationPatches();
    const int total = 1 + 3 * kSteps + kCube * kCube * kCube + 2 * int(verify.size());
    bool first = true;
    auto read = [&](const double code[3], double xyz[3]) {
        // (as an 8-bit screen shows it)
        double rgb[3];
        for (int k = 0; k < 3; ++k) rgb[k] = std::round(std::clamp(code[k], 0.0, 1.0) * 255) / 255;
        if (cancelledProbe(cancel) || !show(rgb)) {
            if (error) *error = "Cancelled";
            return false;
        }
        // (the screen's settling waited in short steps, so a cancelled measurement ends at once)
        const auto settled = std::chrono::steady_clock::now() + std::chrono::duration<double>(std::max(0.0, p.settleSeconds));
        while (!cancelledProbe(cancel) && std::chrono::steady_clock::now() < settled) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (cancelledProbe(cancel)) {
            if (error) *error = "Cancelled";
            return false;
        }
        if (!readProbe(p, first, xyz, cancel, error)) return false;
        first = false;
        ++out.readings;
        if (progress) progress(double(out.readings) / total);
        return true;
    };
    DisplayModel m;
    const double black[3] = {0, 0, 0};
    if (!read(black, m.K)) return false;
    // The ramps: each channel's readings less black, against its full-on reading.
    double ramp[3][kSteps + 1][3] = {};
    for (int c = 0; c < 3; ++c)
        for (int i = 1; i <= kSteps; ++i) {
            double v[3] = {0, 0, 0};
            v[c] = double(i) / kSteps;
            if (!read(v, ramp[c][i])) return false;
            for (int k = 0; k < 3; ++k) ramp[c][i][k] -= m.K[k];
        }
    for (int c = 0; c < 3; ++c)
        for (int k = 0; k < 3; ++k) m.M[k * 3 + c] = ramp[c][kSteps][k];
    invertMatrix3(m.M, m.Minv);
    for (int c = 0; c < 3; ++c) {
        double prev = 0;
        for (int i = 1; i <= kSteps; ++i) {
            double s[3];
            matVec(m.Minv, ramp[c][i], s);
            prev = std::max(prev, std::pow(std::max(0.0, s[c]), 1 / 2.4));  // (rising, whatever the noise)
            m.root[c][i] = prev;
        }
        m.root[c][kSteps] = std::max(m.root[c][kSteps], 1e-9);
    }
    if (!(m.Minv[0] == m.Minv[0]) || !(m.M[4] > 0)) {
        if (error) *error = "The readings do not make a display (is the probe on the patch?)";
        return false;
    }
    // The cube: what it reads beyond the curves and matrix.
    for (int b = 0; b < kCube; ++b)
        for (int g = 0; g < kCube; ++g)
            for (int r = 0; r < kCube; ++r) {
                const double v[3] = {double(r) / (kCube - 1), double(g) / (kCube - 1), double(b) / (kCube - 1)};
                double got[3], model[3];
                if (!read(v, got)) return false;
                m.base(v, model);
                for (int k = 0; k < 3; ++k) m.residual[(b * kCube + g) * kCube + r][k] = got[k] - model[k];
            }
    // The target: the brightest D65 white the display reaches (a little under, to leave room), on its own black.
    {
        double s[3];
        double w[3];
        for (int k = 0; k < 3; ++k) w[k] = kD65[k];
        matVec(m.Minv, w, s);
        const double most = std::max({s[0], s[1], s[2]});
        out.whiteNits = most > 0 ? 0.97 / most : 0;
        out.blackNits = std::max(0.0, m.K[1]);
        if (!(out.whiteNits > out.blackNits * 10)) {
            if (error) *error = "The display measured too dim to calibrate";
            return false;
        }
    }
    // The LUT: for each code value, what reaches the target on this display.
    auto lut = std::make_shared<Lut3D>();
    lut->size = std::clamp(lutSize, 2, 129);
    const int N = lut->size;
    lut->data.resize(size_t(N) * N * N * 3);
    for (int b = 0; b < N; ++b) {
        if (cancelledProbe(cancel)) {
            if (error) *error = "Cancelled";
            return false;
        }
        for (int g = 0; g < N; ++g)
            for (int r = 0; r < N; ++r) {
                const double rgb[3] = {double(r) / (N - 1), double(g) / (N - 1), double(b) / (N - 1)};
                double t[3], v[3];
                probeTarget(rgb, out.whiteNits, out.blackNits, t);
                m.inverse(t, v);
                float* d = &lut->data[((size_t(b) * N + size_t(g)) * N + size_t(r)) * 3];
                for (int k = 0; k < 3; ++k) d[k] = float(v[k]);
            }
    }
    // Verification: the patches as they are, then through the LUT.
    const double white[3] = {kD65[0] * out.whiteNits, out.whiteNits, kD65[2] * out.whiteNits};
    for (int pass = 0; pass < 2; ++pass) {
        double sum = 0, most = 0;
        for (const auto& c : verify) {
            float f[3] = {float(c[0]), float(c[1]), float(c[2])};
            if (pass == 1) lut->apply(f[0], f[1], f[2]);
            const double v[3] = {f[0], f[1], f[2]};
            double got[3], want[3], la[3], lb[3];
            if (!read(v, got)) return false;
            probeTarget(c.data(), out.whiteNits, out.blackNits, want);
            labOf(got, white, la);
            labOf(want, white, lb);
            const double de = deltaE2000(la, lb);
            sum += de, most = std::max(most, de);
        }
        (pass ? out.meanAfter : out.meanBefore) = sum / double(verify.size());
        (pass ? out.maxAfter : out.maxBefore) = most;
    }
    out.lut = lut;
    if (progress) progress(1);
    return true;
}

}  // namespace montage
