#include "Pdf.h"

#include <QBuffer>
#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QString>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "core/Zip.h"

namespace montage {

namespace {

// ---- Objects ----------------------------------------------------------------------------------------------------

struct PObj {
    enum Type { Null, Bool, Num, Str, Name, Arr, Dict, Ref, Op } t = Null;
    double n = 0;
    std::string s;  // a string's bytes, a name (without its slash), an operator
    std::shared_ptr<std::vector<PObj>> a;
    std::shared_ptr<std::map<std::string, PObj>> d;
    int num = 0;                          // a reference's object
    std::shared_ptr<std::string> stream;  // a stream's data, as in the file
    bool is(Type x) const { return t == x; }
    const PObj& operator[](const std::string& key) const {
        static const PObj none;
        if (t != Dict || !d) return none;
        const auto it = d->find(key);
        return it == d->end() ? none : it->second;
    }
    size_t size() const { return t == Arr && a ? a->size() : 0; }
    const PObj& at(size_t i) const {
        static const PObj none;
        return i < size() ? (*a)[i] : none;
    }
};

bool isWs(char c) { return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32; }
bool isDelim(char c) { return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%'; }

class Lexer {
public:
    // `values`: how many values it may still make, counted down (none left: the data ends there).
    Lexer(const std::string& data, size_t pos = 0, int64_t* values = nullptr) : s_(data), p_(pos), values_(values) {}
    size_t pos() const { return p_; }
    void seek(size_t p) { p_ = p; }
    bool atEnd() {
        skip();
        return p_ >= s_.size();
    }
    void skip() {
        while (p_ < s_.size()) {
            if (isWs(s_[p_])) ++p_;
            else if (s_[p_] == '%') {
                while (p_ < s_.size() && s_[p_] != '\n' && s_[p_] != '\r') ++p_;
            } else break;
        }
    }
    // The next object (an operator in a content stream as Op); `depth` bounds nesting.
    PObj next(int depth = 0) {
        skip();
        PObj o;
        if (p_ >= s_.size()) return o;
        if (spent()) return o;
        if (depth > 64) {
            ++p_;  // (damage, nothing itself: always one byte on, or the list or dictionary it is in would never end)
            return o;
        }
        const char c = s_[p_];
        if (c == '/') {
            ++p_;
            o.t = PObj::Name;
            while (p_ < s_.size() && !isWs(s_[p_]) && !isDelim(s_[p_])) {
                if (s_[p_] == '#' && p_ + 2 < s_.size() && std::isxdigit(uint8_t(s_[p_ + 1])) && std::isxdigit(uint8_t(s_[p_ + 2]))) {
                    o.s += char(std::stoi(s_.substr(p_ + 1, 2), nullptr, 16));
                    p_ += 3;
                } else o.s += s_[p_++];
            }
            return o;
        }
        if (c == '(') return literal();
        if (c == '<' && p_ + 1 < s_.size() && s_[p_ + 1] == '<') {
            p_ += 2;
            o.t = PObj::Dict;
            o.d = std::make_shared<std::map<std::string, PObj>>();
            while (true) {
                skip();
                if (p_ >= s_.size()) break;
                if (s_[p_] == '>' && p_ + 1 < s_.size() && s_[p_ + 1] == '>') {
                    p_ += 2;
                    break;
                }
                PObj key = next(depth + 1);
                if (!key.is(PObj::Name)) {
                    if (key.is(PObj::Null) && p_ >= s_.size()) break;
                    continue;
                }
                (*o.d)[key.s] = next(depth + 1);
            }
            return o;
        }
        if (c == '<') {
            ++p_;
            o.t = PObj::Str;
            std::string hex;
            while (p_ < s_.size() && s_[p_] != '>') {
                if (std::isxdigit(uint8_t(s_[p_]))) hex += s_[p_];
                ++p_;
            }
            if (p_ < s_.size()) ++p_;  // the closing '>' (a string left open ends with the file)
            if (hex.size() % 2) hex += '0';
            for (size_t i = 0; i < hex.size(); i += 2) o.s += char(std::stoi(hex.substr(i, 2), nullptr, 16));
            return o;
        }
        if (c == '[') {
            ++p_;
            o.t = PObj::Arr;
            o.a = std::make_shared<std::vector<PObj>>();
            while (true) {
                skip();
                if (p_ >= s_.size()) break;
                if (s_[p_] == ']') {
                    ++p_;
                    break;
                }
                // (a number read here: most of a long list is numbers, and next() costs far more for each)
                if (depth < 64 && startsNumber(s_[p_])) {
                    o.a->push_back(spent() ? PObj() : number());
                    continue;
                }
                PObj v = next(depth + 1);
                if (v.is(PObj::Op) && v.s == "R" && o.a->size() >= 2 && o.a->back().is(PObj::Num) && (*o.a)[o.a->size() - 2].is(PObj::Num)) {
                    // "N G R": a reference.
                    PObj r;
                    r.t = PObj::Ref;
                    r.num = int((*o.a)[o.a->size() - 2].n);
                    o.a->pop_back();
                    o.a->back() = r;
                    continue;
                }
                o.a->push_back(std::move(v));
            }
            return o;
        }
        if (c == ']' || c == ')' || c == '>' || c == '{' || c == '}') {
            ++p_;
            o.t = PObj::Op;
            o.s = std::string(1, c);
            return o;
        }
        if (startsNumber(c)) return number();
        // A keyword: true, false, null or an operator.
        const size_t start = p_;
        while (p_ < s_.size() && !isWs(s_[p_]) && !isDelim(s_[p_])) ++p_;
        if (p_ == start) {
            ++p_;
            return o;
        }
        const std::string word = s_.substr(start, p_ - start);
        if (word == "true" || word == "false") {
            o.t = PObj::Bool;
            o.n = word == "true";
        } else if (word != "null") {
            o.t = PObj::Op;
            o.s = word;
        }
        return o;
    }

private:
    static bool startsNumber(char c) { return std::isdigit(uint8_t(c)) || c == '+' || c == '-' || c == '.'; }
    // One value more: whether that is more than may be read (nothing more is, then).
    bool spent() {
        if (!values_ || --*values_ >= 0) return false;
        p_ = s_.size();
        return true;
    }
    // A number, or the reference it begins.
    PObj number() {
        PObj o;
        const size_t start = p_;
        // (digits alone, as most are, are added up here: a long list of them is read many times sooner than as text)
        int64_t whole = 0;
        while (p_ < s_.size() && p_ - start < 15 && s_[p_] >= '0' && s_[p_] <= '9') whole = whole * 10 + (s_[p_++] - '0');
        const size_t digits = p_;
        while (p_ < s_.size() && (std::isdigit(uint8_t(s_[p_])) || s_[p_] == '+' || s_[p_] == '-' || s_[p_] == '.')) ++p_;
        const bool plain = p_ == digits;
        o.t = PObj::Num;
        // (Held within the integers a PDF can have, as its limits say, so that every count, size and number read
        // from one is an int: a larger number, or too many digits for a double, is damage, not a value to cast.)
        o.n = std::clamp(plain ? double(whole) : std::atof(s_.substr(start, p_ - start).c_str()), -2147483647.0, 2147483647.0);
        // "N G R" (outside an array): a reference.
        const bool integer = plain || s_.substr(start, p_ - start).find('.') == std::string::npos;
        if (integer) {
            const size_t keep = p_;
            skip();
            size_t q = p_;
            while (q < s_.size() && std::isdigit(uint8_t(s_[q]))) ++q;
            if (q > p_) {
                size_t r = q;
                while (r < s_.size() && isWs(s_[r])) ++r;
                if (r < s_.size() && s_[r] == 'R' && (r + 1 >= s_.size() || isWs(s_[r + 1]) || isDelim(s_[r + 1]))) {
                    o.t = PObj::Ref;
                    o.num = int(o.n);
                    p_ = r + 1;
                    return o;
                }
            }
            p_ = keep;
        }
        return o;
    }
    PObj literal() {
        PObj o;
        o.t = PObj::Str;
        ++p_;
        int nest = 1;
        while (p_ < s_.size()) {
            char c = s_[p_++];
            if (c == '\\' && p_ < s_.size()) {
                c = s_[p_++];
                switch (c) {
                    case 'n': o.s += '\n'; break;
                    case 'r': o.s += '\r'; break;
                    case 't': o.s += '\t'; break;
                    case 'b': o.s += '\b'; break;
                    case 'f': o.s += '\f'; break;
                    case '\r':
                        if (p_ < s_.size() && s_[p_] == '\n') ++p_;
                        break;
                    case '\n': break;
                    default:
                        if (c >= '0' && c <= '7') {
                            int v = c - '0';
                            for (int k = 0; k < 2 && p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '7'; ++k) v = v * 8 + (s_[p_++] - '0');
                            o.s += char(v & 255);
                        } else o.s += c;
                }
            } else if (c == '(') {
                ++nest;
                o.s += c;
            } else if (c == ')') {
                if (--nest == 0) break;
                o.s += c;
            } else o.s += c;
        }
        return o;
    }
    const std::string& s_;
    size_t p_;
    int64_t* values_;
};

// ---- Streams ----------------------------------------------------------------------------------------------------

// What is not whole (cut short, damaged, or longer than `limit`) is kept as far as it goes.
bool inflateZlib(const std::string& in, std::string& out, size_t limit) {
    if (in.size() < 2) return false;
    return inflateRaw(reinterpret_cast<const uint8_t*>(in.data()) + 2, in.size() - 2, out, 0, limit) || !out.empty();
}

std::string unpredict(const std::string& in, const PObj& parms) {
    auto numInt = [&](const char* key, int fallback) -> std::optional<int> {
        const PObj& o = parms[key];
        if (!o.is(PObj::Num)) return fallback;
        if (!std::isfinite(o.n) || o.n < -1e9 || o.n > 1e9) return std::nullopt;
        return int(o.n);
    };
    const auto predictorOpt = numInt("Predictor", 1);
    if (!predictorOpt || *predictorOpt < 10) return in;
    const auto colorsOpt = numInt("Colors", 1);
    const auto bpcOpt = numInt("BitsPerComponent", 8);
    const auto columnsOpt = numInt("Columns", 1);
    if (!colorsOpt || !bpcOpt || !columnsOpt) return {};
    const int colors = *colorsOpt, bpc = *bpcOpt, columns = *columnsOpt;
    if (colors < 1 || colors > 32) return {};
    if (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16) return {};
    if (columns < 1) return {};
    constexpr uint64_t kMaxRowBytes = uint64_t(64) << 20;
    const uint64_t bitsPerPixel = uint64_t(colors) * uint64_t(bpc);
    if (uint64_t(columns) > (UINT64_MAX - 7) / bitsPerPixel) return {};
    const uint64_t row64 = (bitsPerPixel * uint64_t(columns) + 7) / 8;
    if (row64 == 0 || row64 > kMaxRowBytes || row64 >= in.size()) return {};
    const size_t row = size_t(row64);
    const size_t bpp = size_t(std::max<uint64_t>(1, (bitsPerPixel + 7) / 8));
    std::string out;
    std::vector<uint8_t> prev(row, 0), cur(row);
    for (size_t p = 0; in.size() - p >= row + 1; p += row + 1) {
        const int type = uint8_t(in[p]);
        for (size_t i = 0; i < row; ++i) {
            const uint8_t x = uint8_t(in[p + 1 + i]);
            const int a = i >= bpp ? cur[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0;
            int v = x;
            if (type == 1) v = x + a;
            else if (type == 2) v = x + b;
            else if (type == 3) v = x + (a + b) / 2;
            else if (type == 4) {
                const int pp = a + b - c, pa = std::abs(pp - a), pb = std::abs(pp - b), pc = std::abs(pp - c);
                v = x + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
            }
            cur[i] = uint8_t(v & 255);
        }
        out.append(reinterpret_cast<const char*>(cur.data()), row);
        prev = cur;
    }
    return out;
}

std::string ascii85(const std::string& in) {
    std::string out;
    uint32_t v = 0;
    int n = 0;
    for (size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (c == '~') break;
        if (isWs(c)) continue;
        if (c == 'z' && n == 0) {
            out.append(4, '\0');
            continue;
        }
        if (c < '!' || c > 'u') continue;
        v = v * 85 + uint32_t(c - '!');
        if (++n == 5) {
            for (int k = 3; k >= 0; --k) out += char((v >> (8 * k)) & 255);
            v = 0;
            n = 0;
        }
    }
    if (n > 1) {
        for (int k = n; k < 5; ++k) v = v * 85 + 84;
        for (int k = 3; k >= 5 - n; --k) out += char((v >> (8 * k)) & 255);
    }
    return out;
}

// ---- The document -----------------------------------------------------------------------------------------------

class Document {
public:
    std::string data;
    PObj root;

    bool load(std::string* error) {
        // Every object where it is defined (a later definition, from an incremental update, over an earlier one), and
        // the objects in object streams.
        std::vector<size_t> objStreams;
        size_t p = 0;
        while ((p = data.find("obj", p)) != std::string::npos) {
            const size_t after = p + 3;
            if (after < data.size() && !isWs(data[after]) && !isDelim(data[after])) {
                p = after;
                continue;
            }
            // Back over "N G ".
            size_t q = p;
            auto backWs = [&] {
                const size_t was = q;
                while (q > 0 && isWs(data[q - 1])) --q;
                return q < was;
            };
            auto backDigits = [&] {
                const size_t was = q;
                while (q > 0 && std::isdigit(uint8_t(data[q - 1]))) --q;
                return q < was;
            };
            if (!backWs() || !backDigits() || !backWs() || !backDigits() || (q > 0 && !isWs(data[q - 1]) && !isDelim(data[q - 1]))) {
                p = after;
                continue;
            }
            const int num = std::atoi(data.c_str() + q);
            Lexer lx(data, after);
            PObj o = lx.next();
            size_t end = lx.pos();
            lx.skip();
            if (data.compare(lx.pos(), 6, "stream") == 0) {
                size_t start = lx.pos() + 6;
                if (start < data.size() && data[start] == '\r') ++start;
                if (start < data.size() && data[start] == '\n') ++start;
                size_t length = o["Length"].is(PObj::Num) ? size_t(std::max(0.0, o["Length"].n)) : std::string::npos;
                size_t stop = length != std::string::npos && start + length <= data.size() ? start + length : std::string::npos;
                // (A length that does not end at "endstream": found by looking for it.)
                if (stop != std::string::npos) {
                    size_t k = stop;
                    while (k < data.size() && isWs(data[k])) ++k;
                    if (data.compare(k, 9, "endstream") != 0) stop = std::string::npos;
                }
                if (stop == std::string::npos) {
                    const size_t es = data.find("endstream", start);
                    stop = es == std::string::npos ? data.size() : es;
                    while (stop > start && (data[stop - 1] == '\n' || data[stop - 1] == '\r')) --stop;
                }
                o.stream = std::make_shared<std::string>(data.substr(start, stop - start));
                end = stop;
                const size_t es = data.find("endstream", stop);
                if (es != std::string::npos) end = es + 9;
            }
            objects_[num] = o;
            if (o["Type"].s == "ObjStm") objStreams.push_back(size_t(num));
            if (o["Type"].s == "XRef" && o["Root"].is(PObj::Ref)) rootRef_ = o["Root"];
            p = std::max(end, after);
        }
        // Trailers: the last one's Root.
        for (size_t t = data.rfind("trailer"); t != std::string::npos; t = std::string::npos) {
            Lexer lx(data, t + 7);
            const PObj tr = lx.next();
            if (tr["Root"].is(PObj::Ref)) rootRef_ = tr["Root"];
        }
        // Objects in object streams (an object defined in the file itself over one in a stream before it). Each stream
        // once, whatever number of times the file defines it (the last definition, read where it stands last): a stream
        // defined again and again would otherwise be inflated and read through again for each.
        {
            std::set<size_t> seen;
            std::vector<size_t> once;
            for (auto it = objStreams.rbegin(); it != objStreams.rend(); ++it)
                if (seen.insert(*it).second) once.push_back(*it);
            objStreams.assign(once.rbegin(), once.rend());
        }
        const int64_t all = unpackLeft_;
        unpackLeft_ = kMaxObjectBytes;
        int64_t values = kMaxPackedValues;
        for (size_t s : objStreams) {
            const PObj stm = objects_[int(s)];
            const std::string body = decoded(stm);
            if (tooMuch_) break;
            const int n = stm["N"].is(PObj::Num) ? int(stm["N"].n) : 0;
            const size_t first = stm["First"].is(PObj::Num) ? size_t(std::max(0.0, stm["First"].n)) : 0;
            Lexer head(body);
            std::vector<std::pair<int, size_t>> where;
            for (int i = 0; i < n && i < 100000; ++i) {
                const PObj a = head.next(), b = head.next();
                if (!a.is(PObj::Num) || !b.is(PObj::Num)) break;
                where.push_back({int(a.n), size_t(std::max(0.0, b.n))});
            }
            // (each object read from its own bytes, up to the next object taken: offsets that go back or past the
            // stream are not taken, as objects or as the end of the one before, so no byte is read for more than one)
            if (first > body.size()) continue;
            std::vector<std::pair<int, size_t>> taken;
            for (const auto& [num, off] : where)
                if (off <= body.size() - first && (taken.empty() || off > taken.back().second)) taken.push_back({num, off});
            for (size_t i = 0; i < taken.size(); ++i) {
                const auto& [num, off] = taken[i];
                const size_t end = i + 1 < taken.size() ? first + taken[i + 1].second : body.size();
                if (objects_.count(num) && !inStreams_.count(num)) continue;
                const std::string own = body.substr(first + off, end - (first + off));
                Lexer lx(own, 0, &values);
                objects_[num] = lx.next();
                inStreams_.insert(num);
            }
            if (values < 0) tooMuch_ = true;
            if (tooMuch_) break;
        }
        if (tooMuch_) {
            if (error) *error = tooMuchError();
            return false;
        }
        unpackLeft_ = all - (kMaxObjectBytes - unpackLeft_);
        if (!rootRef_.is(PObj::Ref))
            for (const auto& [num, o] : objects_)
                if (o["Type"].s == "Catalog") {
                    rootRef_.t = PObj::Ref;
                    rootRef_.num = num;
                }
        root = resolve(rootRef_);
        if (!root.is(PObj::Dict)) {
            if (error) *error = "Not a readable PDF (no document catalog)";
            return false;
        }
        return true;
    }

    PObj resolve(const PObj& o, int depth = 0) const {
        if (!o.is(PObj::Ref) || depth > 16) return o;
        const auto it = objects_.find(o.num);
        return it == objects_.end() ? PObj{} : resolve(it->second, depth + 1);
    }
    PObj get(const PObj& o, const std::string& key) const { return resolve(resolve(o)[key]); }

    // Whether the file's streams came to more than one file may unpack (nothing more is decoded then), and what to say.
    bool tooMuch() const { return tooMuch_; }
    static std::string tooMuchError() { return "The PDF unpacks to far more data than any artwork holds, so it is not read"; }

    // A stream's data with its filters undone (all but the image ones, DCTDecode and the like, which stay as they are).
    // Everything taken from a stream or made by a filter counts against what the whole document may unpack: streams
    // each within its own limit could otherwise be thousands, or one of them drawn or filtered thousands of times.
    std::string decoded(const PObj& s, std::string* imageFilter = nullptr) const {
        if (!s.stream || !spend(s.stream->size())) return {};
        std::string out = *s.stream;
        PObj filters = resolve(s["Filter"]), parms = resolve(s["DecodeParms"]);
        std::vector<PObj> fs, ps;
        if (filters.is(PObj::Name)) fs.push_back(filters), ps.push_back(parms);
        for (size_t i = 0; i < filters.size(); ++i) fs.push_back(resolve(filters.at(i))), ps.push_back(resolve(parms.at(i)));
        for (size_t i = 0; i < fs.size(); ++i) {
            const std::string& f = fs[i].s;
            if (f == "FlateDecode" || f == "Fl") {
                std::string x;
                const size_t limit = size_t(std::min(kMaxStreamBytes, unpackLeft_));
                if (limit == 0) tooMuch_ = true;
                if (tooMuch_ || !inflateZlib(out, x, limit)) return {};
                // (stopped by what the document has left, not by the stream's own limit: a stored block of up to 64 KB
                // that would go past it is not begun)
                if (int64_t(limit) < kMaxStreamBytes && x.size() + 65536 > limit) tooMuch_ = true;
                if (!spend(x.size())) return {};
                out = unpredict(x, ps[i]);
            } else if (f == "ASCIIHexDecode" || f == "AHx") {
                std::string x, hex;
                for (char c : out) {
                    if (c == '>') break;
                    if (std::isxdigit(uint8_t(c))) hex += c;
                }
                if (hex.size() % 2) hex += '0';
                for (size_t k = 0; k < hex.size(); k += 2) x += char(std::stoi(hex.substr(k, 2), nullptr, 16));
                out = x;
                if (!spend(out.size())) return {};
            } else if (f == "ASCII85Decode" || f == "A85") {
                out = ascii85(out);
                if (!spend(out.size())) return {};
            } else {
                if (imageFilter) *imageFilter = f;
                break;
            }
        }
        return out;
    }

private:
    // One stream's data; the object streams' together, and the values read from them (each takes some hundred bytes of
    // memory); and everything the document unpacks: all the pixels a page's pictures may have (kMaxPagePixels) in colour,
    // and as much again as its forms may hold.
    static constexpr int64_t kMaxStreamBytes = int64_t(512) << 20;
    static constexpr int64_t kMaxObjectBytes = int64_t(512) << 20;
    static constexpr int64_t kMaxPackedValues = int64_t(1) << 25;
    static constexpr int64_t kMaxDocumentBytes = int64_t(4) << 30;
    bool spend(size_t bytes) const {
        if (int64_t(bytes) > unpackLeft_) tooMuch_ = true;
        if (tooMuch_) return false;
        unpackLeft_ -= int64_t(bytes);
        return true;
    }
    mutable int64_t unpackLeft_ = kMaxDocumentBytes;
    mutable bool tooMuch_ = false;
    std::map<int, PObj> objects_;
    std::set<int> inStreams_;
    PObj rootRef_;
};

// ---- Drawing ----------------------------------------------------------------------------------------------------

struct Matrix {
    double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    // This, then m.
    Matrix then(const Matrix& m) const {
        return {a * m.a + b * m.c, a * m.b + b * m.d, c * m.a + d * m.c, c * m.b + d * m.d, e * m.a + f * m.c + m.e, e * m.b + f * m.d + m.f};
    }
    void map(double x, double y, double& ox, double& oy) const {
        ox = a * x + c * y + e;
        oy = b * x + d * y + f;
    }
};

std::string num(double v) {
    if (!std::isfinite(v)) v = 0;
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.4f", v);
    std::string s = buf;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    if (s == "-0") s = "0";
    return s.empty() ? "0" : s;
}

std::string matrixAttr(const Matrix& m) {
    return "matrix(" + num(m.a) + " " + num(m.b) + " " + num(m.c) + " " + num(m.d) + " " + num(m.e) + " " + num(m.f) + ")";
}

std::string xmlEscape(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '&') o += "&amp;";
        else if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else if (c == '"') o += "&quot;";
        else if (uint8_t(c) < 0x20 && c != '\t' && c != '\n') o += ' ';
        else o += c;
    }
    return o;
}

struct Color {
    double r = 0, g = 0, b = 0;
};

std::string hexColor(const Color& c) {
    char buf[8];
    auto v = [](double x) { return int(std::lround(std::clamp(x, 0.0, 1.0) * 255)); };
    std::snprintf(buf, sizeof buf, "#%02x%02x%02x", v(c.r), v(c.g), v(c.b));
    return buf;
}

Color fromComponents(const std::vector<double>& v) {
    if (v.size() >= 4) {
        const double k = v[3];
        return {(1 - v[0]) * (1 - k), (1 - v[1]) * (1 - k), (1 - v[2]) * (1 - k)};
    }
    if (v.size() == 3) return {v[0], v[1], v[2]};
    if (v.size() == 1) return {v[0], v[0], v[0]};
    return {};
}

struct Font {
    std::string family, style;
    bool bold = false, italic = false;
    bool twoByte = false;
    std::map<unsigned, std::u32string> unicode;
    std::map<unsigned, double> widths;  // in thousandths of the size
    double defaultWidth = 500;
};

void parseToUnicode(const std::string& cmap, Font& f) {
    Lexer lx(cmap);
    std::vector<PObj> stack;
    auto code = [](const std::string& s) {
        unsigned v = 0;
        for (unsigned char c : s) v = (v << 8) | c;
        return v;
    };
    auto text = [](const std::string& s) {
        std::u32string out;
        for (size_t i = 0; i + 1 < s.size(); i += 2) {
            char32_t u = char32_t((uint8_t(s[i]) << 8) | uint8_t(s[i + 1]));
            if (u >= 0xd800 && u < 0xdc00 && i + 3 < s.size()) {
                const char32_t lo = char32_t((uint8_t(s[i + 2]) << 8) | uint8_t(s[i + 3]));
                u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
                i += 2;
            }
            out += u;
        }
        if (s.size() == 1) out += char32_t(uint8_t(s[0]));
        return out;
    };
    std::string mode;
    while (!lx.atEnd()) {
        PObj o = lx.next();
        if (o.is(PObj::Op)) {
            if (o.s == "beginbfchar" || o.s == "beginbfrange" || o.s == "begincodespacerange") mode = o.s;
            else if (o.s == "endbfchar" || o.s == "endbfrange" || o.s == "endcodespacerange") mode.clear();
            stack.clear();
            continue;
        }
        stack.push_back(o);
        if (mode == "begincodespacerange" && stack.size() == 2) {
            if (stack[0].s.size() >= 2) f.twoByte = true;
            stack.clear();
        } else if (mode == "beginbfchar" && stack.size() == 2) {
            f.unicode[code(stack[0].s)] = text(stack[1].s);
            stack.clear();
        } else if (mode == "beginbfrange" && stack.size() == 3) {
            const unsigned lo = code(stack[0].s), hi = code(stack[1].s);
            for (unsigned c = lo; c <= hi && c - lo < 65536; ++c) {
                if (stack[2].is(PObj::Arr)) {
                    if (c - lo < stack[2].size()) f.unicode[c] = text(stack[2].at(c - lo).s);
                } else {
                    std::u32string t = text(stack[2].s);
                    if (!t.empty()) t.back() += char32_t(c - lo);
                    f.unicode[c] = t;
                }
            }
            stack.clear();
        }
    }
}

// A few glyph names (an Encoding's Differences) as their characters; single letters and digits are themselves.
char32_t glyphNameChar(const std::string& n) {
    static const std::map<std::string, char32_t> names = {
        {"space", ' '},       {"exclam", '!'},       {"quotedbl", '"'},    {"numbersign", '#'}, {"dollar", '$'},     {"percent", '%'},
        {"ampersand", '&'},   {"quotesingle", '\''}, {"parenleft", '('},   {"parenright", ')'}, {"asterisk", '*'},   {"plus", '+'},
        {"comma", ','},       {"hyphen", '-'},       {"period", '.'},      {"slash", '/'},      {"zero", '0'},       {"one", '1'},
        {"two", '2'},         {"three", '3'},        {"four", '4'},        {"five", '5'},       {"six", '6'},        {"seven", '7'},
        {"eight", '8'},       {"nine", '9'},         {"colon", ':'},       {"semicolon", ';'},  {"less", '<'},       {"equal", '='},
        {"greater", '>'},     {"question", '?'},     {"at", '@'},          {"bracketleft", '['}, {"backslash", '\\'}, {"bracketright", ']'},
        {"underscore", '_'},  {"quoteleft", 0x2018}, {"quoteright", 0x2019}, {"quotedblleft", 0x201c}, {"quotedblright", 0x201d},
        {"endash", 0x2013},   {"emdash", 0x2014},    {"bullet", 0x2022},   {"ellipsis", 0x2026}, {"copyright", 0xa9}, {"registered", 0xae},
        {"degree", 0xb0},     {"eacute", 0xe9},      {"egrave", 0xe8},     {"agrave", 0xe0},    {"ccedilla", 0xe7},  {"udieresis", 0xfc},
        {"odieresis", 0xf6},  {"adieresis", 0xe4},   {"germandbls", 0xdf}, {"fi", 0xfb01},      {"fl", 0xfb02}};
    if (n.size() == 1) return char32_t(uint8_t(n[0]));
    const auto it = names.find(n);
    if (it != names.end()) return it->second;
    if (n.size() == 7 && n.rfind("uni", 0) == 0) return char32_t(std::strtoul(n.c_str() + 3, nullptr, 16));
    return 0;
}

// Windows-1252's characters 128 to 159 (WinAnsiEncoding); the rest are Latin-1's.
char32_t winAnsi(unsigned c) {
    static const char32_t high[32] = {0x20ac, 0, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030, 0x160, 0x2039, 0x152, 0, 0x17d, 0,
                                      0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0, 0x17e, 0x178};
    if (c >= 128 && c < 160) return high[c - 128];
    return char32_t(c);
}

struct Layer {
    std::string name;
    bool hidden = false;
    std::string body;
};

struct State {
    Matrix ctm;
    Color fill, stroke;
    double fillAlpha = 1, strokeAlpha = 1;
    double lineWidth = 1, miter = 10;
    int cap = 0, join = 0;
    std::vector<double> dash;
    double dashPhase = 0;
    std::vector<std::string> clips;  // clipPath ids, outermost first
    int fillComponents = 1, strokeComponents = 1;
    // Text state.
    double charSpace = 0, wordSpace = 0, hscale = 1, leading = 0, size = 12, rise = 0;
    int render = 0;
    const Font* font = nullptr;
};

class Painter {
public:
    Painter(const Document& doc, const Matrix& page) : doc_(doc), page_(page) {}

    std::string defs;
    std::vector<Layer> layers;  // in the order they are first drawn in
    std::map<int, size_t> ocgLayer;   // optional content group (object) -> its layer
    std::set<int> hiddenOcgs;
    std::map<int, std::string> ocgNames;

    void run(const std::string& content, const PObj& resources, int depth = 0) {
        if (depth > 12) return;
        Lexer lx(content);
        std::vector<PObj> ops;
        while (!lx.atEnd()) {
            // (a page's whole drawing, forms within forms included, is limited: forms that draw themselves many
            // times over would otherwise run for ever)
            if (++work_ > kMaxWork) return;
            PObj o = lx.next();
            if (!o.is(PObj::Op)) {
                ops.push_back(std::move(o));
                if (ops.size() > 4096) ops.erase(ops.begin(), ops.begin() + 2048);  // (half at a time, not one by one)
                continue;
            }
            if (o.s == "BI") {
                // (An inline image: past its data.)
                const size_t id = content.find("ID", lx.pos());
                size_t ei = id == std::string::npos ? std::string::npos : content.find("EI", id + 2);
                while (ei != std::string::npos && !(isWs(content[ei - 1]) && (ei + 2 >= content.size() || isWs(content[ei + 2]))))
                    ei = content.find("EI", ei + 2);
                lx.seek(ei == std::string::npos ? content.size() : ei + 2);
                ops.clear();
                continue;
            }
            op(o.s, ops, resources, depth);
            ops.clear();
        }
        flushText();
    }

private:
    // What one page may draw: operands and operators read, forms drawn, the bytes of the forms drawn, and an image's
    // pixels. Far past any real artwork; a page that reaches one is drawn as far as it got.
    static constexpr size_t kMaxWork = size_t(1) << 25;
    static constexpr size_t kMaxForms = 100000;
    static constexpr size_t kMaxFormBytes = size_t(1) << 30;
    static constexpr int64_t kMaxImagePixels = int64_t(1) << 27;
    size_t work_ = 0, forms_ = 0, formBytes_ = 0;
    const Document& doc_;
    Matrix page_;
    State gs_;
    std::vector<State> saved_;
    std::string path_;
    double cx_ = 0, cy_ = 0;
    int pendingClip_ = 0;  // 1 nonzero, 2 even-odd
    int clipCount_ = 0;
    std::vector<long> marked_;  // the optional content group each marked section is in, -1 for none
    std::map<const void*, std::unique_ptr<Font>> fonts_;
    // Text.
    Matrix tm_, tlm_;
    struct Run {
        bool active = false;
        std::u32string text;
        Matrix start;  // text space (no size) to the page at its first letter
        double size = 0, expectX = 0, expectY = 0;
        const Font* font = nullptr;
        Color color;
        double alpha = 1;
        std::vector<std::string> clips;
        size_t layer = 0;
    } run_;

    static double nums(const std::vector<PObj>& ops, size_t i) { return i < ops.size() && ops[i].is(PObj::Num) ? ops[i].n : 0; }

    size_t currentLayer() {
        long ocg = -1;
        for (auto it = marked_.rbegin(); it != marked_.rend(); ++it)
            if (*it >= 0) {
                ocg = *it;
                break;
            }
        if (ocg >= 0) {
            const auto it = ocgLayer.find(int(ocg));
            if (it != ocgLayer.end()) return it->second;
            Layer l;
            l.name = ocgNames.count(int(ocg)) ? ocgNames[int(ocg)] : "Layer " + std::to_string(layers.size() + 1);
            l.hidden = hiddenOcgs.count(int(ocg)) > 0;
            layers.push_back(l);
            return ocgLayer[int(ocg)] = layers.size() - 1;
        }
        if (unlayered_ == std::string::npos) {
            Layer l;
            l.name = layers.empty() ? "Page" : "Page content";
            layers.push_back(l);
            unlayered_ = layers.size() - 1;
        }
        return unlayered_;
    }
    size_t unlayered_ = std::string::npos;

    void put(const std::string& element, const std::vector<std::string>& clips, size_t layer) {
        std::string s = element;
        for (auto it = clips.rbegin(); it != clips.rend(); ++it) s = "<g clip-path=\"url(#" + *it + ")\">" + s + "</g>";
        layers[layer].body += s + "\n";
    }

    void paint(bool fill, bool stroke, bool evenOdd) {
        flushText();
        if (!path_.empty() && (fill || stroke)) {
            const Matrix m = gs_.ctm.then(page_);
            std::string e = "<path d=\"" + path_ + "\" transform=\"" + matrixAttr(m) + "\"";
            if (fill) {
                e += " fill=\"" + hexColor(gs_.fill) + "\"";
                if (gs_.fillAlpha < 1) e += " fill-opacity=\"" + num(gs_.fillAlpha) + "\"";
                if (evenOdd) e += " fill-rule=\"evenodd\"";
            } else e += " fill=\"none\"";
            if (stroke) {
                e += " stroke=\"" + hexColor(gs_.stroke) + "\" stroke-width=\"" + num(std::max(gs_.lineWidth, 0.0)) + "\"";
                if (gs_.lineWidth <= 0) e += " vector-effect=\"non-scaling-stroke\"";
                if (gs_.strokeAlpha < 1) e += " stroke-opacity=\"" + num(gs_.strokeAlpha) + "\"";
                static const char* caps[] = {"butt", "round", "square"};
                static const char* joins[] = {"miter", "round", "bevel"};
                if (gs_.cap) e += std::string(" stroke-linecap=\"") + caps[std::clamp(gs_.cap, 0, 2)] + "\"";
                if (gs_.join) e += std::string(" stroke-linejoin=\"") + joins[std::clamp(gs_.join, 0, 2)] + "\"";
                if (gs_.miter != 4) e += " stroke-miterlimit=\"" + num(std::max(1.0, gs_.miter)) + "\"";
                bool anyDash = false;
                for (double d : gs_.dash) anyDash = anyDash || d > 0;
                if (anyDash) {
                    std::string list;
                    for (double d : gs_.dash) list += (list.empty() ? "" : " ") + num(d);
                    e += " stroke-dasharray=\"" + list + "\"";
                    if (gs_.dashPhase != 0) e += " stroke-dashoffset=\"" + num(gs_.dashPhase) + "\"";
                }
            }
            e += "/>";
            put(e, gs_.clips, currentLayer());
        }
        if (pendingClip_ && !path_.empty()) {
            const std::string id = "pdfclip" + std::to_string(++clipCount_);
            defs += "<clipPath id=\"" + id + "\" clipPathUnits=\"userSpaceOnUse\"><path d=\"" + path_ + "\" transform=\"" +
                    matrixAttr(gs_.ctm.then(page_)) + "\"" + (pendingClip_ == 2 ? " clip-rule=\"evenodd\"" : "") + "/></clipPath>\n";
            gs_.clips.push_back(id);
        }
        pendingClip_ = 0;
        path_.clear();
    }

    Color colorOf(const std::vector<PObj>& ops) {
        std::vector<double> v;
        for (const PObj& o : ops)
            if (o.is(PObj::Num)) v.push_back(o.n);
        return fromComponents(v);
    }

    int componentsOf(const PObj& space, const PObj& resources) {
        PObj cs = space;
        if (cs.is(PObj::Name)) {
            if (cs.s == "DeviceGray" || cs.s == "G" || cs.s == "CalGray") return 1;
            if (cs.s == "DeviceRGB" || cs.s == "RGB" || cs.s == "CalRGB" || cs.s == "Lab") return 3;
            if (cs.s == "DeviceCMYK" || cs.s == "CMYK") return 4;
            if (cs.s == "Pattern") return 0;
            cs = doc_.get(doc_.get(resources, "ColorSpace"), cs.s);
        }
        cs = doc_.resolve(cs);
        if (cs.is(PObj::Name)) return componentsOf(cs, PObj{});
        if (cs.is(PObj::Arr) && cs.size() >= 2) {
            const std::string kind = doc_.resolve(cs.at(0)).s;
            if (kind == "ICCBased") {
                const PObj s = doc_.resolve(cs.at(1));
                return s["N"].is(PObj::Num) ? int(s["N"].n) : 3;
            }
            if (kind == "CalRGB" || kind == "Lab") return 3;
            if (kind == "CalGray") return 1;
            if (kind == "Separation" || kind == "DeviceN") return -1;  // (a tint: drawn as grey)
            if (kind == "Indexed") return -2;
        }
        return 1;
    }

    Color fromSpace(const std::vector<PObj>& ops, int components) {
        std::vector<double> v;
        for (const PObj& o : ops)
            if (o.is(PObj::Num)) v.push_back(o.n);
        if (components == -1 && !v.empty()) return {1 - v[0], 1 - v[0], 1 - v[0]};
        if (components == 0 || components == -2) return {0.5, 0.5, 0.5};
        return fromComponents(v);
    }

    const Font* fontOf(const PObj& resources, const std::string& name) {
        const PObj f = doc_.get(doc_.get(resources, "Font"), name);
        if (!f.is(PObj::Dict)) return nullptr;
        const void* key = f.d.get();
        auto& slot = fonts_[key];
        if (slot) return slot.get();
        slot = std::make_unique<Font>();
        Font& font = *slot;
        std::string base = doc_.resolve(f["BaseFont"]).s;
        if (base.size() > 7 && base[6] == '+') base = base.substr(7);
        const PObj descendant = doc_.resolve(doc_.resolve(f["DescendantFonts"]).at(0));
        PObj desc = doc_.resolve(f["FontDescriptor"]);
        if (!desc.is(PObj::Dict)) desc = doc_.resolve(descendant["FontDescriptor"]);
        std::string family = doc_.resolve(desc["FontFamily"]).s, style;
        const size_t dash = base.find_first_of("-,");
        if (family.empty()) family = base.substr(0, dash);
        if (dash != std::string::npos) style = base.substr(dash + 1);
        font.family = family;
        font.style = style;
        font.bold = style.find("Bold") != std::string::npos || style.find("Black") != std::string::npos || style.find("Heavy") != std::string::npos ||
                    base.find("Bold") != std::string::npos || (desc["FontWeight"].is(PObj::Num) && desc["FontWeight"].n >= 600);
        font.italic = style.find("Italic") != std::string::npos || style.find("Oblique") != std::string::npos ||
                      (desc["Flags"].is(PObj::Num) && (int(desc["Flags"].n) & 64));
        const std::string subtype = doc_.resolve(f["Subtype"]).s;
        if (subtype == "Type0") {
            font.twoByte = true;
            font.defaultWidth = descendant["DW"].is(PObj::Num) ? descendant["DW"].n : 1000;
            const PObj w = doc_.resolve(descendant["W"]);
            for (size_t i = 0; i + 1 < w.size();) {
                // (a code below 0, damage, is an int first: it then counts from the top, where no character is)
                const unsigned first = unsigned(int(doc_.resolve(w.at(i)).n));
                const PObj next = doc_.resolve(w.at(i + 1));
                if (next.is(PObj::Arr)) {
                    for (size_t k = 0; k < next.size(); ++k) font.widths[first + unsigned(k)] = doc_.resolve(next.at(k)).n;
                    i += 2;
                } else {
                    const unsigned last = unsigned(int(next.n));
                    const double width = doc_.resolve(w.at(i + 2)).n;
                    for (unsigned c = first; c <= last && c - first < 65536; ++c) font.widths[c] = width;
                    i += 3;
                }
            }
        } else {
            const PObj widths = doc_.resolve(f["Widths"]);
            const unsigned first = f["FirstChar"].is(PObj::Num) ? unsigned(int(f["FirstChar"].n)) : 0;
            for (size_t k = 0; k < widths.size(); ++k) font.widths[first + unsigned(k)] = doc_.resolve(widths.at(k)).n;
            if (desc["MissingWidth"].is(PObj::Num)) font.defaultWidth = desc["MissingWidth"].n;
            // Its encoding's differences.
            const PObj enc = doc_.resolve(f["Encoding"]);
            const PObj diffs = doc_.resolve(enc["Differences"]);
            unsigned code = 0;
            for (size_t k = 0; k < diffs.size(); ++k) {
                const PObj x = doc_.resolve(diffs.at(k));
                if (x.is(PObj::Num)) code = unsigned(int(x.n));
                else if (x.is(PObj::Name)) {
                    if (const char32_t ch = glyphNameChar(x.s)) font.unicode[code] = std::u32string(1, ch);
                    ++code;
                }
            }
        }
        const PObj toUnicode = doc_.resolve(f["ToUnicode"]);
        if (toUnicode.stream) {
            const bool twoByte = font.twoByte;
            parseToUnicode(doc_.decoded(toUnicode), font);
            font.twoByte = twoByte || subtype == "Type0";
        }
        return slot.get();
    }

    void flushText() {
        if (!run_.active) return;
        run_.active = false;
        std::u32string t = run_.text;
        while (!t.empty() && t.back() == ' ') t.pop_back();
        while (!t.empty() && t.front() == ' ') t.erase(t.begin());
        if (t.empty()) return;
        const std::string words = QString::fromUcs4(t.data(), qsizetype(t.size())).toStdString();
        // SVG's text space is y down; the run's is y up.
        const Matrix m = Matrix{1, 0, 0, -1, 0, 0}.then(run_.start).then(page_);
        std::string e = "<text";
        const double sx = std::hypot(m.a, m.b), sy = std::hypot(m.c, m.d);
        if (std::fabs(m.b) < 1e-9 && std::fabs(m.c) < 1e-9 && m.a > 0 && m.d > 0 && std::fabs(sx - sy) < 1e-6 * std::max(1.0, sx))
            e += " x=\"" + num(m.e) + "\" y=\"" + num(m.f) + "\" font-size=\"" + num(run_.size * m.a) + "\"";
        else e += " transform=\"" + matrixAttr(m) + "\" font-size=\"" + num(run_.size) + "\"";
        if (run_.font) {
            e += " font-family=\"" + xmlEscape(run_.font->family) + "\"";
            if (run_.font->bold) e += " font-weight=\"bold\"";
            if (run_.font->italic) e += " font-style=\"italic\"";
        }
        e += " fill=\"" + hexColor(run_.color) + "\"";
        if (run_.alpha < 1) e += " fill-opacity=\"" + num(run_.alpha) + "\"";
        e += ">" + xmlEscape(words) + "</text>";
        put(e, run_.clips, run_.layer);
    }

    void showText(const std::string& bytes) {
        const Font* font = gs_.font;
        const bool visible = gs_.render != 3 && gs_.render != 7;
        const bool twoByte = font && font->twoByte;
        const Matrix textToPage = Matrix{gs_.hscale, 0, 0, 1, 0, gs_.rise}.then(tm_).then(gs_.ctm);
        double px, py;
        textToPage.map(0, 0, px, py);
        const Color color = gs_.render == 1 || gs_.render == 5 ? gs_.stroke : gs_.fill;
        const double alpha = gs_.render == 1 || gs_.render == 5 ? gs_.strokeAlpha : gs_.fillAlpha;
        const size_t layer = visible ? currentLayer() : 0;
        if (visible) {
            // Carried on from the run before when it is on its line, close after it, in the same look.
            bool joins = run_.active && run_.font == font && run_.size == gs_.size && run_.layer == layer && run_.clips == gs_.clips &&
                         hexColor(run_.color) == hexColor(color) && run_.alpha == alpha;
            if (joins) {
                const Matrix& s = run_.start;
                joins = std::fabs(s.a - textToPage.a) < 1e-6 && std::fabs(s.b - textToPage.b) < 1e-6 && std::fabs(s.c - textToPage.c) < 1e-6 &&
                        std::fabs(s.d - textToPage.d) < 1e-6;
                // (In the run's own text space: across its line, and how far along from where it left off.)
                const double det = s.a * s.d - s.b * s.c;
                if (joins && std::fabs(det) > 1e-12) {
                    const double dx = px - run_.expectX, dy = py - run_.expectY;
                    const double along = (dx * s.d - dy * s.c) / det, across = (-dx * s.b + dy * s.a) / det;
                    joins = std::fabs(across) < 0.1 * gs_.size && along > -0.2 * gs_.size && along < 1.5 * gs_.size;
                    if (joins && along > 0.2 * gs_.size && !run_.text.empty() && run_.text.back() != ' ') run_.text += ' ';
                } else joins = false;
            }
            if (!joins) {
                flushText();
                run_ = Run{};
                run_.active = true;
                run_.start = textToPage;
                run_.size = gs_.size;
                run_.font = font;
                run_.color = color;
                run_.alpha = alpha;
                run_.clips = gs_.clips;
                run_.layer = layer;
            }
        }
        for (size_t i = 0; i < bytes.size();) {
            unsigned code = uint8_t(bytes[i]);
            if (twoByte && i + 1 < bytes.size()) code = (code << 8) | uint8_t(bytes[i + 1]), i += 2;
            else ++i;
            std::u32string ch;
            if (font) {
                const auto u = font->unicode.find(code);
                if (u != font->unicode.end()) ch = u->second;
            }
            if (ch.empty() && !twoByte) ch = std::u32string(1, winAnsi(code));
            if (visible) run_.text += ch;
            double w = font ? font->defaultWidth : 500;
            if (font) {
                const auto it = font->widths.find(code);
                if (it != font->widths.end()) w = it->second;
            }
            const double advance = (w / 1000 * gs_.size + gs_.charSpace + (!twoByte && code == 32 ? gs_.wordSpace : 0)) * gs_.hscale;
            tm_ = Matrix{1, 0, 0, 1, advance, 0}.then(tm_);
        }
        if (visible) Matrix{gs_.hscale, 0, 0, 1, 0, gs_.rise}.then(tm_).then(gs_.ctm).map(0, 0, run_.expectX, run_.expectY);
    }

    // An image's /Decode: what its samples stand for, a pair for each component (from the value of a sample of nothing to
    // that of a full one). None given is [0 1]: each as it is.
    // Whether a one-bit image's says that a 0 stands for 1 and a 1 for 0.
    bool decodeInverted(const PObj& x) const {
        const PObj d = doc_.resolve(x["Decode"]);
        return d.size() >= 2 && doc_.resolve(d.at(0)).n > doc_.resolve(d.at(1)).n;
    }
    // An 8-bit image's as a table for each component, its values times `full` (255 for a colour; 1 for a palette, whose
    // values are entries); empty where samples stand for themselves.
    std::vector<std::array<uint8_t, 256>> decodeTables(const PObj& x, int components, double full) const {
        const PObj d = doc_.resolve(x["Decode"]);
        if (d.size() < size_t(components) * 2) return {};
        std::vector<std::array<uint8_t, 256>> tables(static_cast<size_t>(components));
        for (size_t k = 0; k < tables.size(); ++k) {
            const double from = doc_.resolve(d.at(2 * k)).n * full, to = doc_.resolve(d.at(2 * k + 1)).n * full;
            for (size_t v = 0; v < 256; ++v) tables[k][v] = uint8_t(std::lround(std::clamp(from + double(v) * (to - from) / 255, 0.0, 255.0)));
        }
        return tables;
    }

    // An image XObject as a data URI (empty if it is not drawn).
    std::string imageUri(const PObj& x) {
        std::string filter;
        const int w = int(doc_.resolve(x["Width"]).n), h = int(doc_.resolve(x["Height"]).n);
        if (w <= 0 || h <= 0 || w > 30000 || h > 30000) return {};
        if (int64_t(w) * h > kMaxImagePixels) return {};  // (an image is made in memory before it is written out)
        // (its pixels counted before its data is inflated or a picture made of it: a page makes so many and no more)
        if (!afford(int64_t(w) * h)) return {};
        const std::string bytes = doc_.decoded(x, &filter);
        if (bytes.empty()) return {};
        const PObj smask = doc_.resolve(x["SMask"]);
        QImage img;
        std::string uri;
        if (filter == "DCTDecode" || filter == "DCT") {
            if (!smask.is(PObj::Dict)) uri = "data:image/jpeg;base64," + QByteArray::fromStdString(bytes).toBase64().toStdString();
            else img = QImage::fromData(QByteArray::fromStdString(bytes)).convertToFormat(QImage::Format_ARGB32);
        } else if (filter.empty()) {
            const int bpc = x["BitsPerComponent"].is(PObj::Num) ? int(x["BitsPerComponent"].n) : 8;
            const bool stencil = doc_.resolve(x["ImageMask"]).n != 0;
            if (stencil || bpc == 1) {
                const size_t row = size_t((w + 7) / 8);
                if (bytes.size() < row * size_t(h)) return {};  // (an image without the bytes for its size)
                img = QImage(w, h, QImage::Format_ARGB32);
                const Color c = gs_.fill;
                const bool inverted = decodeInverted(x);
                for (int y = 0; y < h; ++y)
                    for (int i = 0; i < w; ++i) {
                        const size_t at = size_t(y) * row + size_t(i / 8);
                        const bool one = (at < bytes.size() && (uint8_t(bytes[at]) >> (7 - i % 8)) & 1) != inverted;
                        // (a stencil paints where its value is 0 and leaves clear where it is 1; a picture's 1 is white)
                        if (stencil) img.setPixel(i, y, one ? 0 : qRgba(int(c.r * 255), int(c.g * 255), int(c.b * 255), 255));
                        else img.setPixel(i, y, one ? qRgb(255, 255, 255) : qRgb(0, 0, 0));
                    }
            } else if (bpc == 8) {
                const PObj cs = doc_.resolve(x["ColorSpace"]);
                int n = componentsOf(cs, PObj{});
                std::string palette;
                if (cs.is(PObj::Arr) && doc_.resolve(cs.at(0)).s == "Indexed") {
                    const PObj base = doc_.resolve(cs.at(1));
                    n = -2;
                    const PObj lookup = doc_.resolve(cs.at(3));
                    palette = lookup.stream ? doc_.decoded(lookup) : lookup.s;
                    paletteComponents_ = std::max(1, componentsOf(base, PObj{}));
                }
                const int per = n == -2 ? 1 : std::max(1, std::abs(n));
                if (bytes.size() < size_t(w) * size_t(h) * size_t(per)) return {};
                img = QImage(w, h, QImage::Format_ARGB32);
                const auto decode = decodeTables(x, std::min(per, 4), n == -2 ? 1 : 255);
                for (int y = 0; y < h; ++y)
                    for (int i = 0; i < w; ++i) {
                        const uint8_t* raw = reinterpret_cast<const uint8_t*>(bytes.data()) + (size_t(y) * size_t(w) + size_t(i)) * size_t(per);
                        uint8_t p[4] = {};
                        for (size_t k = 0; k < size_t(std::min(per, 4)); ++k) p[k] = decode.empty() ? raw[k] : decode[k][raw[k]];
                        int r, g, b;
                        if (n == -2) {
                            const size_t at = size_t(p[0]) * size_t(paletteComponents_);
                            auto pc = [&](int k) { return at + size_t(k) < palette.size() ? uint8_t(palette[at + size_t(k)]) : 0; };
                            if (paletteComponents_ >= 3) r = pc(0), g = pc(1), b = pc(2);
                            else r = g = b = pc(0);
                        } else if (per >= 4) {
                            const double k = p[3] / 255.0;
                            r = int(std::lround((1 - p[0] / 255.0) * (1 - k) * 255)), g = int(std::lround((1 - p[1] / 255.0) * (1 - k) * 255)),
                            b = int(std::lround((1 - p[2] / 255.0) * (1 - k) * 255));
                        } else if (per == 3) r = p[0], g = p[1], b = p[2];
                        else r = g = b = p[0];
                        img.setPixel(i, y, qRgb(r, g, b));
                    }
            } else return {};
        } else return {};  // (a filter not read here)
        if (!img.isNull() && smask.is(PObj::Dict) && afford(int64_t(std::clamp(doc_.resolve(smask["Width"]).n, 0.0, 30000.0)) *
                                                             int64_t(std::clamp(doc_.resolve(smask["Height"]).n, 0.0, 30000.0)))) {
            std::string mf;
            const std::string alpha = doc_.decoded(smask, &mf);
            const int mw = int(doc_.resolve(smask["Width"]).n), mh = int(doc_.resolve(smask["Height"]).n);
            QImage m;
            if (mf.empty() && mw > 0 && mh > 0 && alpha.size() >= size_t(mw) * size_t(mh)) {
                m = QImage(reinterpret_cast<const uchar*>(alpha.data()), mw, mh, mw, QImage::Format_Grayscale8).copy();
            } else if (mf == "DCTDecode") m = QImage::fromData(QByteArray::fromStdString(alpha)).convertToFormat(QImage::Format_Grayscale8);
            if (const auto decode = decodeTables(smask, 1, 255); !m.isNull() && !decode.empty())
                for (int y = 0; y < m.height(); ++y) {
                    uchar* row = m.scanLine(y);
                    for (int i = 0; i < m.width(); ++i) row[i] = decode[0][row[i]];
                }
            if (!m.isNull()) {
                if (m.size() != img.size()) m = m.scaled(img.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                for (int y = 0; y < img.height(); ++y) {
                    QRgb* row = reinterpret_cast<QRgb*>(img.scanLine(y));
                    const uchar* a = m.constScanLine(y);
                    for (int i = 0; i < img.width(); ++i) row[i] = qRgba(qRed(row[i]), qGreen(row[i]), qBlue(row[i]), a[i]);
                }
            }
        }
        if (uri.empty()) {
            QByteArray png;
            QBuffer buf(&png);
            buf.open(QIODevice::WriteOnly);
            img.save(&buf, "PNG");
            uri = "data:image/png;base64," + png.toBase64().toStdString();
        }
        return uri;
    }

    // An image drawn: each image (a stencil's in each colour) made into a URI once however often it is drawn, and no more
    // than kMaxImageUriBytes of them on a page (an image drawn thousands of times would otherwise be written out each
    // time: gigabytes of SVG from one megabyte of picture).
    // Each is made only while the page can still take it (its URI checked against what is left before it is kept, and
    // nothing made once the page holds all it may), and the pixels the page's images are made from are counted before
    // each is made: kMaxPagePixels in all. A stencil (one colour through a mask of bits) is made into a picture once,
    // a palette of two colours, and drawn in another colour by changing its palette's second colour in the PNG's bytes,
    // not by making the picture again (one large stencil in 10,000 colours made it 10,000 times).
    std::map<std::pair<const void*, std::string>, std::string> imageUris_;
    size_t imageUriBytes_ = 0;
    static constexpr size_t kMaxImageUriBytes = size_t(256) << 20;
    int64_t pixelsMade_ = 0;
    static constexpr int64_t kMaxPagePixels = int64_t(1) << 30;
    bool afford(int64_t pixels) {
        if (pixels > kMaxPagePixels - pixelsMade_) return false;
        pixelsMade_ += pixels;
        return true;
    }
    std::map<const void*, QByteArray> stencilPngs_;  // (each stencil's PNG, in the colour it was first drawn in)
    // A stencil's PNG, 1 bit a pixel: the colour where the stencil's bit is 0 and clear where it is 1, or the other way
    // round where its /Decode is [1 0].
    QByteArray stencilPng(const PObj& x, const Color& c) {
        const int w = int(doc_.resolve(x["Width"]).n), h = int(doc_.resolve(x["Height"]).n);
        if (w <= 0 || h <= 0 || w > 30000 || h > 30000 || int64_t(w) * h > kMaxImagePixels || !afford(int64_t(w) * h)) return {};
        std::string filter;
        const std::string bytes = doc_.decoded(x, &filter);
        const size_t row = size_t((w + 7) / 8);
        if (!filter.empty() || bytes.size() < row * size_t(h)) return {};  // (a filter not read here; or without its bytes)
        QImage img(w, h, QImage::Format_Mono);
        if (img.isNull()) return {};
        img.setColorTable({qRgba(0, 0, 0, 0), qRgba(int(c.r * 255), int(c.g * 255), int(c.b * 255), 255)});
        const uint8_t flip = decodeInverted(x) ? 0 : 0xff;  // (the PNG's 1 is the colour)
        for (int y = 0; y < h; ++y) {
            uchar* to = img.scanLine(y);
            for (size_t i = 0; i < row; ++i) to[i] = uchar(uint8_t(bytes[size_t(y) * row + i]) ^ flip);
        }
        QByteArray png;
        QBuffer buf(&png);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");
        return png;
    }
    // The PNG's palette's second colour made `c` (its chunk's CRC with it); false if it has no such palette.
    static bool recolour(QByteArray& png, const Color& c) {
        for (qsizetype at = 8; at + 12 <= png.size();) {
            const uint32_t len = uint32_t(uint8_t(png[at])) << 24 | uint32_t(uint8_t(png[at + 1])) << 16 | uint32_t(uint8_t(png[at + 2])) << 8 |
                                 uint8_t(png[at + 3]);
            if (len > uint32_t(png.size() - at - 12)) return false;
            if (png.mid(at + 4, 4) == "PLTE") {
                if (len < 6) return false;
                png[at + 8 + 3] = char(int(c.r * 255)), png[at + 8 + 4] = char(int(c.g * 255)), png[at + 8 + 5] = char(int(c.b * 255));
                const uint32_t crc = montage::crc32(png.constData() + at + 4, size_t(len) + 4);
                for (int k = 0; k < 4; ++k) png[at + 8 + qsizetype(len) + k] = char((crc >> (24 - 8 * k)) & 0xff);
                return true;
            }
            at += 12 + qsizetype(len);
        }
        return false;
    }
    std::string stencilUri(const PObj& x) {
        const Color c = gs_.fill;
        auto it = stencilPngs_.find(x.stream.get());
        if (it == stencilPngs_.end()) it = stencilPngs_.emplace(x.stream.get(), stencilPng(x, c)).first;
        // (Its size known before anything is copied: one the page has no room left for is not made only to be thrown
        // away, in colour after colour.)
        const std::string head = "data:image/png;base64,";
        const size_t size = head.size() + (size_t(it->second.size()) + 2) / 3 * 4;
        if (it->second.isEmpty() || size > kMaxImageUriBytes - imageUriBytes_) return {};
        QByteArray png = it->second;
        if (!recolour(png, c)) return {};
        return head + png.toBase64().toStdString();
    }
    void image(const PObj& x) {
        if (!x.stream) return;  // (an image is a stream)
        const bool stencil = doc_.resolve(x["ImageMask"]).n != 0;
        const std::pair<const void*, std::string> key{x.stream.get(), stencil ? hexColor(gs_.fill) : std::string()};
        auto it = imageUris_.find(key);
        if (it == imageUris_.end()) {
            std::string made;
            if (imageUriBytes_ < kMaxImageUriBytes)
                made = stencil && !doc_.resolve(x["SMask"]).is(PObj::Dict) ? stencilUri(x) : imageUri(x);
            if (made.size() > kMaxImageUriBytes - imageUriBytes_) made = std::string();  // (never drawn now: not kept, nor its memory)
            it = imageUris_.emplace(key, std::move(made)).first;
        }
        const std::string& uri = it->second;
        if (uri.empty() || uri.size() > kMaxImageUriBytes - imageUriBytes_) return;
        imageUriBytes_ += uri.size();
        // The image fills the unit square of its space, its first row at the top.
        const Matrix m = Matrix{1, 0, 0, -1, 0, 1}.then(gs_.ctm).then(page_);
        std::string e = "<image x=\"0\" y=\"0\" width=\"1\" height=\"1\" preserveAspectRatio=\"none\" transform=\"" + matrixAttr(m) + "\"";
        if (gs_.fillAlpha < 1) e += " opacity=\"" + num(gs_.fillAlpha) + "\"";
        e += " xlink:href=\"" + uri + "\"/>";
        put(e, gs_.clips, currentLayer());
    }
    int paletteComponents_ = 3;

    void op(const std::string& o, const std::vector<PObj>& ops, const PObj& resources, int depth) {
        auto n = [&](size_t i) { return nums(ops, i); };
        auto fmt2 = [&](double x, double y) { return num(x) + " " + num(y); };
        const size_t k = ops.size();
        // Paths.
        if (o == "m" && k >= 2) {
            path_ += "M" + fmt2(n(0), n(1)) + " ";
            cx_ = n(0), cy_ = n(1);
        } else if (o == "l" && k >= 2) {
            path_ += "L" + fmt2(n(0), n(1)) + " ";
            cx_ = n(0), cy_ = n(1);
        } else if (o == "c" && k >= 6) {
            path_ += "C" + fmt2(n(0), n(1)) + " " + fmt2(n(2), n(3)) + " " + fmt2(n(4), n(5)) + " ";
            cx_ = n(4), cy_ = n(5);
        } else if (o == "v" && k >= 4) {
            path_ += "C" + fmt2(cx_, cy_) + " " + fmt2(n(0), n(1)) + " " + fmt2(n(2), n(3)) + " ";
            cx_ = n(2), cy_ = n(3);
        } else if (o == "y" && k >= 4) {
            path_ += "C" + fmt2(n(0), n(1)) + " " + fmt2(n(2), n(3)) + " " + fmt2(n(2), n(3)) + " ";
            cx_ = n(2), cy_ = n(3);
        } else if (o == "h") {
            path_ += "Z ";
        } else if (o == "re" && k >= 4) {
            const double x = n(0), y = n(1), w = n(2), h = n(3);
            path_ += "M" + fmt2(x, y) + " L" + fmt2(x + w, y) + " L" + fmt2(x + w, y + h) + " L" + fmt2(x, y + h) + " Z ";
            cx_ = x, cy_ = y;
        } else if (o == "S") paint(false, true, false);
        else if (o == "s") {
            path_ += "Z ";
            paint(false, true, false);
        } else if (o == "f" || o == "F") paint(true, false, false);
        else if (o == "f*") paint(true, false, true);
        else if (o == "B") paint(true, true, false);
        else if (o == "B*") paint(true, true, true);
        else if (o == "b") {
            path_ += "Z ";
            paint(true, true, false);
        } else if (o == "b*") {
            path_ += "Z ";
            paint(true, true, true);
        } else if (o == "n") paint(false, false, false);
        else if (o == "W") pendingClip_ = 1;
        else if (o == "W*") pendingClip_ = 2;
        // Graphics state.
        else if (o == "q") saved_.push_back(gs_);
        else if (o == "Q") {
            if (!saved_.empty()) {
                if (gs_.clips != saved_.back().clips) flushText();
                gs_ = saved_.back();
                saved_.pop_back();
            }
        } else if (o == "cm" && k >= 6) {
            gs_.ctm = Matrix{n(0), n(1), n(2), n(3), n(4), n(5)}.then(gs_.ctm);
        } else if (o == "w" && k >= 1) gs_.lineWidth = n(0);
        else if (o == "J" && k >= 1) gs_.cap = int(n(0));
        else if (o == "j" && k >= 1) gs_.join = int(n(0));
        else if (o == "M" && k >= 1) gs_.miter = n(0);
        else if (o == "d" && k >= 2) {
            gs_.dash.clear();
            for (size_t i = 0; i < ops[0].size(); ++i) gs_.dash.push_back(doc_.resolve(ops[0].at(i)).n);
            gs_.dashPhase = n(1);
        } else if (o == "gs" && k >= 1) {
            const PObj g = doc_.get(doc_.get(resources, "ExtGState"), ops[0].s);
            if (g["ca"].is(PObj::Num)) gs_.fillAlpha = g["ca"].n;
            if (g["CA"].is(PObj::Num)) gs_.strokeAlpha = g["CA"].n;
            if (g["LW"].is(PObj::Num)) gs_.lineWidth = g["LW"].n;
            if (g["LC"].is(PObj::Num)) gs_.cap = int(g["LC"].n);
            if (g["LJ"].is(PObj::Num)) gs_.join = int(g["LJ"].n);
            if (g["ML"].is(PObj::Num)) gs_.miter = g["ML"].n;
            const PObj d = doc_.resolve(g["D"]);
            if (d.size() == 2) {
                gs_.dash.clear();
                for (size_t i = 0; i < d.at(0).size(); ++i) gs_.dash.push_back(doc_.resolve(d.at(0).at(i)).n);
                gs_.dashPhase = doc_.resolve(d.at(1)).n;
            }
        }
        // Colour.
        else if (o == "g" && k >= 1) gs_.fill = colorOf(ops), gs_.fillComponents = 1;
        else if (o == "G" && k >= 1) gs_.stroke = colorOf(ops), gs_.strokeComponents = 1;
        else if (o == "rg" && k >= 3) gs_.fill = colorOf(ops), gs_.fillComponents = 3;
        else if (o == "RG" && k >= 3) gs_.stroke = colorOf(ops), gs_.strokeComponents = 3;
        else if (o == "k" && k >= 4) gs_.fill = colorOf(ops), gs_.fillComponents = 4;
        else if (o == "K" && k >= 4) gs_.stroke = colorOf(ops), gs_.strokeComponents = 4;
        else if (o == "cs" && k >= 1) {
            gs_.fillComponents = componentsOf(ops[0], resources);
            gs_.fill = {};
        } else if (o == "CS" && k >= 1) {
            gs_.strokeComponents = componentsOf(ops[0], resources);
            gs_.stroke = {};
        } else if (o == "sc" || o == "scn") gs_.fill = fromSpace(ops, gs_.fillComponents);
        else if (o == "SC" || o == "SCN") gs_.stroke = fromSpace(ops, gs_.strokeComponents);
        // XObjects.
        else if (o == "Do" && k >= 1) {
            const PObj x = doc_.get(doc_.get(resources, "XObject"), ops[0].s);
            const std::string sub = doc_.resolve(x["Subtype"]).s;
            if (sub == "Image") image(x);
            else if (sub == "Form" && x.stream && ++forms_ <= kMaxForms && formBytes_ <= kMaxFormBytes) {
                const std::string body = doc_.decoded(x);
                formBytes_ += body.size();
                flushText();
                saved_.push_back(gs_);
                const PObj m = doc_.resolve(x["Matrix"]);
                if (m.size() == 6)
                    gs_.ctm = Matrix{doc_.resolve(m.at(0)).n, doc_.resolve(m.at(1)).n, doc_.resolve(m.at(2)).n,
                                     doc_.resolve(m.at(3)).n, doc_.resolve(m.at(4)).n, doc_.resolve(m.at(5)).n}.then(gs_.ctm);
                const PObj bbox = doc_.resolve(x["BBox"]);
                if (bbox.size() == 4) {
                    const double x0 = doc_.resolve(bbox.at(0)).n, y0 = doc_.resolve(bbox.at(1)).n, x1 = doc_.resolve(bbox.at(2)).n,
                                 y1 = doc_.resolve(bbox.at(3)).n;
                    path_ = "M" + fmt2(x0, y0) + " L" + fmt2(x1, y0) + " L" + fmt2(x1, y1) + " L" + fmt2(x0, y1) + " Z";
                    pendingClip_ = 1;
                    paint(false, false, false);
                }
                // A form with optional content of its own.
                const bool marked = x["OC"].is(PObj::Ref);
                if (marked) marked_.push_back(ocgOf(x["OC"]));
                const PObj res = doc_.resolve(x["Resources"]);
                const Matrix tm = tm_, tlm = tlm_;
                run(body, res.is(PObj::Dict) ? res : resources, depth + 1);
                tm_ = tm, tlm_ = tlm;
                if (marked && !marked_.empty()) marked_.pop_back();
                gs_ = saved_.back();
                saved_.pop_back();
            }
        }
        // Marked content: optional content groups.
        else if (o == "BDC" && k >= 2) {
            long ocg = -1;
            if (ops[0].s == "OC") {
                const PObj props = ops[1].is(PObj::Name) ? doc_.get(resources, "Properties")[ops[1].s] : ops[1];
                ocg = ocgOf(props);
            }
            if (ocg >= 0) flushText();
            marked_.push_back(ocg);
        } else if (o == "BMC") marked_.push_back(-1);
        else if (o == "EMC") {
            if (!marked_.empty()) {
                if (marked_.back() >= 0) flushText();
                marked_.pop_back();
            }
        }
        // Text.
        else if (o == "BT") {
            tm_ = tlm_ = Matrix{};
        } else if (o == "ET") {
            // (A run may go on into the next text object.)
        } else if (o == "Tc" && k >= 1) gs_.charSpace = n(0);
        else if (o == "Tw" && k >= 1) gs_.wordSpace = n(0);
        else if (o == "Tz" && k >= 1) gs_.hscale = n(0) / 100;
        else if (o == "TL" && k >= 1) gs_.leading = n(0);
        else if (o == "Ts" && k >= 1) gs_.rise = n(0);
        else if (o == "Tr" && k >= 1) gs_.render = int(n(0));
        else if (o == "Tf" && k >= 2) {
            gs_.font = fontOf(resources, ops[0].s);
            gs_.size = n(1);
        } else if (o == "Td" && k >= 2) {
            tlm_ = Matrix{1, 0, 0, 1, n(0), n(1)}.then(tlm_);
            tm_ = tlm_;
        } else if (o == "TD" && k >= 2) {
            gs_.leading = -n(1);
            tlm_ = Matrix{1, 0, 0, 1, n(0), n(1)}.then(tlm_);
            tm_ = tlm_;
        } else if (o == "Tm" && k >= 6) {
            tlm_ = tm_ = Matrix{n(0), n(1), n(2), n(3), n(4), n(5)};
        } else if (o == "T*") {
            tlm_ = Matrix{1, 0, 0, 1, 0, -gs_.leading}.then(tlm_);
            tm_ = tlm_;
        } else if (o == "Tj" && k >= 1) showText(ops[0].s);
        else if (o == "'" && k >= 1) {
            op("T*", {}, resources, depth);
            showText(ops[0].s);
        } else if (o == "\"" && k >= 3) {
            gs_.wordSpace = n(0), gs_.charSpace = n(1);
            op("T*", {}, resources, depth);
            showText(ops[2].s);
        } else if (o == "TJ" && k >= 1) {
            for (size_t i = 0; i < ops[0].size(); ++i) {
                const PObj& x = ops[0].at(i);
                if (x.is(PObj::Str)) showText(x.s);
                else if (x.is(PObj::Num)) {
                    const double move = -x.n / 1000 * gs_.size * gs_.hscale;
                    tm_ = Matrix{1, 0, 0, 1, move, 0}.then(tm_);
                    // (A gap of a quarter of the size or more is a space between words.)
                    if (run_.active && -x.n >= 250 && !run_.text.empty() && run_.text.back() != ' ') run_.text += ' ';
                    if (run_.active) Matrix{gs_.hscale, 0, 0, 1, 0, gs_.rise}.then(tm_).then(gs_.ctm).map(0, 0, run_.expectX, run_.expectY);
                }
            }
        }
    }

    long ocgOf(const PObj& ref) {
        if (!ref.is(PObj::Ref)) return -1;
        const PObj o = doc_.resolve(ref);
        if (o["Type"].s == "OCMD") {
            const PObj groups = doc_.resolve(o["OCGs"]);
            if (groups.is(PObj::Ref) || o["OCGs"].is(PObj::Ref)) return ocgOf(o["OCGs"].is(PObj::Ref) ? o["OCGs"] : PObj{});
            for (size_t i = 0; i < groups.size(); ++i)
                if (groups.at(i).is(PObj::Ref)) return groups.at(i).num;
            return -1;
        }
        if (!ocgNames.count(ref.num)) {
            const PObj name = doc_.resolve(o["Name"]);
            std::string text = name.s;
            // (A name in UTF-16, as its byte order mark says.)
            if (text.size() >= 2 && uint8_t(text[0]) == 0xfe && uint8_t(text[1]) == 0xff) {
                std::u16string u;
                for (size_t i = 2; i + 1 < text.size(); i += 2) u += char16_t((uint8_t(text[i]) << 8) | uint8_t(text[i + 1]));
                text = QString::fromStdU16String(u).toStdString();
            } else {
                std::u32string u;
                for (unsigned char c : text) u += winAnsi(c);
                text = QString::fromUcs4(u.data(), qsizetype(u.size())).toStdString();
            }
            ocgNames[ref.num] = text.empty() ? "Layer " + std::to_string(ocgNames.size() + 1) : text;
        }
        return ref.num;
    }
};

// The first page, with what it inherits (its resources, boxes and rotation) from the page tree above it.
bool firstPage(const Document& doc, const PObj& node, PObj& page, PObj& resources, PObj& box, int& rotate, int depth = 0) {
    if (depth > 32 || !node.is(PObj::Dict)) return false;
    if (node["Resources"].t != PObj::Null) resources = doc.resolve(node["Resources"]);
    if (node["MediaBox"].t != PObj::Null) box = doc.resolve(node["MediaBox"]);
    if (node["CropBox"].t != PObj::Null) box = doc.resolve(node["CropBox"]);
    if (node["Rotate"].is(PObj::Num)) rotate = int(node["Rotate"].n);
    const PObj kids = doc.resolve(node["Kids"]);
    if (doc.resolve(node["Type"]).s == "Page" || kids.size() == 0) {
        page = node;
        return node["Contents"].t != PObj::Null || doc.resolve(node["Type"]).s == "Page";
    }
    for (size_t i = 0; i < kids.size(); ++i)
        if (firstPage(doc, doc.resolve(kids.at(i)), page, resources, box, rotate, depth + 1)) return true;
    return false;
}

}  // namespace

// A page's content streams together (one stream is held to as much): all its drawing is limited far below it.
constexpr size_t kMaxContentBytes = size_t(512) << 20;

bool isPdfFile(const std::string& path) { return QFileInfo(QString::fromStdString(path)).suffix().toLower() == "pdf"; }

bool pdfToSvg(const std::string& file, std::string& svg, std::string* error) {
    QFile f(QString::fromStdString(file));
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = "Cannot open " + file;
        return false;
    }
    Document doc;
    doc.data = f.readAll().toStdString();
    if (doc.data.compare(0, 5, "%PDF-") != 0 && doc.data.find("%PDF-") > 1024) {
        if (error) *error = file + " is not a PDF file";
        return false;
    }
    if (!doc.load(error)) return false;
    PObj page, resources, box;
    int rotate = 0;
    if (!firstPage(doc, doc.get(doc.root, "Pages"), page, resources, box, rotate)) {
        if (error) *error = file + " has no pages";
        return false;
    }
    double x0 = 0, y0 = 0, x1 = 612, y1 = 792;
    if (box.size() == 4) {
        x0 = std::min(doc.resolve(box.at(0)).n, doc.resolve(box.at(2)).n), x1 = std::max(doc.resolve(box.at(0)).n, doc.resolve(box.at(2)).n);
        y0 = std::min(doc.resolve(box.at(1)).n, doc.resolve(box.at(3)).n), y1 = std::max(doc.resolve(box.at(1)).n, doc.resolve(box.at(3)).n);
    }
    rotate = ((rotate % 360) + 360) % 360;
    // The page to SVG's space (y down), turned as the page says.
    Matrix toSvg{1, 0, 0, -1, -x0, y1};
    double width = x1 - x0, height = y1 - y0;
    if (rotate == 90) toSvg = {0, 1, 1, 0, -y0, -x0}, std::swap(width, height);
    else if (rotate == 180) toSvg = {-1, 0, 0, 1, x1, -y0};
    else if (rotate == 270) toSvg = {0, -1, -1, 0, y1, x1}, std::swap(width, height);
    if (width <= 0 || height <= 0) {
        if (error) *error = file + " has an empty page";
        return false;
    }
    Painter painter(doc, toSvg);
    // The layers the file's default view has off.
    const PObj ocprops = doc.get(doc.root, "OCProperties");
    const PObj off = doc.get(doc.get(ocprops, "D"), "OFF");
    for (size_t i = 0; i < off.size(); ++i)
        if (off.at(i).is(PObj::Ref)) painter.hiddenOcgs.insert(off.at(i).num);
    std::string content;
    const PObj contents = doc.resolve(page["Contents"]);
    if (contents.stream) content = doc.decoded(contents);
    for (size_t i = 0; i < contents.size() && !doc.tooMuch() && content.size() < kMaxContentBytes; ++i)
        content += doc.decoded(doc.resolve(contents.at(i))) + "\n";
    if (!doc.tooMuch()) painter.run(content, resources);
    if (doc.tooMuch()) {
        if (error) *error = Document::tooMuchError();
        return false;
    }
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\" "
                      "xmlns:xlink=\"http://www.w3.org/1999/xlink\" xmlns:inkscape=\"http://www.inkscape.org/namespaces/inkscape\" width=\"" +
                      num(width) + "\" height=\"" + num(height) + "\" viewBox=\"0 0 " + num(width) + " " + num(height) + "\">\n";
    if (!painter.defs.empty()) out += "<defs>\n" + painter.defs + "</defs>\n";
    int n = 0;
    for (const Layer& l : painter.layers) {
        out += "<g id=\"layer" + std::to_string(++n) + "\" inkscape:groupmode=\"layer\" inkscape:label=\"" + xmlEscape(l.name) + "\"" +
               (l.hidden ? " style=\"display:none\"" : "") + ">\n" + l.body + "</g>\n";
    }
    out += "</svg>\n";
    svg = std::move(out);
    return true;
}

}  // namespace montage
