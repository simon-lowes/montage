#include "Zip.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <ostream>

namespace montage {

uint32_t crc32(const void* data, size_t size, uint32_t crc) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    const auto* p = static_cast<const uint8_t*>(data);
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

namespace {

// Canonical Huffman decoding, a table per code: symbols by code length and code.
struct Huffman {
    uint16_t count[16] = {};
    std::vector<uint16_t> symbol;
    // False for an over-subscribed set of lengths (an incomplete one is allowed, as zlib does for one-code trees).
    bool build(const uint8_t* lengths, int n) {
        std::memset(count, 0, sizeof count);
        for (int i = 0; i < n; ++i) ++count[lengths[i]];
        count[0] = 0;
        int left = 1;
        for (int len = 1; len < 16; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        uint16_t offs[16] = {};
        for (int len = 1; len < 15; ++len) offs[len + 1] = uint16_t(offs[len] + count[len]);
        symbol.assign(size_t(n), 0);
        for (int i = 0; i < n; ++i)
            if (lengths[i]) symbol[offs[lengths[i]]++] = uint16_t(i);
        return true;
    }
};

struct Inflater {
    const uint8_t* in;
    size_t size, pos = 0;
    uint32_t bitBuf = 0;
    int bitCount = 0;
    std::string& out;
    bool error = false;
    size_t limit = SIZE_MAX;  // the most `out` may hold

    Inflater(const uint8_t* d, size_t n, std::string& o) : in(d), size(n), out(o) {}

    int bits(int need) {
        uint32_t v = bitBuf;
        while (bitCount < need) {
            if (pos >= size) {
                error = true;
                return 0;
            }
            v |= uint32_t(in[pos++]) << bitCount;
            bitCount += 8;
        }
        bitBuf = v >> need;
        bitCount -= need;
        return int(v & ((1u << need) - 1));
    }
    int decode(const Huffman& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; ++len) {
            code |= bits(1);
            if (error) return -1;
            const int c = h.count[len];
            if (code - c < first) return h.symbol[size_t(index + (code - first))];
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        error = true;
        return -1;
    }
    bool stored() {
        bitBuf = 0;
        bitCount = 0;
        if (pos + 4 > size) return false;
        const unsigned len = in[pos] | (in[pos + 1] << 8), nlen = in[pos + 2] | (in[pos + 3] << 8);
        pos += 4;
        if (len != (~nlen & 0xFFFF) || pos + len > size || out.size() > limit || len > limit - out.size()) return false;
        out.append(reinterpret_cast<const char*>(in + pos), len);
        pos += len;
        return true;
    }
    bool codes(const Huffman& lencode, const Huffman& distcode) {
        static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const uint16_t dbase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                           193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            int sym = decode(lencode);
            if (sym < 0) return false;
            if (sym < 256) {
                if (out.size() >= limit) return false;
                out.push_back(char(sym));
            } else if (sym == 256) {
                return true;
            } else {
                sym -= 257;
                if (sym >= 29) return false;
                const size_t len = lbase[sym] + size_t(bits(lext[sym]));
                const int d = decode(distcode);
                if (d < 0 || d >= 30) return false;
                const size_t dist = dbase[d] + size_t(bits(dext[d]));
                if (error || dist > out.size() || out.size() > limit || len > limit - out.size()) return false;
                if (dist == 1) {
                    out.append(len, out.back());
                    continue;
                }
                // (a run longer than its distance repeats what it writes: copied in pieces, each as long as what is there)
                const size_t from = out.size() - dist;
                for (size_t left = len; left > 0;) {
                    const size_t n = std::min(left, out.size() - from);
                    out.append(out, from, n);
                    left -= n;
                }
            }
        }
    }
    bool fixed() {
        static Huffman lencode, distcode;
        static const bool ready = [] {
            uint8_t l[288];
            int i = 0;
            for (; i < 144; ++i) l[i] = 8;
            for (; i < 256; ++i) l[i] = 9;
            for (; i < 280; ++i) l[i] = 7;
            for (; i < 288; ++i) l[i] = 8;
            lencode.build(l, 288);
            uint8_t d[30];
            std::memset(d, 5, sizeof d);
            distcode.build(d, 30);
            return true;
        }();
        (void)ready;
        return codes(lencode, distcode);
    }
    bool dynamic() {
        static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        const int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
        if (error || nlen > 286 || ndist > 30) return false;
        uint8_t lengths[320] = {};
        for (int i = 0; i < ncode; ++i) lengths[order[i]] = uint8_t(bits(3));
        Huffman lencode, distcode;
        if (error || !lencode.build(lengths, 19)) return false;
        int index = 0;
        while (index < nlen + ndist) {
            int sym = decode(lencode);
            if (sym < 0) return false;
            if (sym < 16) {
                lengths[index++] = uint8_t(sym);
                continue;
            }
            int len = 0, repeat;
            if (sym == 16) {
                if (index == 0) return false;
                len = lengths[index - 1];
                repeat = 3 + bits(2);
            } else if (sym == 17) {
                repeat = 3 + bits(3);
            } else {
                repeat = 11 + bits(7);
            }
            if (error || index + repeat > nlen + ndist) return false;
            while (repeat--) lengths[index++] = uint8_t(len);
        }
        if (lengths[256] == 0) return false;  // no end-of-block code
        if (!lencode.build(lengths, nlen) || !distcode.build(lengths + nlen, ndist)) return false;
        return codes(lencode, distcode);
    }
};

bool inflateRawBounded(const uint8_t* data, size_t size, std::string& out, size_t expected, std::optional<size_t> limit) {
    // (deflate makes at most 258 bytes of every 2 bits: no more is reserved whatever a header says)
    if (expected) {
        const size_t maxByInput = size <= (std::numeric_limits<size_t>::max() - 64) / 1032 ? size * 1032 + 64 : std::numeric_limits<size_t>::max();
        size_t want = std::min(expected, maxByInput);
        if (limit) want = std::min(want, *limit);
        if (want <= std::numeric_limits<size_t>::max() - out.size()) out.reserve(out.size() + want);
    }
    Inflater f(data, size, out);
    if (limit) f.limit = *limit <= std::numeric_limits<size_t>::max() - out.size() ? out.size() + *limit : std::numeric_limits<size_t>::max();
    int last;
    do {
        last = f.bits(1);
        const int type = f.bits(2);
        if (f.error) return false;
        bool ok = false;
        if (type == 0) ok = f.stored();
        else if (type == 1) ok = f.fixed();
        else if (type == 2) ok = f.dynamic();
        if (!ok || f.error) return false;
    } while (!last);
    return true;
}

uint16_t le16(const std::string& b, size_t at) { return uint16_t(uint8_t(b[at]) | (uint8_t(b[at + 1]) << 8)); }
uint32_t le32(const std::string& b, size_t at) { return uint32_t(le16(b, at)) | (uint32_t(le16(b, at + 2)) << 16); }
uint64_t le64(const std::string& b, size_t at) { return uint64_t(le32(b, at)) | (uint64_t(le32(b, at + 4)) << 32); }

}  // namespace

bool inflateRaw(const uint8_t* data, size_t size, std::string& out, size_t expected, size_t limit) {
    return inflateRawBounded(data, size, out, expected, limit ? std::optional<size_t>(limit) : std::nullopt);
}

bool ZipReader::openFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    return open(std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()));
}

bool ZipReader::open(std::string bytes) {
    bytes_ = std::move(bytes);
    entries_.clear();
    const std::string& b = bytes_;
    if (b.size() < 22) return false;
    // The end of central directory record, searched for back from the end (it may have a comment).
    size_t eocd = std::string::npos;
    for (size_t i = b.size() - 22 + 1; i-- > 0 && b.size() - i <= 22 + 65535;)
        if (le32(b, i) == 0x06054b50) {
            eocd = i;
            break;
        }
    if (eocd == std::string::npos) return false;
    uint64_t count = le16(b, eocd + 10), cdOffset = le32(b, eocd + 16);
    if (cdOffset == 0xFFFFFFFFu || count == 0xFFFF) {
        // Zip64: the locator just before points at the Zip64 end record.
        if (eocd < 20 || le32(b, eocd - 20) != 0x07064b50) return false;
        const uint64_t at = le64(b, eocd - 20 + 8);
        if (at > b.size() || b.size() - at < 56 || le32(b, size_t(at)) != 0x06064b50) return false;  // (64-bit: no wrap)
        count = le64(b, size_t(at) + 32);
        cdOffset = le64(b, size_t(at) + 48);
    }
    if (cdOffset > b.size()) return false;
    size_t p = size_t(cdOffset);
    for (uint64_t n = 0; n < count; ++n) {
        if (b.size() - p < 46 || le32(b, p) != 0x02014b50) return false;
        Entry e;
        e.method = le16(b, p + 10);
        e.crc = le32(b, p + 16);
        e.compressedSize = le32(b, p + 20);
        e.size = le32(b, p + 24);
        const size_t nameLen = le16(b, p + 28), extraLen = le16(b, p + 30), commentLen = le16(b, p + 32);
        e.headerOffset = le32(b, p + 42);
        if (b.size() - p < 46 + nameLen + extraLen + commentLen) return false;
        e.name = b.substr(p + 46, nameLen);
        // Zip64 sizes and offset, in that order, for each field that is all ones.
        const size_t extraStart = p + 46 + nameLen;
        const size_t extraEnd = extraStart + extraLen;
        for (size_t x = extraStart; x + 4 <= extraEnd;) {
            const uint16_t id = le16(b, x), len = le16(b, x + 2);
            if (size_t(len) > extraEnd - (x + 4)) return false;
            const size_t fieldEnd = x + 4 + size_t(len);
            if (id == 0x0001) {
                size_t q = x + 4;
                if (e.size == 0xFFFFFFFFu && q + 8 <= fieldEnd) e.size = le64(b, q), q += 8;
                if (e.compressedSize == 0xFFFFFFFFu && q + 8 <= fieldEnd) e.compressedSize = le64(b, q), q += 8;
                if (e.headerOffset == 0xFFFFFFFFu && q + 8 <= fieldEnd) e.headerOffset = le64(b, q);
            }
            x = fieldEnd;
        }
        entries_.push_back(std::move(e));
        p += 46 + nameLen + extraLen + commentLen;
    }
    return true;
}

const ZipReader::Entry* ZipReader::find(const std::string& name) const {
    for (const Entry& e : entries_)
        if (e.name == name) return &e;
    return nullptr;
}

bool ZipReader::read(const std::string& name, std::string& out, std::string* error) const {
    const Entry* e = find(name);
    if (!e) {
        if (error) *error = "No " + name + " in the archive";
        return false;
    }
    return read(*e, out, error);
}

bool ZipReader::read(const Entry& e, std::string& out, std::string* error) const {
    out.clear();
    const std::string& b = bytes_;
    if (e.method != 0 && e.size > largestInflated_ && e.size / 16 > e.compressedSize) {
        if (error) *error = e.name + ": entry too large";
        return false;
    }
    // (Zip64 offsets and sizes are 64-bit numbers from the file: compared by what is left, so none can wrap.)
    if (b.size() < 30 || e.headerOffset > b.size() - 30 || le32(b, size_t(e.headerOffset)) != 0x04034b50) {
        if (error) *error = e.name + ": bad local header";
        return false;
    }
    const size_t h = size_t(e.headerOffset);
    const size_t data = h + 30 + le16(b, h + 26) + le16(b, h + 28);
    // Deflate makes at most 1032 bytes of each byte it keeps (a stored entry is its own size).
    const bool sizeFits = e.method == 0 ? e.size == e.compressedSize : e.size / 1032 <= e.compressedSize + 1;
    if (data > b.size() || e.compressedSize > b.size() - data || !sizeFits) {
        if (error) *error = e.name + ": truncated";
        return false;
    }
    const auto* src = reinterpret_cast<const uint8_t*>(b.data() + data);
    if (e.method == 0) {
        out.assign(reinterpret_cast<const char*>(src), size_t(e.compressedSize));
    } else if (e.method == 8) {
        // Always enforce an explicit limit (even when e.size == 0) so crafted streams cannot inflate unboundedly.
        const size_t entryLimit = size_t(e.size);
        if (!inflateRawBounded(src, size_t(e.compressedSize), out, entryLimit, entryLimit)) {
            if (error) *error = e.name + ": corrupt compressed data";
            out.clear();
            return false;
        }
    } else {
        if (error) *error = e.name + ": unsupported compression";
        return false;
    }
    if (out.size() != e.size || crc32(out.data(), out.size()) != e.crc) {
        if (error) *error = e.name + ": checksum mismatch";
        out.clear();
        return false;
    }
    return true;
}

bool gunzip(const std::string& gz, std::string& out, std::string* error, size_t limit) {
    out.clear();
    auto fail = [&](const char* why) {
        if (error) *error = why;
        out.clear();
        return false;
    };
    if (gz.size() < 18 || uint8_t(gz[0]) != 0x1f || uint8_t(gz[1]) != 0x8b || gz[2] != 8) return fail("Not a gzip file");
    const uint8_t flags = uint8_t(gz[3]);
    size_t p = 10;
    if (flags & 4) p += 2 + size_t(le16(gz, p));  // FEXTRA
    for (const uint8_t f : {uint8_t(8), uint8_t(16)})  // FNAME, FCOMMENT: zero-terminated
        if (flags & f) {
            while (p < gz.size() && gz[p]) ++p;
            ++p;
        }
    if (flags & 2) p += 2;  // FHCRC
    if (p + 8 > gz.size()) return fail("The gzip file is truncated");
    const size_t trailer = gz.size() - 8;
    const uint32_t size = le32(gz, trailer + 4);
    if (!inflateRaw(reinterpret_cast<const uint8_t*>(gz.data() + p), trailer - p, out, size, limit)) return fail("The gzip file is corrupt or too large");
    if (uint32_t(out.size()) != size || crc32(out.data(), out.size()) != le32(gz, trailer)) return fail("The gzip file fails its checksum");
    return true;
}

std::vector<TarEntry> tarEntries(const std::string& tar) {
    std::vector<TarEntry> entries;
    auto octal = [&](size_t at, size_t len) {
        size_t v = 0;
        for (size_t i = at; i < at + len && i < tar.size(); ++i) {
            const char c = tar[i];
            if (c >= '0' && c <= '7') v = v * 8 + size_t(c - '0');
            else if (c != ' ' || v) break;
        }
        return v;
    };
    std::string longName;
    for (size_t h = 0; h + 512 <= tar.size();) {
        if (std::all_of(tar.begin() + std::ptrdiff_t(h), tar.begin() + std::ptrdiff_t(h + 512), [](char c) { return c == 0; })) break;
        // The header's checksum: its bytes summed with the checksum field taken as spaces.
        size_t sum = 0;
        for (size_t i = 0; i < 512; ++i) sum += (i >= 148 && i < 156) ? size_t(' ') : size_t(uint8_t(tar[h + i]));
        if (sum != octal(h + 148, 8)) return {};
        const size_t size = octal(h + 124, 12), data = h + 512;
        if (data + size > tar.size()) return {};
        const char type = tar[h + 156];
        std::string name = longName;
        longName.clear();
        if (name.empty()) {
            name.assign(tar.data() + h, strnlen(tar.data() + h, 100));
            if (tar.compare(h + 257, 5, "ustar") == 0 && tar[h + 345])  // a ustar prefix
                name = std::string(tar.data() + h + 345, strnlen(tar.data() + h + 345, 155)) + "/" + name;
        }
        if (type == 'L') {  // a GNU long name for the next entry
            longName.assign(tar.data() + data, strnlen(tar.data() + data, size));
        } else if (type == '0' || type == 0) {
            while (name.rfind("./", 0) == 0) name.erase(0, 2);
            entries.push_back({name, data, size});
        }
        h = data + (size + 511) / 512 * 512;
    }
    return entries;
}

namespace {

void put16(std::string& o, uint32_t v) {
    o.push_back(char(v & 0xFF));
    o.push_back(char((v >> 8) & 0xFF));
}
void put32(std::string& o, uint32_t v) {
    put16(o, v & 0xFFFF);
    put16(o, v >> 16);
}

constexpr uint32_t kDosTime = 0, kDosDate = (1u << 5) | 1u;  // 1980-01-01 00:00 (the same bytes every time)

}  // namespace

void ZipWriter::flush() {
    if (!to_ || out_.empty()) return;
    if (!to_->write(out_.data(), std::streamsize(out_.size()))) ok_ = false;
    flushed_ += out_.size();
    out_.clear();
}

void ZipWriter::add(const std::string& name, const std::string& data, size_t align) {
    Item it;
    it.name = name;
    it.crc = crc32(data.data(), data.size());
    it.size = uint32_t(data.size());
    const uint64_t at = flushed_ + out_.size();
    it.offset = uint32_t(at);
    if (at + 30 + name.size() + align + 4 + data.size() > 0xFFFFFFFFull || items_.size() >= 0xFFFF) ok_ = false;
    put32(out_, 0x04034b50);
    put16(out_, 20);      // version needed
    put16(out_, 0x0800);  // UTF-8 names
    put16(out_, 0);       // stored
    put16(out_, kDosTime);
    put16(out_, kDosDate);
    put32(out_, it.crc);
    put32(out_, it.size);
    put32(out_, it.size);
    put16(out_, uint32_t(name.size()));
    // (padding the data to a multiple of `align` from the archive's start: an extra field of its own, id 0x1986, as
    // USDZ packages pad theirs)
    size_t pad = 0;
    if (align > 1) {
        const size_t at = size_t(flushed_ + out_.size() + 2 + name.size());
        pad = (align - at % align) % align;
        if (pad && pad < 4) pad += align;
    }
    put16(out_, uint32_t(pad));
    out_ += name;
    if (pad) {
        put16(out_, 0x1986);
        put16(out_, uint32_t(pad - 4));
        out_.append(pad - 4, '\0');
    }
    if (to_) {
        flush();
        if (!data.empty() && !to_->write(data.data(), std::streamsize(data.size()))) ok_ = false;
        flushed_ += data.size();
    } else {
        out_ += data;
    }
    items_.push_back(std::move(it));
}

std::string ZipWriter::finish() {
    const uint64_t first = flushed_ + out_.size();
    const uint32_t start = uint32_t(first);
    for (const Item& it : items_) {
        put32(out_, 0x02014b50);
        put16(out_, 20);  // made by
        put16(out_, 20);  // needed
        put16(out_, 0x0800);
        put16(out_, 0);
        put16(out_, kDosTime);
        put16(out_, kDosDate);
        put32(out_, it.crc);
        put32(out_, it.size);
        put32(out_, it.size);
        put16(out_, uint32_t(it.name.size()));
        put16(out_, 0);  // extra
        put16(out_, 0);  // comment
        put16(out_, 0);  // disk
        put16(out_, 0);  // internal attributes
        put32(out_, 0);  // external attributes
        put32(out_, it.offset);
        out_ += it.name;
    }
    const uint32_t size = uint32_t(flushed_ + out_.size() - first);
    if (flushed_ + out_.size() + 22 > 0xFFFFFFFFull) ok_ = false;
    put32(out_, 0x06054b50);
    put16(out_, 0);
    put16(out_, 0);
    put16(out_, uint32_t(items_.size()));
    put16(out_, uint32_t(items_.size()));
    put32(out_, size);
    put32(out_, start);
    put16(out_, 0);
    items_.clear();
    std::string done;
    if (to_) {
        flush();
        if (!to_->flush()) ok_ = false;
        flushed_ = 0;
        return done;
    }
    done.swap(out_);
    return done;
}

}  // namespace montage
