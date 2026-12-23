// Montage — ST 2094-60 dynamic HDR metadata and ST 2134 time labels in an MXF track file (see Dmcvt.h).
#include "render/Dmcvt.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>

#include <QDateTime>
#include <QFile>
#include <QUuid>

#include "core/AdaptiveHdrMetadata.h"
#include "render/AdaptiveHdr.h"
#include "render/ColorSpace.h"

namespace montage {

namespace {

using Bytes = std::vector<uint8_t>;
using Ul = std::array<uint8_t, 16>;

void put8(Bytes& b, uint64_t v) { b.push_back(uint8_t(v)); }
void put16(Bytes& b, uint64_t v) {
    b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v));
}
void put32(Bytes& b, uint64_t v) {
    for (int s = 24; s >= 0; s -= 8) b.push_back(uint8_t(v >> s));
}
void put64(Bytes& b, uint64_t v) {
    for (int s = 56; s >= 0; s -= 8) b.push_back(uint8_t(v >> s));
}
void putBytes(Bytes& b, const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
void putBytes(Bytes& b, const Bytes& v) { b.insert(b.end(), v.begin(), v.end()); }

Ul ul(const char* hex) {
    Ul u{};
    for (int i = 0; i < 16; ++i) {
        auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
        u[size_t(i)] = uint8_t(nib(hex[2 * i]) << 4 | nib(hex[2 * i + 1]));
    }
    return u;
}
std::string hexOf(const uint8_t* p, size_t n) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) s += digits[p[i] >> 4], s += digits[p[i] & 15];
    return s;
}
uint64_t be(const uint8_t* p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; ++i) v = v << 8 | p[i];
    return v;
}

void putBer4(Bytes& b, size_t n) {
    b.push_back(0x83);
    b.push_back(uint8_t(n >> 16));
    b.push_back(uint8_t(n >> 8));
    b.push_back(uint8_t(n));
}
Bytes klv(const Ul& key, const Bytes& value) {
    Bytes b(key.begin(), key.end());
    putBer4(b, value.size());
    putBytes(b, value);
    return b;
}

void putUtf16(Bytes& b, const std::string& text) {
    const QString s = QString::fromStdString(text);
    for (QChar c : s) put16(b, c.unicode());
}
std::string fromUtf16(const Bytes& b) {
    QString s;
    for (size_t i = 0; i + 1 < b.size(); i += 2) s += QChar(char16_t(b[i] << 8 | b[i + 1]));
    return s.toStdString();
}

using Uuid = std::array<uint8_t, 16>;
Uuid newUuid() {
    const QByteArray r = QUuid::createUuid().toRfc4122();
    Uuid u{};
    std::memcpy(u.data(), r.constData(), 16);
    return u;
}

// A local set: two-byte tags and lengths. An item longer than 64 KB cannot be written in one: the set is marked
// (`tooLong`) and the item left out, for the writer to refuse the file rather than write a length cut to 16 bits.
struct Set {
    Bytes body;
    bool tooLong = false;
    void item(uint16_t tag, const Bytes& v) {
        if (v.size() > 0xffff) {
            tooLong = true;
            return;
        }
        put16(body, tag);
        put16(body, v.size());
        putBytes(body, v);
    }
    void u8(uint16_t tag, uint64_t v) { item(tag, {uint8_t(v)}); }
    void u16(uint16_t tag, uint64_t v) {
        Bytes b;
        put16(b, v);
        item(tag, b);
    }
    void u32(uint16_t tag, uint64_t v) {
        Bytes b;
        put32(b, v);
        item(tag, b);
    }
    void i64(uint16_t tag, int64_t v) {
        Bytes b;
        put64(b, uint64_t(v));
        item(tag, b);
    }
    void rational(uint16_t tag, int64_t num, int64_t den) {
        Bytes b;
        put32(b, uint64_t(num));
        put32(b, uint64_t(den));
        item(tag, b);
    }
    void uuid(uint16_t tag, const Uuid& u) { item(tag, Bytes(u.begin(), u.end())); }
    void label(uint16_t tag, const char* hex) {
        const Ul u = ul(hex);
        item(tag, Bytes(u.begin(), u.end()));
    }
    void refs(uint16_t tag, const std::vector<Uuid>& ids) {
        Bytes b;
        put32(b, ids.size());
        put32(b, 16);
        for (const Uuid& u : ids) putBytes(b, u.data(), 16);
        item(tag, b);
    }
    void text(uint16_t tag, const std::string& s) {
        Bytes b;
        putUtf16(b, s);
        item(tag, b);
    }
};

// ---- Labels -------------------------------------------------------------------------------------------------------

constexpr const char* kApp6Set = "060e2b34025301010531020500000000";           // DMCVT Application 6 Set
constexpr const char* kApp6Coding = "060e2b340401010d0404010202050000";        // Data Essence Coding: application #6
constexpr const char* kDmcvtContainer = "060e2b340401010d0d010301021a0100";    // MXF-GC Frame-Wrapped DMCVT Data
constexpr const char* kDmcvtElement = "060e2b34010201010d01030117010e01";      // its element (track number 17010e01)
constexpr uint32_t kDmcvtTrackNumber = 0x17010e01;
constexpr const char* kTargetSubDescriptor = "060e2b34025301010d01010101017500";
constexpr const char* kDataDescriptor = "060e2b34025301010d01010101014300";    // Generic Data Essence Descriptor
constexpr const char* kOp1a = "060e2b34040101010d01020101010100";
constexpr const char* kDataDef = "060e2b34040101010103020203000000";
constexpr const char* kDescriptiveDef = "060e2b34040101010103020110000000";
constexpr const char* kHeaderPartition = "060e2b34020501010d01020101020400";   // closed, complete
constexpr const char* kBodyPartition = "060e2b34020501010d01020101030400";
constexpr const char* kFooterPartition = "060e2b34020501010d01020101040400";
constexpr const char* kPrimer = "060e2b34020501010d01020101050100";
constexpr const char* kIndexSegment = "060e2b34025301010d01020101100100";
constexpr const char* kRip = "060e2b34020501010d01020101110100";
constexpr uint32_t kIndexSid = 129, kBodySid = 1;
// DMS-TLC (ST 2134): its sets and the TLC Basic Timecode Annotated Profile's scheme label.
constexpr const char* kTlcTrack = "060e2b34025301010d01040106020100";
constexpr const char* kTlcSequence = "060e2b34025301010d01040106020200";
constexpr const char* kTlcSegment = "060e2b34025301010d01040106020500";
constexpr const char* kTlcLabel = "060e2b34025301010d01040106020600";
constexpr const char* kTlcSourceName = "060e2b34025301010d01040106030200";
constexpr const char* kTlcSourceIdentifier = "060e2b34025301010d01040106030300";
constexpr const char* kTlcMediaCount = "060e2b34025301010d01040106030600";
constexpr const char* kTlcBasicTimecode = "060e2b34025301010d01040106030800";
constexpr const char* kTlcAnnotatedProfile = "060e2b340401010d0d01040106020000";

// The local tags the header uses: ST 377-1's static ones, and dynamic ones for ST 2094-2's sub-descriptor and
// DMS-TLC's properties (numbered down from 0xffff).
struct PrimerEntry {
    uint16_t tag;
    const char* ul;
};
constexpr uint16_t kSubDescriptors = 0xffff, kAppId = 0xfffe, kAppVersion = 0xfffd, kPrimaries = 0xfffc, kWhite = 0xfffb,
                   kMaxLum = 0xfffa, kMinLum = 0xfff9, kTlcItems = 0xfff8, kTlcName = 0xfff7, kTlcIdentifier = 0xfff6,
                   kTlcIdentifierKind = 0xfff5, kItemRate = 0xfff4, kItemDuration = 0xfff3, kTlcCount = 0xfff2,
                   kTcStart = 0xfff1, kTcBase = 0xfff0, kTcDrop = 0xffef;
const PrimerEntry kPrimerEntries[] = {
    {0x0201, "060e2b34010101020407010000000000"},  // DataDefinition
    {0x0202, "060e2b34010101020702020101030000"},  // Duration
    {0x0601, "060e2b34010101020702010303030000"},  // EventStartPosition
    {0x1001, "060e2b34010101020601010406090000"},  // StructuralComponents
    {0x1101, "060e2b34010101020601010301000000"},  // SourcePackageID
    {0x1102, "060e2b34010101020601010302000000"},  // SourceTrackID
    {0x1201, "060e2b34010101020702010301040000"},  // StartPosition
    {0x1901, "060e2b34010101020601010405010000"},  // Packages
    {0x1902, "060e2b34010101020601010405020000"},  // EssenceContainerData
    {0x2701, "060e2b34010101020601010601000000"},  // LinkedPackageUID
    {0x3001, "060e2b34010101010406010100000000"},  // SampleRate
    {0x3002, "060e2b34010101010406010200000000"},  // ContainerDuration
    {0x3004, "060e2b34010101020601010401020000"},  // EssenceContainer
    {0x3006, "060e2b34010101050601010305000000"},  // LinkedTrackID
    {0x3b02, "060e2b34010101020702011002040000"},  // LastModifiedDate
    {0x3b03, "060e2b34010101020601010402010000"},  // ContentStorage
    {0x3b05, "060e2b34010101020301020105000000"},  // Version
    {0x3b06, "060e2b34010101020601010406040000"},  // Identifications
    {0x3b09, "060e2b34010101050102020300000000"},  // OperationalPattern
    {0x3b0a, "060e2b34010101050102021002010000"},  // EssenceContainers
    {0x3b0b, "060e2b34010101050102021002020000"},  // DMSchemes
    {0x3c01, "060e2b34010101020520070102010000"},  // CompanyName
    {0x3c02, "060e2b34010101020520070103010000"},  // ProductName
    {0x3c04, "060e2b34010101020520070105010000"},  // VersionString
    {0x3c05, "060e2b34010101020520070107000000"},  // ProductUID
    {0x3c06, "060e2b34010101020702011002030000"},  // ModificationDate
    {0x3c09, "060e2b34010101020520070101000000"},  // ThisGenerationUID
    {0x3c0a, "060e2b34010101010101150200000000"},  // InstanceUID
    {0x3e01, "060e2b34010101030403030200000000"},  // DataEssenceCoding
    {0x3f05, "060e2b34010101040406020100000000"},  // EditUnitByteCount
    {0x3f06, "060e2b34010101040103040500000000"},  // IndexSID
    {0x3f07, "060e2b34010101040103040400000000"},  // BodySID
    {0x3f08, "060e2b34010101040404040101000000"},  // SliceCount
    {0x3f0a, "060e2b34010101050404040205000000"},  // IndexEntryArray
    {0x3f0b, "060e2b34010101050530040600000000"},  // IndexEditRate
    {0x3f0c, "060e2b340101010507020103010a0000"},  // IndexStartPosition
    {0x3f0d, "060e2b34010101050702020101020000"},  // IndexDuration
    {0x4401, "060e2b34010101010101151000000000"},  // PackageUID
    {0x4402, "060e2b34010101010103030201000000"},  // Name
    {0x4403, "060e2b34010101020601010406050000"},  // Tracks
    {0x4404, "060e2b34010101020702011002050000"},  // PackageModifiedDate
    {0x4405, "060e2b34010101020702011001030000"},  // PackageCreationDate
    {0x4701, "060e2b34010101020601010402030000"},  // Descriptor
    {0x4801, "060e2b34010101020107010100000000"},  // TrackID
    {0x4802, "060e2b34010101020107010201000000"},  // TrackName
    {0x4803, "060e2b34010101020601010402040000"},  // Sequence
    {0x4804, "060e2b34010101020104010300000000"},  // TrackNumber
    {0x4901, "060e2b34010101020530040200000000"},  // EventEditRate
    {0x4902, "060e2b340101010507020103010b0000"},  // EventOrigin
    {0x4b01, "060e2b34010101020530040500000000"},  // EditRate
    {0x4b02, "060e2b34010101020702010301030000"},  // Origin
    {0x6101, "060e2b340101010206010104020c0000"},  // DMFramework
    {kSubDescriptors, "060e2b34010101090601010406100000"},
    {kAppId, "060e2b340101010e0531020100000000"},
    {kAppVersion, "060e2b340101010e0531020200000000"},
    {kPrimaries, "060e2b340101010e0531020900000000"},
    {kWhite, "060e2b340101010e0531020a00000000"},
    {kMaxLum, "060e2b340101010e0531020b00000000"},
    {kMinLum, "060e2b340101010e0531020c00000000"},
    {kTlcItems, "060e2b340101010e0406060201000000"},
    {kTlcName, "060e2b340101010e0406060301000000"},
    {kTlcIdentifier, "060e2b340101010e0406060302000000"},
    {kTlcIdentifierKind, "060e2b340101010e0406060303000000"},
    {kItemRate, "060e2b340101010e0406060305000000"},
    {kItemDuration, "060e2b340101010e0406060306000000"},
    {kTlcCount, "060e2b340101010e0406060307000000"},
    {kTcStart, "060e2b340101010e040606031c000000"},
    {kTcBase, "060e2b340101010e040606031d000000"},
    {kTcDrop, "060e2b340101010e040606031e000000"},
};

// ---- The application set ----------------------------------------------------------------------------------------

Bytes rationalArray(const double* v, int n, int64_t den) {
    Bytes b;
    put32(b, uint64_t(n));
    put32(b, 8);
    for (int i = 0; i < n; ++i) {
        put32(b, uint64_t(std::llround(v[i] * double(den))));
        put32(b, uint64_t(den));
    }
    return b;
}
Bytes pair16(int a, int b) {
    Bytes v;
    put32(v, 2);
    put32(v, 2);
    put16(v, uint64_t(a));
    put16(v, uint64_t(b));
    return v;
}

int narrowCode(double e) { return int(std::lround(64 + 876 * std::clamp(e, 0.0, 1.09))); }

}  // namespace

std::vector<uint8_t> hdrSdrLevelsSet(const HdrSdrLevels& l) {
    Set s;
    s.u8(0x3601, 6);  // ApplicationIdentifier
    s.u8(0x3602, 0);  // ApplicationVersion
    s.u32(0x3604, uint64_t(std::max<int64_t>(0, l.start)));
    s.u32(0x3605, uint64_t(std::max<int64_t>(0, l.duration)));
    s.item(0x3606, pair16(0, 0));
    s.item(0x3607, pair16(std::max(0, l.width - 1), std::max(0, l.height - 1)));
    s.u8(0x3608, 0);  // WindowNumber
    s.item(0x3609, rationalArray(l.primaries, 6, 10000));
    s.item(0x360a, rationalArray(l.white, 2, 10000));
    s.rational(0x360b, std::llround(l.maxLuminance * 100), 100);
    s.rational(0x360c, std::llround(l.minLuminance * 10000), 10000);
    s.u8(0x3642, uint64_t(l.transfer));
    s.u8(0x3643, uint64_t(l.range));
    s.u16(0x3644, uint64_t(l.hdrDiffuseWhite));
    s.u16(0x3645, uint64_t(l.sdrDiffuseWhite));
    if (l.hdrReference >= 0 && l.sdrReference >= 0) {
        s.u16(0x3646, uint64_t(l.hdrReference));
        s.u16(0x3647, uint64_t(l.sdrReference));
    }
    if (l.hdrForSdrMax >= 0) {
        s.u16(0x3648, uint64_t(l.hdrForSdrMax));
        s.u16(0x3649, 940);
    }
    if (l.hdrExtendedMin >= 0 && l.sdrExtendedMin >= 0) {
        s.u8(0x364a, uint64_t(l.hdrExtendedMin));
        s.u8(0x364b, uint64_t(l.sdrExtendedMin));
    }
    if (l.hdrForSdrExtendedMax >= 0 && l.sdrExtendedMax >= 0) {
        s.u16(0x364c, uint64_t(l.hdrForSdrExtendedMax));
        s.u16(0x364d, uint64_t(l.sdrExtendedMax));
    }
    return klv(ul(kApp6Set), s.body);
}

bool parseHdrSdrLevelsSet(const uint8_t* data, size_t size, HdrSdrLevels& l, size_t* used) {
    const Ul key = ul(kApp6Set);
    if (size < 20 || std::memcmp(data, key.data(), 16) != 0) return false;
    size_t at = 16, length = 0;
    if (data[at] < 0x80) {
        length = data[at++];
    } else {
        const int n = data[at++] & 0x7f;
        if (n > 8 || at + size_t(n) > size) return false;
        length = size_t(be(data + at, n));
        at += size_t(n);
    }
    if (length > size - at) return false;  // (not at + length: an 8-byte length wraps it)
    if (used) *used = at + length;
    l = HdrSdrLevels{};
    bool app = false, version = false;
    const size_t end = at + length;
    auto rationals = [](const uint8_t* v, size_t n, double* out, int want) {
        if (n < 8 || be(v, 4) != uint64_t(want) || be(v + 4, 4) != 8 || n < 8 + 8 * size_t(want)) return false;
        for (int i = 0; i < want; ++i) {
            const double num = double(be(v + 8 + 8 * i, 4)), den = double(be(v + 12 + 8 * i, 4));
            out[i] = den > 0 ? num / den : 0;
        }
        return true;
    };
    while (at + 4 <= end) {
        const unsigned tag = unsigned(be(data + at, 2));
        const size_t n = size_t(be(data + at + 2, 2));
        const uint8_t* v = data + at + 4;
        if (at + 4 + n > end) return false;
        // (a code value is ten bits, in one byte or two: the informative example has the extended range minimum
        // anchors in one byte each and the other code values in two, and a set giving every code value two bytes reads
        // the same; one of another width is not read, as if not sent)
        const int u = n == 1 ? v[0] : n == 2 ? int(be(v, 2)) : -1;
        switch (tag) {
            case 0x3601: app = n == 1 && v[0] == 6; break;
            case 0x3602: version = n == 1 && v[0] == 0; break;
            case 0x3604: l.start = int64_t(be(v, int(std::min<size_t>(n, 4)))); break;
            case 0x3605: l.duration = int64_t(be(v, int(std::min<size_t>(n, 4)))); break;
            case 0x3607:
                if (n >= 12) l.width = int(be(v + 8, 2)) + 1, l.height = int(be(v + 10, 2)) + 1;
                break;
            case 0x3609: rationals(v, n, l.primaries, 6); break;
            case 0x360a: rationals(v, n, l.white, 2); break;
            case 0x360b:
                if (n == 8 && be(v + 4, 4)) l.maxLuminance = double(be(v, 4)) / double(be(v + 4, 4));
                break;
            case 0x360c:
                if (n == 8 && be(v + 4, 4)) l.minLuminance = double(be(v, 4)) / double(be(v + 4, 4));
                break;
            case 0x3642: l.transfer = u; break;
            case 0x3643: l.range = u; break;
            case 0x3644: l.hdrDiffuseWhite = u; break;
            case 0x3645: l.sdrDiffuseWhite = u; break;
            case 0x3646: l.hdrReference = u; break;
            case 0x3647: l.sdrReference = u; break;
            case 0x3648: l.hdrForSdrMax = u; break;
            case 0x364a: l.hdrExtendedMin = u; break;
            case 0x364b: l.sdrExtendedMin = u; break;
            case 0x364c: l.hdrForSdrExtendedMax = u; break;
            case 0x364d: l.sdrExtendedMax = u; break;
            default: break;
        }
        at += 4 + n;
    }
    return app && version;
}

std::vector<std::string> hdrSdrLevelsProblems(const HdrSdrLevels& l) {
    std::vector<std::string> p;
    const bool narrow = l.range == 0;
    const int lo = narrow ? 64 : 0, hi = narrow ? 940 : 1023;
    auto nominalHdr = [&](int v, const char* name) {
        if (v < lo || v > hi) p.push_back(std::string(name) + " " + std::to_string(v) + " is outside the HDR nominal range");
    };
    auto nominalSdr = [&](int v, const char* name) {
        if (v < 64 || v > 940) p.push_back(std::string(name) + " " + std::to_string(v) + " is outside the SDR nominal range");
    };
    if (l.transfer != 0 && l.transfer != 1) p.push_back("HDRTransferFunction is neither HLG nor PQ");
    if (l.range != 0 && l.range != 1) p.push_back("HDRNominalRange is neither narrow nor full");
    nominalHdr(l.hdrDiffuseWhite, "HDRDiffuseWhite");
    nominalSdr(l.sdrDiffuseWhite, "SDRDiffuseWhite");
    if ((l.hdrReference >= 0) != (l.sdrReference >= 0)) p.push_back("The reference level anchor is half there");
    if (l.hdrReference >= 0) nominalHdr(l.hdrReference, "HDRReferenceLevel"), nominalSdr(l.sdrReference, "SDRReferenceLevel");
    if (l.hdrForSdrMax >= 0) nominalHdr(l.hdrForSdrMax, "HDRLevelForSDRNominalRangeMax");
    const bool extended = l.hdrExtendedMin >= 0 || l.hdrForSdrExtendedMax >= 0;
    if (extended && !narrow) p.push_back("Extended range anchors are sent for a full-range HDR signal");
    if ((l.hdrExtendedMin >= 0) != (l.sdrExtendedMin >= 0)) p.push_back("The extended range minimum anchor is half there");
    else if (l.hdrExtendedMin >= 0 && (l.hdrExtendedMin < 4 || l.hdrExtendedMin > 63 || l.sdrExtendedMin < 4 || l.sdrExtendedMin > 63))
        p.push_back("The extended range minimum anchor is outside 4 to 63");
    if (extended && l.hdrForSdrExtendedMax < 0) p.push_back("Extended range anchors without SDRExtendedRangeMaxAnchor");
    if (l.hdrForSdrExtendedMax >= 0 && (l.hdrForSdrExtendedMax < 64 || l.hdrForSdrExtendedMax > 1019))
        p.push_back("HDRLevelForSDRExtendedRangeMax is outside 64 to 1019");
    if (l.hdrForSdrExtendedMax >= 0 && (l.sdrExtendedMax < 941 || l.sdrExtendedMax > 1019)) p.push_back("SDRExtendedRangeMax is outside 941 to 1019");
    // 6.5's three conditions (an anchor not sent takes no part).
    if (l.sdrDiffuseWhite == 940 && l.hdrForSdrMax >= 0 && l.hdrDiffuseWhite != l.hdrForSdrMax)
        p.push_back("SDR diffuse white is 940 but HDRDiffuseWhite is not HDRLevelForSDRNominalRangeMax");
    if (l.hdrReference >= 0 && l.hdrReference > l.hdrDiffuseWhite) p.push_back("HDRReferenceLevel is above HDRDiffuseWhite");
    if (l.hdrForSdrMax >= 0 && l.hdrDiffuseWhite > l.hdrForSdrMax) p.push_back("HDRDiffuseWhite is above HDRLevelForSDRNominalRangeMax");
    if (l.hdrForSdrExtendedMax >= 0 && l.hdrForSdrMax >= 0 && l.hdrForSdrMax >= l.hdrForSdrExtendedMax)
        p.push_back("HDRLevelForSDRNominalRangeMax is not below HDRLevelForSDRExtendedRangeMax");
    if (l.sdrReference >= 0 && l.sdrReference > l.sdrDiffuseWhite) p.push_back("SDRReferenceLevel is above SDRDiffuseWhite");
    return p;
}

HdrSdrLevels hdrSdrLevelsOf(const AdaptiveHdr& given, const ColorSpace& out, double peakNits, int width, int height) {
    HdrSdrLevels l;
    l.width = width, l.height = height;
    l.transfer = out.transfer == Transfer::Hlg ? 0 : 1;
    l.range = 0;
    double xy[8];
    if (primariesChromaticities(out.primaries, xy)) {
        std::copy(xy, xy + 6, l.primaries);
        l.white[0] = xy[6], l.white[1] = xy[7];
    }
    l.maxLuminance = out.transfer == Transfer::Hlg ? 1000 : peakNits;
    // The scene's SDR rendition: its own gain curve, else the standard's for its headroom.
    AdaptiveHdr md = given;
    if (!md.toneMap && md.baseline > 0) {
        md.toneMap = md.computed = true;
        computeAdaptiveCurves(md);
    }
    const double white = md.referenceWhite > 0 ? md.referenceWhite : 203;
    // SDR light (1 = SDR's nominal peak, which is reference white at headroom 0) that HDR light `x` (relative to
    // reference white) becomes; it rises with x.
    auto sdrOf = [&](double x) {
        if (!md.toneMap) return x;
        const double c[3] = {x, x, x};
        double g[3];
        adaptiveGain(md, c, 0, g);
        return x * std::exp2(g[0]);
    };
    // The HDR light that becomes SDR light `target` (bisection on a log scale up to the scene's own headroom and past it).
    auto hdrFor = [&](double target) {
        double a = 1.0 / 1024, b = 64;
        if (sdrOf(b) < target) return b;
        for (int i = 0; i < 60; ++i) {
            const double m = std::sqrt(a * b);
            (sdrOf(m) < target ? a : b) = m;
        }
        return std::sqrt(a * b);
    };
    auto hdrCode = [&](double x) { return narrowCode(nitsToCode(out, std::min(x * white, 10000.0))); };
    auto sdrCode = [&](double light) { return narrowCode(fromLinear(Transfer::Bt1886, std::max(0.0, light))); };
    l.hdrDiffuseWhite = hdrCode(1);
    l.sdrDiffuseWhite = std::min(940, sdrCode(sdrOf(1)));
    // BT.2408's 18 % grey card: 26 cd/m² at 203 (as far below the scene's own reference white).
    const double grey = 26.0 / 203;
    l.hdrReference = hdrCode(grey);
    l.sdrReference = std::min(l.sdrDiffuseWhite, sdrCode(sdrOf(grey)));
    l.hdrForSdrMax = std::max(l.hdrDiffuseWhite, std::min(940, hdrCode(hdrFor(1))));
    if (l.sdrDiffuseWhite == 940) l.hdrDiffuseWhite = l.hdrForSdrMax;  // (6.5's first condition)
    // Narrow range: super-black passes straight through, and the HDR level that becomes the top of SDR's extended
    // range (1019, its light (955/876)^2.4) above the nominal anchor.
    l.hdrExtendedMin = l.sdrExtendedMin = 4;
    l.sdrExtendedMax = 1019;
    const double top = std::pow(955.0 / 876, 2.4);
    l.hdrForSdrExtendedMax = std::clamp(hdrCode(hdrFor(top)), l.hdrForSdrMax + 1, 1019);
    return l;
}

bool hdrSdrLevelsForRange(const Project& p, const Sequence& s, FrameTime from, FrameTime to, const ColorSpace& out, double peakNits,
                          std::vector<HdrSdrLevels>& scenes, std::string* error) {
    scenes.clear();
    std::vector<AdaptiveHdrScene> adaptive;
    if (!adaptiveHdrForRange(p, s, from, to, out, peakNits, true, adaptive, error)) return false;
    for (const AdaptiveHdrScene& sc : adaptive) {
        const FrameTime a = std::max(sc.start, from), b = std::min(sc.end, to);
        if (b <= a) continue;
        HdrSdrLevels l = hdrSdrLevelsOf(sc.md, out, peakNits, s.width, s.height);
        l.start = a - from;
        l.duration = b - a;
        scenes.push_back(l);
    }
    return true;
}

// ---- The track file -------------------------------------------------------------------------------------------------

namespace {

Bytes umidOf(const Uuid& material) {
    Bytes b;
    const Ul u = ul("060a2b340101010501010f2013000000");
    putBytes(b, u.data(), 16);
    putBytes(b, material.data(), 16);
    return b;
}

Bytes timestamp() {
    const QDateTime now = QDateTime::currentDateTimeUtc();
    Bytes b;
    put16(b, uint64_t(now.date().year()));
    put8(b, uint64_t(now.date().month()));
    put8(b, uint64_t(now.date().day()));
    put8(b, uint64_t(now.time().hour()));
    put8(b, uint64_t(now.time().minute()));
    put8(b, uint64_t(now.time().second()));
    put8(b, uint64_t(now.time().msec() / 4));
    return b;
}

Bytes partitionPack(const char* key, uint64_t self, uint64_t previous, uint64_t footer, uint64_t headerBytes, uint64_t indexBytes,
                    uint32_t indexSid, uint32_t bodySid) {
    Bytes v;
    put16(v, 1);
    put16(v, 3);
    put32(v, 1);  // KAG
    put64(v, self);
    put64(v, previous);
    put64(v, footer);
    put64(v, headerBytes);
    put64(v, indexBytes);
    put32(v, indexSid);
    put64(v, 0);  // body offset
    put32(v, bodySid);
    const Ul op = ul(kOp1a), ec = ul(kDmcvtContainer);
    putBytes(v, op.data(), 16);
    put32(v, 1);
    put32(v, 16);
    putBytes(v, ec.data(), 16);
    return klv(ul(key), v);
}

}  // namespace

bool writeDmcvtMxf(const std::string& path, Rational rate, int64_t frames, const std::vector<HdrSdrLevels>& scenes,
                   const std::vector<TimeLabel>& labels, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (!rate.valid() || frames <= 0) return fail("A DMCVT track file needs an edit rate and at least one frame");
    for (const HdrSdrLevels& l : scenes)
        if (const auto problems = hdrSdrLevelsProblems(l); !problems.empty()) return fail("ST 2094-60 metadata out of its rules: " + problems.front());
    // ---- The essence: each frame's sets.
    Bytes essence;
    std::vector<uint64_t> offsets;
    const Ul element = ul(kDmcvtElement);
    for (int64_t f = 0; f < frames; ++f) {
        Bytes value;
        for (const HdrSdrLevels& l : scenes)
            if (f >= l.start && f < l.start + l.duration) putBytes(value, hdrSdrLevelsSet(l));
        offsets.push_back(essence.size());
        putBytes(essence, klv(element, value));
    }
    // ---- The header metadata.
    std::map<std::string, Uuid> id;
    auto idOf = [&](const std::string& role) -> const Uuid& {
        auto [it, fresh] = id.try_emplace(role);
        if (fresh) it->second = newUuid();
        return it->second;
    };
    const Bytes now = timestamp();
    const Bytes fileUmid = umidOf(idOf("file-material")), materialUmid = umidOf(idOf("material-material"));
    Bytes header;
    {
        Bytes primer;
        put32(primer, std::size(kPrimerEntries));
        put32(primer, 18);
        for (const PrimerEntry& e : kPrimerEntries) {
            put16(primer, e.tag);
            const Ul u = ul(e.ul);
            putBytes(primer, u.data(), 16);
        }
        putBytes(header, klv(ul(kPrimer), primer));
    }
    bool tooLong = false;  // (an item past 64 KB: see Set)
    auto addSet = [&](const char* key, const Set& s) {
        tooLong |= s.tooLong;
        putBytes(header, klv(ul(key), s.body));
    };
    auto emitKind = [&](uint8_t kind, const Set& s) {
        tooLong |= s.tooLong;
        Ul key = ul("060e2b34025301010d01010101010000");
        key[14] = kind;
        putBytes(header, klv(key, s.body));
    };
    {
        Set s;
        s.uuid(0x3c0a, idOf("preface"));
        s.item(0x3b02, now);
        s.u16(0x3b05, 0x0103);
        s.refs(0x3b06, {idOf("identification")});
        s.uuid(0x3b03, idOf("storage"));
        s.label(0x3b09, kOp1a);
        Bytes ecs;
        put32(ecs, 1);
        put32(ecs, 16);
        const Ul ec = ul(kDmcvtContainer);
        putBytes(ecs, ec.data(), 16);
        s.item(0x3b0a, ecs);
        Bytes schemes;
        put32(schemes, labels.empty() ? 0 : 1);
        put32(schemes, 16);
        if (!labels.empty()) {
            const Ul scheme = ul(kTlcAnnotatedProfile);
            putBytes(schemes, scheme.data(), 16);
        }
        s.item(0x3b0b, schemes);
        emitKind(0x2f, s);
    }
    {
        Set s;
        s.uuid(0x3c0a, idOf("identification"));
        s.uuid(0x3c09, idOf("generation"));
        s.text(0x3c01, "Montage");
        s.text(0x3c02, "Montage");
        s.text(0x3c04, MONTAGE_VERSION);
        s.uuid(0x3c05, Uuid{0x5c, 0x1f, 0x7a, 0x3e, 0x92, 0x0d, 0x4b, 0x6a, 0xb1, 0x47, 0x2e, 0x8c, 0x60, 0xd5, 0x13, 0xa9});
        s.item(0x3c06, now);
        emitKind(0x30, s);
    }
    {
        Set s;
        s.uuid(0x3c0a, idOf("storage"));
        s.refs(0x1901, {idOf("material"), idOf("file")});
        s.refs(0x1902, {idOf("container-data")});
        emitKind(0x18, s);
    }
    {
        Set s;
        s.uuid(0x3c0a, idOf("container-data"));
        s.item(0x2701, fileUmid);
        s.u32(0x3f06, kIndexSid);
        s.u32(0x3f07, kBodySid);
        emitKind(0x23, s);
    }
    auto track = [&](const std::string& role, uint32_t trackId, uint32_t number, const std::string& name) {
        Set s;
        s.uuid(0x3c0a, idOf(role));
        s.u32(0x4801, trackId);
        s.u32(0x4804, number);
        s.text(0x4802, name);
        s.uuid(0x4803, idOf(role + "-sequence"));
        s.rational(0x4b01, rate.num, rate.den);
        s.i64(0x4b02, 0);
        emitKind(0x3b, s);
        Set q;
        q.uuid(0x3c0a, idOf(role + "-sequence"));
        q.label(0x0201, kDataDef);
        q.i64(0x0202, frames);
        q.refs(0x1001, {idOf(role + "-clip")});
        emitKind(0x0f, q);
    };
    auto clip = [&](const std::string& role, const Bytes& package, uint32_t sourceTrack) {
        Set s;
        s.uuid(0x3c0a, idOf(role + "-clip"));
        s.label(0x0201, kDataDef);
        s.i64(0x0202, frames);
        s.i64(0x1201, 0);
        s.item(0x1101, package);
        s.u32(0x1102, sourceTrack);
        emitKind(0x11, s);
    };
    {
        Set s;
        s.uuid(0x3c0a, idOf("material"));
        s.item(0x4401, materialUmid);
        s.text(0x4402, "Dynamic HDR metadata");
        s.item(0x4405, now);
        s.item(0x4404, now);
        std::vector<Uuid> tracks = {idOf("mp-track")};
        if (!labels.empty()) tracks.push_back(idOf("tlc-track"));
        s.refs(0x4403, tracks);
        emitKind(0x36, s);
    }
    track("mp-track", 1, 0, "Data");
    clip("mp-track", fileUmid, 1);
    if (!labels.empty()) {
        // DMS-TLC: the event track (its edit rate the file's, so its positions are frames), a sequence, a segment a label.
        Set t;
        t.uuid(0x3c0a, idOf("tlc-track"));
        t.u32(0x4801, 2);
        t.u32(0x4804, 0);
        t.text(0x4802, "TLC");
        t.uuid(0x4803, idOf("tlc-sequence"));
        t.rational(0x4901, rate.num, rate.den);
        t.i64(0x4902, 0);
        addSet(kTlcTrack, t);
        std::vector<Uuid> segments;
        for (size_t i = 0; i < labels.size(); ++i) segments.push_back(idOf("tlc-segment-" + std::to_string(i)));
        Set q;
        q.uuid(0x3c0a, idOf("tlc-sequence"));
        q.label(0x0201, kDescriptiveDef);
        q.i64(0x0202, frames);
        q.refs(0x1001, segments);
        addSet(kTlcSequence, q);
        for (size_t i = 0; i < labels.size(); ++i) {
            const TimeLabel& l = labels[i];
            const std::string n = std::to_string(i);
            Set g;
            g.uuid(0x3c0a, segments[i]);
            g.label(0x0201, kDescriptiveDef);
            g.i64(0x0202, l.duration);
            g.i64(0x0601, l.count);
            g.uuid(0x6101, idOf("tlc-label-" + n));
            addSet(kTlcSegment, g);
            std::vector<Uuid> items = {idOf("tlc-count-" + n)};
            if (!l.sourceName.empty()) items.push_back(idOf("tlc-name-" + n));
            if (!l.identifier.empty()) items.push_back(idOf("tlc-id-" + n));
            if (l.hasTimecode()) items.push_back(idOf("tlc-tc-" + n));
            Set lb;
            lb.uuid(0x3c0a, idOf("tlc-label-" + n));
            lb.refs(kTlcItems, items);
            addSet(kTlcLabel, lb);
            Set c;
            c.uuid(0x3c0a, idOf("tlc-count-" + n));
            c.rational(kItemRate, rate.num, rate.den);
            c.i64(kItemDuration, l.duration);
            c.i64(kTlcCount, l.count);
            addSet(kTlcMediaCount, c);
            if (!l.sourceName.empty()) {
                Set nm;
                nm.uuid(0x3c0a, idOf("tlc-name-" + n));
                nm.text(kTlcName, l.sourceName);
                addSet(kTlcSourceName, nm);
            }
            if (!l.identifier.empty()) {
                Set si;
                si.uuid(0x3c0a, idOf("tlc-id-" + n));
                si.text(kTlcIdentifier, l.identifier);
                si.text(kTlcIdentifierKind, l.identifierKind);
                addSet(kTlcSourceIdentifier, si);
            }
            if (l.hasTimecode()) {
                Set tc;
                tc.uuid(0x3c0a, idOf("tlc-tc-" + n));
                tc.rational(kItemRate, l.rate.num, l.rate.den);
                tc.i64(kItemDuration, l.duration);
                tc.i64(kTcStart, l.timecode);
                tc.u16(kTcBase, uint64_t(l.roundedBase));
                tc.u8(kTcDrop, l.dropFrame ? 1 : 0);
                addSet(kTlcBasicTimecode, tc);
            }
        }
    }
    {
        Set s;
        s.uuid(0x3c0a, idOf("file"));
        s.item(0x4401, fileUmid);
        s.text(0x4402, "File Package: SMPTE ST 2094-2 frame wrapping of DMCVT data");
        s.item(0x4405, now);
        s.item(0x4404, now);
        s.refs(0x4403, {idOf("fp-track")});
        s.uuid(0x4701, idOf("descriptor"));
        emitKind(0x37, s);
    }
    track("fp-track", 1, kDmcvtTrackNumber, "Data");
    clip("fp-track", Bytes(32, 0), 0);
    {
        Set s;
        s.uuid(0x3c0a, idOf("descriptor"));
        s.u32(0x3006, 1);
        s.rational(0x3001, rate.num, rate.den);
        s.i64(0x3002, frames);
        s.label(0x3004, kDmcvtContainer);
        s.label(0x3e01, kApp6Coding);
        s.refs(kSubDescriptors, {idOf("target")});
        addSet(kDataDescriptor, s);
    }
    {
        // The targeted display (the first scene's: every scene targets the programme's display).
        const HdrSdrLevels l = scenes.empty() ? HdrSdrLevels{} : scenes.front();
        Set s;
        s.uuid(0x3c0a, idOf("target"));
        s.u8(kAppId, 6);
        s.u8(kAppVersion, 0);
        s.item(kPrimaries, rationalArray(l.primaries, 6, 10000));
        s.item(kWhite, rationalArray(l.white, 2, 10000));
        s.rational(kMaxLum, std::llround(l.maxLuminance * 100), 100);
        s.rational(kMinLum, std::llround(l.minLuminance * 10000), 10000);
        addSet(kTargetSubDescriptor, s);
    }
    if (tooLong)
        return fail("The DMCVT track file's header cannot hold this: an item over 64 KB (more than 4,095 time labels, or a name that long)");
    // ---- The index: every frame's offset, each a random access point, in segments of at most 5,957 frames (an item's
    // length is 16 bits: 8 bytes and 11 a frame), one after another.
    Bytes index;
    constexpr int64_t kEntriesPerSegment = (0xffff - 8) / 11;
    for (int64_t first = 0; first < frames; first += kEntriesPerSegment) {
        const int64_t count = std::min(kEntriesPerSegment, frames - first);
        Set s;
        s.uuid(0x3c0a, newUuid());
        s.rational(0x3f0b, rate.num, rate.den);
        s.i64(0x3f0c, first);
        s.i64(0x3f0d, count);
        s.u32(0x3f05, 0);
        s.u32(0x3f06, kIndexSid);
        s.u32(0x3f07, kBodySid);
        s.u8(0x3f08, 0);
        Bytes entries;
        put32(entries, uint64_t(count));
        put32(entries, 11);
        for (int64_t i = first; i < first + count; ++i) {
            put8(entries, 0);
            put8(entries, 0);
            put8(entries, 0x80);
            put64(entries, offsets[size_t(i)]);
        }
        s.item(0x3f0a, entries);
        putBytes(index, klv(ul(kIndexSegment), s.body));
    }
    // ---- The partitions.
    const uint64_t headerPackSize = partitionPack(kHeaderPartition, 0, 0, 0, 0, 0, 0, 0).size();
    const uint64_t bodyAt = headerPackSize + header.size();
    const uint64_t bodyPackSize = partitionPack(kBodyPartition, 0, 0, 0, 0, 0, 0, 0).size();
    const uint64_t footerAt = bodyAt + bodyPackSize + essence.size();
    Bytes file = partitionPack(kHeaderPartition, 0, 0, footerAt, header.size(), 0, 0, 0);
    putBytes(file, header);
    putBytes(file, partitionPack(kBodyPartition, bodyAt, 0, footerAt, 0, 0, 0, kBodySid));
    putBytes(file, essence);
    putBytes(file, partitionPack(kFooterPartition, footerAt, bodyAt, footerAt, 0, index.size(), kIndexSid, 0));
    putBytes(file, index);
    {
        Bytes rip;
        put32(rip, 0), put64(rip, 0);
        put32(rip, kBodySid), put64(rip, bodyAt);
        put32(rip, 0), put64(rip, footerAt);
        put32(rip, uint32_t(16 + 4 + rip.size() + 4));
        putBytes(file, klv(ul(kRip), rip));
    }
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return fail("Cannot write " + path);
    if (f.write(reinterpret_cast<const char*>(file.data()), qint64(file.size())) != qint64(file.size())) return fail("Writing " + path + " failed");
    return true;
}

// ---- Reading --------------------------------------------------------------------------------------------------------

namespace {

struct LocalSet {
    std::string key;                    // hex
    std::map<uint16_t, Bytes> items;
};

// Every KLV of the file: the header's local sets by instance id (items by tag), the primer, and the DMCVT elements.
struct MxfFile {
    std::map<uint16_t, std::string> primer;  // tag -> label hex (its version byte as 00)
    std::map<Uuid, LocalSet> sets;
    std::vector<LocalSet> all;
    std::vector<Bytes> elements;
};

bool readMxf(const std::string& path, MxfFile& m, std::string* error, bool headerOnly = false) {
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = "Cannot open " + path;
        return false;
    }
    static const uint8_t prefix[4] = {0x06, 0x0e, 0x2b, 0x34};
    QByteArray data;
    if (headerOnly) {
        // Only the header partition: its pack, then HeaderByteCount bytes of header metadata (fill included), so a
        // large file's essence is not read.
        const QByteArray head = f.read(256);
        const uint8_t* h = reinterpret_cast<const uint8_t*>(head.constData());
        if (head.size() < 18 || std::memcmp(h, prefix, 4) != 0 || h[4] != 0x02 || h[5] != 0x05) {
            if (error) *error = path + " is not an MXF file";
            return false;
        }
        size_t p = 16, length = 0;
        if (h[p] < 0x80) {
            length = h[p++];
        } else {
            const int n = h[p++] & 0x7f;
            if (n > 8 || p + size_t(n) > size_t(head.size())) return false;
            length = size_t(be(h + p, n));
            p += size_t(n);
        }
        if (length < 40 || length > size_t(head.size()) - p) return false;
        const uint64_t headerBytes = be(h + p + 32, 8);
        const uint64_t want = std::min<uint64_t>(uint64_t(p + length) + headerBytes, uint64_t(64) << 20);
        f.seek(0);
        data = f.read(qint64(want));
    } else {
        data = f.readAll();
    }
    const uint8_t* d = reinterpret_cast<const uint8_t*>(data.constData());
    const size_t size = size_t(data.size());
    if (size < 20 || std::memcmp(d, prefix, 4) != 0) {
        if (error) *error = path + " is not an MXF file";
        return false;
    }
    const Ul primerKey = ul(kPrimer), element = ul(kDmcvtElement);
    for (size_t at = 0; at + 17 <= size;) {
        const uint8_t* key = d + at;
        size_t p = at + 16, length = 0;
        if (d[p] < 0x80) {
            length = d[p++];
        } else {
            const int n = d[p++] & 0x7f;
            if (n > 8 || p + size_t(n) > size) break;
            length = size_t(be(d + p, n));
            p += size_t(n);
        }
        if (length > size - p || std::memcmp(key, prefix, 4) != 0) break;  // (an 8-byte length would wrap p + length)
        const uint8_t* v = d + p;
        if (std::memcmp(key, primerKey.data(), 16) == 0 && length >= 8) {
            const size_t count = size_t(be(v, 4));
            for (size_t i = 0; i < count && 8 + 18 * (i + 1) <= length; ++i) {
                std::string label = hexOf(v + 8 + 18 * i + 2, 16);
                label.replace(14, 2, "00");
                m.primer[uint16_t(be(v + 8 + 18 * i, 2))] = label;
            }
        } else if (key[4] == 0x02 && key[5] == 0x53) {
            LocalSet s;
            s.key = hexOf(key, 16);
            for (size_t q = 0; q + 4 <= length;) {
                const uint16_t tag = uint16_t(be(v + q, 2));
                const size_t n = size_t(be(v + q + 2, 2));
                if (q + 4 + n > length) break;
                s.items[tag] = Bytes(v + q + 4, v + q + 4 + n);
                q += 4 + n;
            }
            if (auto it = s.items.find(0x3c0a); it != s.items.end() && it->second.size() == 16) {
                Uuid u{};
                std::memcpy(u.data(), it->second.data(), 16);
                m.sets[u] = s;
            }
            m.all.push_back(std::move(s));
        } else if (std::memcmp(key, element.data(), 12) == 0 && key[12] == 0x17) {
            m.elements.emplace_back(v, v + length);
        }
        at = p + length;
    }
    return true;
}

// An item of a set by its label (dynamic tags differ between writers), or null.
const Bytes* itemOf(const MxfFile& m, const LocalSet& s, const char* hex) {
    std::string want = hex;
    want.replace(14, 2, "00");
    for (const auto& [tag, value] : s.items)
        if (auto p = m.primer.find(tag); p != m.primer.end() && p->second == want) return &value;
    return nullptr;
}
const LocalSet* setOf(const MxfFile& m, const uint8_t* ref) {
    Uuid u{};
    std::memcpy(u.data(), ref, 16);
    const auto it = m.sets.find(u);
    return it == m.sets.end() ? nullptr : &it->second;
}
std::vector<const LocalSet*> refsOf(const MxfFile& m, const Bytes* b) {
    std::vector<const LocalSet*> out;
    if (!b || b->size() < 8) return out;
    const size_t n = size_t(be(b->data(), 4));
    for (size_t i = 0; i < n && 8 + 16 * (i + 1) <= b->size(); ++i)
        if (const LocalSet* s = setOf(m, b->data() + 8 + 16 * i)) out.push_back(s);
    return out;
}
// Set keys compared without byte 5's registry version and byte 7 (0x53 vs 0x7f in the register).
bool isKey(const LocalSet& s, const char* hex) {
    std::string a = s.key, b = hex;
    for (std::string* k : {&a, &b}) k->replace(10, 2, "53"), k->replace(14, 2, "00");
    return a == b;
}

bool labelsOf(const MxfFile& m, std::vector<TimeLabel>& labels) {
    labels.clear();
    for (const LocalSet& track : m.all) {
        if (!isKey(track, kTlcTrack)) continue;
        const auto seqRef = track.items.find(0x4803);
        if (seqRef == track.items.end() || seqRef->second.size() != 16) continue;
        const LocalSet* seq = setOf(m, seqRef->second.data());
        if (!seq) continue;
        const auto comps = seq->items.find(0x1001);
        for (const LocalSet* seg : refsOf(m, comps == seq->items.end() ? nullptr : &comps->second)) {
            if (!isKey(*seg, kTlcSegment)) continue;
            TimeLabel l;
            if (auto it = seg->items.find(0x0601); it != seg->items.end() && it->second.size() == 8) l.count = int64_t(be(it->second.data(), 8));
            if (auto it = seg->items.find(0x0202); it != seg->items.end() && it->second.size() == 8) l.duration = int64_t(be(it->second.data(), 8));
            const auto fw = seg->items.find(0x6101);
            const LocalSet* label = fw != seg->items.end() && fw->second.size() == 16 ? setOf(m, fw->second.data()) : nullptr;
            if (!label) continue;
            for (const LocalSet* item : refsOf(m, itemOf(m, *label, "060e2b340101010e0406060201000000"))) {
                auto i64 = [&](const char* hex, int64_t& out) {
                    if (const Bytes* b = itemOf(m, *item, hex); b && b->size() == 8) out = int64_t(be(b->data(), 8));
                };
                if (isKey(*item, kTlcSourceName)) {
                    if (const Bytes* b = itemOf(m, *item, "060e2b340101010e0406060301000000")) l.sourceName = fromUtf16(*b);
                } else if (isKey(*item, kTlcSourceIdentifier)) {
                    if (const Bytes* b = itemOf(m, *item, "060e2b340101010e0406060302000000")) l.identifier = fromUtf16(*b);
                    if (const Bytes* b = itemOf(m, *item, "060e2b340101010e0406060303000000")) l.identifierKind = fromUtf16(*b);
                } else if (isKey(*item, kTlcMediaCount)) {
                    i64("060e2b340101010e0406060307000000", l.count);
                } else if (isKey(*item, kTlcBasicTimecode)) {
                    if (const Bytes* b = itemOf(m, *item, "060e2b340101010e0406060305000000"); b && b->size() == 8)
                        l.rate = Rational{int(be(b->data(), 4)), int(be(b->data() + 4, 4))};
                    i64("060e2b340101010e040606031c000000", l.timecode);
                    if (const Bytes* b = itemOf(m, *item, "060e2b340101010e040606031d000000"); b && b->size() == 2) l.roundedBase = int(be(b->data(), 2));
                    if (const Bytes* b = itemOf(m, *item, "060e2b340101010e040606031e000000"); b && b->size() == 1) l.dropFrame = (*b)[0] != 0;
                }
            }
            labels.push_back(l);
        }
        std::stable_sort(labels.begin(), labels.end(), [](const TimeLabel& a, const TimeLabel& b) { return a.count < b.count; });
        return true;
    }
    return false;
}

}  // namespace

bool readDmcvtMxf(const std::string& path, DmcvtTrackFile& out, std::string* error) {
    out = DmcvtTrackFile{};
    MxfFile m;
    if (!readMxf(path, m, error)) return false;
    bool found = false;
    for (const LocalSet& s : m.all) {
        if (isKey(s, kDataDescriptor)) {
            if (auto it = s.items.find(0x3001); it != s.items.end() && it->second.size() == 8)
                out.rate = Rational{int(be(it->second.data(), 4)), int(be(it->second.data() + 4, 4))};
            if (auto it = s.items.find(0x3002); it != s.items.end() && it->second.size() == 8) out.duration = int64_t(be(it->second.data(), 8));
            if (auto it = s.items.find(0x3e01); it != s.items.end() && it->second.size() == 16) out.coding = hexOf(it->second.data(), 16);
            found = true;
        } else if (isKey(s, kTargetSubDescriptor)) {
            if (const Bytes* b = itemOf(m, s, "060e2b340101010e0531020100000000"); b && b->size() == 1) out.applicationId = (*b)[0];
            if (const Bytes* b = itemOf(m, s, "060e2b340101010e0531020200000000"); b && b->size() == 1) out.applicationVersion = (*b)[0];
        }
    }
    if (!found) {
        if (error) *error = path + " has no data essence descriptor";
        return false;
    }
    for (const Bytes& e : m.elements) {
        std::vector<HdrSdrLevels> sets;
        for (size_t at = 0; at < e.size();) {
            HdrSdrLevels l;
            size_t used = 0;
            if (!parseHdrSdrLevelsSet(e.data() + at, e.size() - at, l, &used)) {
                if (error) *error = "An edit unit holds something other than ST 2094-60 application sets";
                return false;
            }
            sets.push_back(l);
            at += used;
        }
        out.frames.push_back(std::move(sets));
    }
    labelsOf(m, out.labels);
    return true;
}

bool readMxfTimeLabels(const std::string& path, std::vector<TimeLabel>& labels, std::string* error) {
    MxfFile m;
    if (!readMxf(path, m, error, true)) return false;
    return labelsOf(m, labels);
}

}  // namespace montage
