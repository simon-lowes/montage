#include "Lzma.h"

#include <algorithm>

namespace montage {

namespace {

// Probabilities are 11-bit (out of 2048), each nudged by a 32nd of the way towards what was decoded.
constexpr uint32_t kTotal = 1u << 11;
constexpr int kMove = 5;
constexpr uint16_t kHalf = kTotal / 2;

struct RangeDecoder {
    const uint8_t* p = nullptr;
    size_t size = 0, at = 0;
    uint32_t range = 0xFFFFFFFFu, code = 0;
    bool overrun = false;

    uint8_t next() {
        if (at < size) return p[at++];
        overrun = true;  // (past the data: read as zeros, then refused)
        return 0;
    }
    bool init() {
        if (next() != 0) return false;  // (the first byte is always 0)
        for (int i = 0; i < 4; ++i) code = (code << 8) | next();
        return code != range && !overrun;
    }
    void normalise() {
        if (range < (1u << 24)) {
            range <<= 8;
            code = (code << 8) | next();
        }
    }
    int bit(uint16_t& prob) {
        const uint32_t bound = (range >> 11) * prob;
        int b;
        if (code < bound) {
            prob = uint16_t(prob + ((kTotal - prob) >> kMove));
            range = bound;
            b = 0;
        } else {
            prob = uint16_t(prob - (prob >> kMove));
            code -= bound;
            range -= bound;
            b = 1;
        }
        normalise();
        return b;
    }
    uint32_t direct(int count) {
        uint32_t v = 0;
        for (int i = 0; i < count; ++i) {
            range >>= 1;
            uint32_t b = 0;
            if (code >= range) code -= range, b = 1;
            v = (v << 1) | b;
            normalise();
        }
        return v;
    }
    // A tree of `bits` bits (probs[1] its root), most significant first.
    uint32_t tree(uint16_t* probs, int bits) {
        uint32_t m = 1;
        for (int i = 0; i < bits; ++i) m = (m << 1) | uint32_t(bit(probs[m]));
        return m - (1u << bits);
    }
    // The same, least significant first.
    uint32_t reverseTree(uint16_t* probs, int bits) {
        uint32_t m = 1, v = 0;
        for (int i = 0; i < bits; ++i) {
            const uint32_t b = uint32_t(bit(probs[m]));
            m = (m << 1) | b;
            v |= b << i;
        }
        return v;
    }
};

// A match's length less 2: 0 to 7 (by position), 8 to 15 (by position), or 16 to 271.
struct LengthDecoder {
    uint16_t choice = kHalf, choice2 = kHalf;
    uint16_t low[16][8], mid[16][8], high[256];
    LengthDecoder() {
        std::fill(&low[0][0], &low[0][0] + 16 * 8, kHalf);
        std::fill(&mid[0][0], &mid[0][0] + 16 * 8, kHalf);
        std::fill(high, high + 256, kHalf);
    }
    uint32_t decode(RangeDecoder& rc, uint32_t posState) {
        if (!rc.bit(choice)) return rc.tree(low[posState], 3);
        if (!rc.bit(choice2)) return 8 + rc.tree(mid[posState], 3);
        return 16 + rc.tree(high, 8);
    }
};

}  // namespace

bool lzmaDecode(const uint8_t* props, const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t outSize, std::string* error) {
    auto fail = [&](const char* why) {
        if (error) *error = std::string("LZMA: ") + why;
        return false;
    };
    if (!props || !data) return fail("no data");
    uint32_t d = props[0];
    if (d >= 9 * 5 * 5) return fail("bad properties");
    const uint32_t lc = d % 9;
    d /= 9;
    const uint32_t lp = d % 5, pb = d / 5;
    // The output made as it is decoded, not all at once from the size the container claims (a crafted frame would
    // otherwise take a gigabyte and more before its first byte is read): first as much as the data could plausibly give.
    out.clear();
    if (outSize == 0) return true;
    out.resize(std::min(outSize, std::max<size_t>(size_t(1) << 20, size * 64)));

    std::vector<uint16_t> literals(size_t(0x300) << (lc + lp), kHalf);
    uint16_t isMatch[12][16], isRep0Long[12][16];
    uint16_t isRep[12], isRepG0[12], isRepG1[12], isRepG2[12];
    uint16_t posSlot[4][64], posSpecial[115], align[16];
    std::fill(&isMatch[0][0], &isMatch[0][0] + 12 * 16, kHalf);
    std::fill(&isRep0Long[0][0], &isRep0Long[0][0] + 12 * 16, kHalf);
    std::fill(isRep, isRep + 12, kHalf), std::fill(isRepG0, isRepG0 + 12, kHalf);
    std::fill(isRepG1, isRepG1 + 12, kHalf), std::fill(isRepG2, isRepG2 + 12, kHalf);
    std::fill(&posSlot[0][0], &posSlot[0][0] + 4 * 64, kHalf);
    std::fill(posSpecial, posSpecial + 115, kHalf), std::fill(align, align + 16, kHalf);
    LengthDecoder lengths, repLengths;

    RangeDecoder rc;
    rc.p = data, rc.size = size;
    if (!rc.init()) return fail("the stream does not start as one");
    const uint32_t pbMask = (1u << pb) - 1, lpMask = (1u << lp) - 1;
    uint32_t state = 0, rep0 = 0, rep1 = 0, rep2 = 0, rep3 = 0;
    size_t pos = 0;
    uint8_t* o = out.data();
    const auto room = [&](size_t need) {
        if (need <= out.size()) return;
        out.resize(std::min(outSize, std::max(need, out.size() * 2)));
        o = out.data();
    };
    while (pos < outSize) {
        if (rc.overrun) return fail("the data ends early");
        const uint32_t posState = uint32_t(pos) & pbMask;
        if (!rc.bit(isMatch[state][posState])) {
            // A literal: its bits from the probabilities for the byte before it (and, after a match, guided by the byte
            // the last match would have given).
            const uint32_t prev = pos ? o[pos - 1] : 0;
            uint16_t* probs = &literals[size_t(0x300) * ((((uint32_t(pos) & lpMask) << lc) + (prev >> (8 - lc))))];
            uint32_t symbol = 1;
            if (state >= 7) {
                if (rep0 >= pos) return fail("a reference before the start");
                uint32_t matchByte = o[pos - rep0 - 1];
                while (symbol < 0x100) {
                    const uint32_t matchBit = (matchByte >> 7) & 1;
                    matchByte <<= 1;
                    const uint32_t b = uint32_t(rc.bit(probs[((1 + matchBit) << 8) + symbol]));
                    symbol = (symbol << 1) | b;
                    if (matchBit != b) break;
                }
            }
            while (symbol < 0x100) symbol = (symbol << 1) | uint32_t(rc.bit(probs[symbol]));
            room(pos + 1);
            o[pos++] = uint8_t(symbol - 0x100);
            state = state < 4 ? 0 : state < 10 ? state - 3 : state - 6;
            continue;
        }
        uint32_t len;
        if (rc.bit(isRep[state])) {
            // A repeat of one of the last four distances (or, shortest, one byte from the last).
            if (pos == 0) return fail("a repeat at the start");
            if (!rc.bit(isRepG0[state])) {
                if (!rc.bit(isRep0Long[state][posState])) {
                    state = state < 7 ? 9 : 11;
                    if (rep0 >= pos) return fail("a reference before the start");
                    room(pos + 1);
                    o[pos] = o[pos - rep0 - 1];
                    ++pos;
                    continue;
                }
            } else {
                uint32_t dist;
                if (!rc.bit(isRepG1[state])) {
                    dist = rep1;
                } else {
                    if (!rc.bit(isRepG2[state])) {
                        dist = rep2;
                    } else {
                        dist = rep3;
                        rep3 = rep2;
                    }
                    rep2 = rep1;
                }
                rep1 = rep0;
                rep0 = dist;
            }
            len = repLengths.decode(rc, posState);
            state = state < 7 ? 8 : 11;
        } else {
            // A new distance: its slot (by the length), then its low bits.
            rep3 = rep2, rep2 = rep1, rep1 = rep0;
            len = lengths.decode(rc, posState);
            state = state < 7 ? 7 : 10;
            const uint32_t slot = rc.tree(posSlot[std::min(len, 3u)], 6);
            if (slot < 4) {
                rep0 = slot;
            } else {
                const int bits = int(slot >> 1) - 1;
                uint32_t dist = (2 | (slot & 1)) << bits;
                if (slot < 14) {
                    dist += rc.reverseTree(posSpecial + dist - slot, bits);
                } else {
                    dist += rc.direct(bits - 4) << 4;
                    dist += rc.reverseTree(align, 4);
                }
                rep0 = dist;
            }
            if (rep0 == 0xFFFFFFFFu) return fail("the stream ends before its data");  // (the end marker)
        }
        len += 2;
        if (rep0 >= pos) return fail("a reference before the start");
        const size_t n = std::min<size_t>(len, outSize - pos);
        room(pos + n);
        for (size_t i = 0; i < n; ++i, ++pos) o[pos] = o[pos - rep0 - 1];
    }
    if (rc.overrun) return fail("the data ends early");
    return true;
}

}  // namespace montage
