#include "DpxHeader.h"

#include <QFile>
#include <QSaveFile>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "render/ColorSpace.h"

namespace montage {

namespace {

// Where the headers' fields are (byte offsets from the start of the file).
constexpr int kImageOffset = 4, kFileSize = 16, kGenericSize = 24, kIndustrySize = 28, kUserSize = 32;
constexpr int kFileName = 36, kCreated = 136, kCreator = 160, kProject = 260, kCopyright = 460;
constexpr int kElements = 770, kElement0 = 780, kElementSize = 72;  // (each element: transfer +21, colorimetric +22, data offset +28, description +40)
constexpr int kInputDevice = 1556, kInputSerial = 1588;
constexpr int kFilm = 1664, kTv = 1920, kHeaders = 2048;

struct Bytes {
    std::vector<uint8_t>& d;
    bool be;
    uint32_t u32(int at) const {
        const uint8_t* p = d.data() + at;
        return be ? uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]
                  : uint32_t(p[3]) << 24 | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0];
    }
    uint16_t u16(int at) const {
        const uint8_t* p = d.data() + at;
        return be ? uint16_t(p[0] << 8 | p[1]) : uint16_t(p[1] << 8 | p[0]);
    }
    void put32(int at, uint32_t v) {
        uint8_t* p = d.data() + at;
        for (int i = 0; i < 4; ++i) p[be ? i : 3 - i] = uint8_t(v >> (24 - 8 * i));
    }
    // (an undefined float is all ones, as DPX marks it)
    double r32(int at) const {
        const uint32_t v = u32(at);
        float f;
        std::memcpy(&f, &v, 4);
        return v == 0xFFFFFFFFu || !std::isfinite(f) ? 0.0 : double(f);
    }
    void putR32(int at, double v) {
        const float f = float(v);
        uint32_t u;
        std::memcpy(&u, &f, 4);
        put32(at, u);
    }
    std::string text(int at, int len) const {
        std::string s;
        for (int i = at; i < at + len; ++i) {
            const uint8_t c = d[size_t(i)];
            if (c == 0 || c == 0xFF) break;
            if (c < 32 || c > 126) return std::string();
            s += char(c);
        }
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    }
    // (a field filled to its length has no NUL after it: the film codes are two, four and six characters exactly)
    void putText(int at, int len, const std::string& s) {
        std::memset(d.data() + at, 0, size_t(len));
        std::memcpy(d.data() + at, s.data(), std::min(s.size(), size_t(len)));
    }
};

// Timecode as DPX holds it: hours, minutes, seconds and frames in binary-coded decimal.
uint32_t bcd(const std::string& tc) {
    int h, m, s, f;
    char a, b, c;
    if (std::sscanf(tc.c_str(), "%d%c%d%c%d%c%d", &h, &a, &m, &b, &s, &c, &f) != 7) return 0xFFFFFFFFu;
    auto two = [](int v) { return uint32_t((v / 10) % 10) << 4 | uint32_t(v % 10); };
    return two(h) << 24 | two(m) << 16 | two(s) << 8 | two(f);
}
std::string fromBcd(uint32_t v) {
    if (v == 0xFFFFFFFFu) return {};
    int part[4];
    for (int i = 0; i < 4; ++i) {
        const uint32_t b = (v >> (24 - 8 * i)) & 0xFF;
        if ((b >> 4) > 9 || (b & 15) > 9) return {};
        part[i] = int((b >> 4) * 10 + (b & 15));
    }
    char t[16];
    std::snprintf(t, sizeof t, "%02d:%02d:%02d:%02d", part[0], part[1], part[2], part[3]);
    return t;
}

}  // namespace

void dpxColourCodes(const std::string& colorSpaceId, int& transfer, int& colorimetric) {
    transfer = colorimetric = 0;  // (user-defined)
    const ColorSpace* cs = findColorSpace(colorSpaceId);
    if (!cs) return;
    switch (cs->transfer) {
        case Transfer::Linear: transfer = 2; break;
        case Transfer::Bt1886: transfer = 6; break;  // (ITU-R BT.709)
        case Transfer::Adx10:
        case Transfer::Adx16: transfer = 1; break;  // (printing density)
        case Transfer::Srgb:
        case Transfer::Pq:
        case Transfer::Hlg:
        case Transfer::Gamma22: break;
        default: transfer = 3; break;  // (a camera's or ACES's log)
    }
    if (cs->transfer == Transfer::Adx10 || cs->transfer == Transfer::Adx16) colorimetric = 1;
    else if (cs->primaries == Primaries::Bt709) colorimetric = 6;
}

bool readDpxHeader(const std::string& path, DpxHeader& out) {
    out = DpxHeader{};
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray head = f.read(kHeaders);
    if (head.size() < kFilm) return false;
    std::vector<uint8_t> d(head.begin(), head.end());
    d.resize(kHeaders, 0xFF);
    const bool be = std::memcmp(d.data(), "SDPX", 4) == 0;
    if (!be && std::memcmp(d.data(), "XPDS", 4) != 0) return false;
    Bytes b{d, be};
    out.bigEndian = be;
    out.fileName = b.text(kFileName, 100);
    out.created = b.text(kCreated, 24);
    out.creator = b.text(kCreator, 100);
    out.project = b.text(kProject, 200);
    out.copyright = b.text(kCopyright, 200);
    if (b.u16(kElements) >= 1 && b.u16(kElements) <= 8) {
        out.transfer = d[kElement0 + 21];
        out.colorimetric = d[kElement0 + 22];
        out.description = b.text(kElement0 + 40, 32);
    }
    out.inputDevice = b.text(kInputDevice, 32);
    out.inputSerial = b.text(kInputSerial, 32);
    // The industry headers, if the file has them (an image after them, or their size given).
    const uint32_t industry = b.u32(kIndustrySize), offset = b.u32(kImageOffset);
    if (head.size() >= kHeaders && offset >= uint32_t(kHeaders) && industry != 0) {
        out.filmMaker = b.text(kFilm, 2), out.filmType = b.text(kFilm + 2, 2), out.perfOffset = b.text(kFilm + 4, 2);
        out.prefix = b.text(kFilm + 6, 6), out.count = b.text(kFilm + 12, 4), out.format = b.text(kFilm + 16, 32);
        auto count = [&](int at) { return b.u32(at) == 0xFFFFFFFFu ? int64_t(-1) : int64_t(b.u32(at)); };
        out.framePosition = count(kFilm + 48), out.sequenceLength = count(kFilm + 52), out.heldCount = count(kFilm + 56);
        out.filmFrameRate = b.r32(kFilm + 60), out.shutterAngle = b.r32(kFilm + 64);
        out.frameId = b.text(kFilm + 68, 32), out.slate = b.text(kFilm + 100, 100);
        out.timecode = fromBcd(b.u32(kTv));
        out.userBits = b.u32(kTv + 4);
        out.interlace = d[kTv + 8] == 0xFF ? -1 : d[kTv + 8];
        out.tvFrameRate = b.r32(kTv + 20), out.gamma = b.r32(kTv + 28);
    }
    return true;
}

bool writeDpxHeader(const std::string& path, const DpxHeader& h, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    QFile in(QString::fromStdString(path));
    if (!in.open(QIODevice::ReadOnly)) return fail("Cannot open " + path);
    const QByteArray all = in.readAll();
    in.close();
    std::vector<uint8_t> d(all.begin(), all.end());
    if (d.size() < size_t(kFilm) || (std::memcmp(d.data(), "SDPX", 4) != 0 && std::memcmp(d.data(), "XPDS", 4) != 0))
        return fail(path + " is not a DPX file");
    Bytes b{d, std::memcmp(d.data(), "SDPX", 4) == 0};
    const uint32_t offset = b.u32(kImageOffset);
    if (offset < uint32_t(kFilm) || offset > d.size()) return fail(path + " has a damaged header");
    const bool userData = b.u32(kUserSize) != 0 && b.u32(kUserSize) != 0xFFFFFFFFu;
    // (an industry header size of none, or undefined (all ones), says the same: there are none)
    const bool noIndustry = b.u32(kIndustrySize) == 0 || b.u32(kIndustrySize) == 0xFFFFFFFFu;
    if ((offset < uint32_t(kHeaders) && userData && offset > uint32_t(kFilm)) || (offset >= uint32_t(kHeaders) && noIndustry)) {
        // No industry headers, with user data (or anything) between the file's headers and the picture: theirs put in
        // after the file's headers, undefined (all ones), and what followed (the user data, the picture) moved after
        // them unchanged, so the film and television fields are not written over it.
        const uint32_t moveBy = uint32_t(kHeaders - kFilm);
        d.insert(d.begin() + kFilm, moveBy, 0xFF);
        b.put32(kImageOffset, offset + moveBy);
        b.put32(kGenericSize, kFilm);
        b.put32(kIndustrySize, kHeaders - kFilm);
        const int elements = std::min<int>(b.u16(kElements), 8);
        for (int e = 0; e < elements; ++e) {
            const int at = kElement0 + e * kElementSize + 28;
            if (const uint32_t o = b.u32(at); o != 0xFFFFFFFFu && o >= uint32_t(kFilm)) b.put32(at, o + moveBy);
        }
        b.put32(kFileSize, uint32_t(d.size()));
    } else if (offset < uint32_t(kHeaders)) {
        // No industry headers (as FFmpeg writes it): theirs added, undefined (all ones), and the picture moved after.
        const uint32_t moveBy = uint32_t(kHeaders) - offset;
        d.insert(d.begin() + offset, moveBy, 0xFF);
        b.put32(kImageOffset, kHeaders);
        b.put32(kGenericSize, kFilm);
        b.put32(kIndustrySize, kHeaders - kFilm);
        const int elements = std::min<int>(b.u16(kElements), 8);
        for (int e = 0; e < elements; ++e) {
            const int at = kElement0 + e * kElementSize + 28;
            if (const uint32_t o = b.u32(at); o != 0xFFFFFFFFu && o >= offset) b.put32(at, o + moveBy);
        }
        b.put32(kFileSize, uint32_t(d.size()));
    }
    auto text = [&](int at, int len, const std::string& s) {
        if (!s.empty()) b.putText(at, len, s);
    };
    text(kFileName, 100, h.fileName), text(kCreated, 24, h.created), text(kCreator, 100, h.creator);
    text(kProject, 200, h.project), text(kCopyright, 200, h.copyright);
    if (h.transfer >= 0) d[kElement0 + 21] = uint8_t(h.transfer);
    if (h.colorimetric >= 0) d[kElement0 + 22] = uint8_t(h.colorimetric);
    text(kElement0 + 40, 32, h.description);
    text(kInputDevice, 32, h.inputDevice), text(kInputSerial, 32, h.inputSerial);
    text(kFilm, 2, h.filmMaker), text(kFilm + 2, 2, h.filmType), text(kFilm + 4, 2, h.perfOffset);
    text(kFilm + 6, 6, h.prefix), text(kFilm + 12, 4, h.count), text(kFilm + 16, 32, h.format);
    if (h.framePosition >= 0) b.put32(kFilm + 48, uint32_t(h.framePosition));
    if (h.sequenceLength >= 0) b.put32(kFilm + 52, uint32_t(h.sequenceLength));
    if (h.heldCount >= 0) b.put32(kFilm + 56, uint32_t(h.heldCount));
    if (h.filmFrameRate > 0) b.putR32(kFilm + 60, h.filmFrameRate);
    if (h.shutterAngle > 0) b.putR32(kFilm + 64, h.shutterAngle);
    text(kFilm + 68, 32, h.frameId), text(kFilm + 100, 100, h.slate);
    if (!h.timecode.empty()) b.put32(kTv, bcd(h.timecode));
    if (h.userBits != 0xFFFFFFFFu) b.put32(kTv + 4, h.userBits);
    if (h.interlace >= 0) d[kTv + 8] = uint8_t(h.interlace);
    if (h.tvFrameRate > 0) b.putR32(kTv + 20, h.tvFrameRate);
    if (h.gamma > 0) b.putR32(kTv + 28, h.gamma);
    QSaveFile out(QString::fromStdString(path));
    if (!out.open(QIODevice::WriteOnly) || out.write(reinterpret_cast<const char*>(d.data()), qint64(d.size())) != qint64(d.size()) ||
        !out.commit())
        return fail("Cannot write " + path);
    return true;
}

}  // namespace montage
