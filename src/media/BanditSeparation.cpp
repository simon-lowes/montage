#include "BanditSeparation.h"

#include <QFile>
#include <QFileInfo>
#include <QString>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <complex>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "audio/RoomResponse.h"

#ifdef MONTAGE_WITH_ONNXRUNTIME
#if __has_include(<onnxruntime_cxx_api.h>)
#include <onnxruntime_cxx_api.h>
#else
#include <onnxruntime/onnxruntime_cxx_api.h>
#endif
#include "OrtSupport.h"
#endif

// The network without its weights (src/media/bandit-v2-eng.onnx), compiled in by CMake.
extern const unsigned char kBanditEngGraph[];
extern const size_t kBanditEngGraphSize;

namespace montage {

namespace {

constexpr const char* kGraphFile = "bandit-v2-eng.onnx";  // (English's; another language's graph is bandit-v2-<code>.onnx)

struct Language {
    const char* code;
    const char* name;
    const char* sha256;
};
// The authors' models (Zenodo record 12701995, version 1), each checkpoint-<code>.ckpt of 446680129 bytes. The record
// gives each file's MD5, which matched these files as downloaded.
constexpr Language kLanguages[] = {
    {"eng", "English", "3d14c48399ddb42be6fca6c316adc1b7d67d0e648e4e937359811aa6fa8b8cd2"},
    {"multi", "Many languages", "abcfccf65446752a057f4a302c941479a54b7560ebf8d7bca039d2ea98e64cfc"},
    {"deu", "German", "87ab6c9ec9677ddb7d344a8e3f62f9741837407a679dc8a7c8c0c359dfd05a13"},
    {"fra", "French", "bd4f998a0ab53f0b2d9fefe020479d31f44acd4ff0ce9a8f5685322add2a09f6"},
    {"spa", "Spanish", "d45be34bde0a822249a048386b9e4fa6ca3b5b6097c076b4f13afb0e07f777e8"},
    {"cmn", "Mandarin Chinese", "76487231b14b56f072f16f5e9c4f7d0a3e353f89b8bd86e0bc808ec870a6b6ea"},
    {"fao", "Faroese", "46d460eb86b925354e0c5794fdfdc56bc6ec04c1bba20d23715987eb0aff3d63"},
};
constexpr int64_t kCheckpointBytes = 446680129;

const Language& languageOf(const std::string& code) {
    for (const Language& l : kLanguages)
        if (code == l.code) return l;
    return kLanguages[0];
}

std::string checkpointName(const std::string& code) { return "checkpoint-" + code + ".ckpt"; }

// ---- Protobuf, as far as an ONNX model's external data goes ----

bool readVarint(const std::string& s, size_t& i, uint64_t& v) {
    v = 0;
    for (int shift = 0; shift < 64 && i < s.size(); shift += 7) {
        const auto b = static_cast<unsigned char>(s[i++]);
        v |= uint64_t(b & 0x7F) << shift;
        if (!(b & 0x80)) return true;
    }
    return false;
}

void putVarint(std::string& out, uint64_t v) {
    while (v >= 0x80) {
        out += char((v & 0x7F) | 0x80);
        v >>= 7;
    }
    out += char(v);
}

// A message's fields copied as they are, except that each length-delimited field `number` is passed through `change`
// (which may rewrite it). False if the bytes are not a message.
bool rewriteFields(const std::string& in, std::string& out, uint64_t number, const std::function<bool(std::string&)>& change) {
    out.clear();
    size_t i = 0;
    while (i < in.size()) {
        const size_t begin = i;
        uint64_t key = 0;
        if (!readVarint(in, i, key)) return false;
        const uint64_t field = key >> 3;
        uint64_t n = 0;
        switch (key & 7) {
        case 0:
            if (!readVarint(in, i, n)) return false;
            break;
        case 1:
            i += 8;
            break;
        case 5:
            i += 4;
            break;
        case 2: {
            if (!readVarint(in, i, n) || n > in.size() - std::min(i, in.size())) return false;
            if (field == number) {
                std::string value = in.substr(i, size_t(n));
                if (!change(value)) return false;
                putVarint(out, key);
                putVarint(out, value.size());
                out += value;
                i += size_t(n);
                continue;
            }
            i += size_t(n);
            break;
        }
        default:
            return false;  // (groups, which ONNX does not use)
        }
        if (i > in.size()) return false;
        out.append(in, begin, i - begin);
    }
    return true;
}

}  // namespace

const std::vector<std::string>& dmeLanguages() {
    static const std::vector<std::string> codes = [] {
        std::vector<std::string> c;
        for (const Language& l : kLanguages) c.push_back(l.code);
        return c;
    }();
    return codes;
}

std::string dmeLanguageName(const std::string& language) {
    for (const Language& l : kLanguages)
        if (language == l.code) return l.name;
    return {};
}

const ModelPack& dmeModel(const std::string& language) {
    static const std::vector<ModelPack> packs = [] {
        std::vector<ModelPack> all;
        for (const Language& l : kLanguages) {
            ModelPack p;
            const std::string code = l.code;
            p.id = "bandit-v2-" + code;
            p.title = code == "eng" ? std::string("dialogue, music and effects model")
                                    : "dialogue, music and effects model (" + std::string(code == "multi" ? "many languages" : l.name) + ")";
            p.parentEnv = "MONTAGE_STEM_MODELS";
            p.urlEnv = "MONTAGE_DME_MODEL_URL";
            p.licence = "CC-BY-SA-4.0";
            p.files = {{checkpointName(code), "https://zenodo.org/records/12701995/files/" + checkpointName(code), l.sha256, kCheckpointBytes}};
            all.push_back(std::move(p));
        }
        return all;
    }();
    const Language& l = languageOf(language);
    return packs[size_t(&l - kLanguages)];
}

std::string onnxWithExternalData(const std::string& model, const std::string& location, int* changed) {
    int count = 0;
    // ModelProto.graph (7) > GraphProto.initializer (5) > TensorProto.external_data (13) > {key (1), value (2)}.
    auto entry = [&](std::string& e) {
        std::string keyName;
        std::string scratch;
        if (!rewriteFields(e, scratch, 1, [&](std::string& k) { keyName = k; return true; })) return false;
        if (keyName != "location") return true;
        ++count;
        std::string out;
        if (!rewriteFields(e, out, 2, [&](std::string& v) { v = location; return true; })) return false;
        e = out;
        return true;
    };
    auto tensor = [&](std::string& t) {
        std::string out;
        if (!rewriteFields(t, out, 13, entry)) return false;
        t = out;
        return true;
    };
    auto graph = [&](std::string& g) {
        std::string out;
        if (!rewriteFields(g, out, 5, tensor)) return false;
        g = out;
        return true;
    };
    std::string out;
    if (!rewriteFields(model, out, 7, graph)) out.clear();
    if (changed) *changed = out.empty() ? 0 : count;
    return out;
}

namespace {

// A ZIP's stored (uncompressed) entry: its data's [start, end) in the file, and its name.
struct StoredEntry {
    uint64_t start = 0, end = 0;
    std::string name;
    bool operator<(const StoredEntry& o) const { return start < o.start || (start == o.start && end < o.end); }
};

// A ZIP's stored (uncompressed) entries, in the order of their data in the file; false if the file is not a ZIP that
// can be read so. Only the directories and the local headers are read.
bool storedEntries(QFile& f, std::vector<StoredEntry>& out, std::string& why) {
    out.clear();
    const qint64 size = f.size();
    auto le = [](const uchar* p, int n) {
        uint64_t v = 0;
        for (int i = n - 1; i >= 0; --i) v = (v << 8) | p[i];
        return v;
    };
    auto readAt = [&](uint64_t at, qint64 n, QByteArray& b) {
        if (at > uint64_t(size) || n < 0 || qint64(uint64_t(size) - at) < n || !f.seek(qint64(at))) return false;
        b = f.read(n);
        return b.size() == n;
    };
    // The end of central directory record, within the last 64 KiB and 22 bytes (its comment at most 65535).
    const qint64 tail = std::min<qint64>(size, 65535 + 22);
    QByteArray end;
    if (tail < 22 || !readAt(uint64_t(size - tail), tail, end)) return why = "not a ZIP file", false;
    qint64 at = -1;
    for (qint64 i = end.size() - 22; i >= 0 && at < 0; --i)
        if (le(reinterpret_cast<const uchar*>(end.constData() + i), 4) == 0x06054b50) at = i;
    if (at < 0) return why = "no ZIP directory", false;
    const uchar* e = reinterpret_cast<const uchar*>(end.constData() + at);
    uint64_t count = le(e + 10, 2), dirSize = le(e + 12, 4), dirAt = le(e + 16, 4);
    if (count == 0xFFFF || dirSize == 0xFFFFFFFF || dirAt == 0xFFFFFFFF) {
        // (ZIP64: its locator just before, naming its own end record)
        QByteArray loc, rec;
        const uint64_t endAt = uint64_t(size - tail + at);
        if (endAt < 20 || !readAt(endAt - 20, 20, loc) || le(reinterpret_cast<const uchar*>(loc.constData()), 4) != 0x07064b50)
            return why = "no ZIP64 directory", false;
        if (!readAt(le(reinterpret_cast<const uchar*>(loc.constData()) + 8, 8), 56, rec) ||
            le(reinterpret_cast<const uchar*>(rec.constData()), 4) != 0x06064b50)
            return why = "no ZIP64 directory", false;
        const uchar* r = reinterpret_cast<const uchar*>(rec.constData());
        count = le(r + 32, 8), dirSize = le(r + 40, 8), dirAt = le(r + 48, 8);
    }
    if (dirSize > (uint64_t(1) << 28) || count > dirSize / 46) return why = "a ZIP directory out of bounds", false;
    QByteArray dir;
    if (!readAt(dirAt, qint64(dirSize), dir)) return why = "a ZIP directory out of bounds", false;
    const uchar* d = reinterpret_cast<const uchar*>(dir.constData());
    const size_t dirLen = size_t(dir.size());
    size_t i = 0;
    for (uint64_t k = 0; k < count; ++k) {
        if (i + 46 > dirLen || le(d + i, 4) != 0x02014b50) return why = "a damaged ZIP directory", false;
        const uint64_t method = le(d + i + 10, 2), nameLen = le(d + i + 28, 2), extraLen = le(d + i + 30, 2), commentLen = le(d + i + 32, 2);
        const std::string name(dir.constData() + i + 46, size_t(std::min<uint64_t>(nameLen, dirLen - i - 46)));
        uint64_t stored = le(d + i + 20, 4), plain = le(d + i + 24, 4), local = le(d + i + 42, 4);
        if (i + 46 + nameLen + extraLen + commentLen > dirLen) return why = "a damaged ZIP directory", false;
        // (ZIP64 sizes and place: in its extra field, those whose 32-bit field is all ones, in this order)
        for (size_t x = i + 46 + nameLen, xEnd = x + extraLen; x + 4 <= xEnd;) {
            const uint64_t id = le(d + x, 2), len = le(d + x + 2, 2);
            if (x + 4 + len > xEnd) break;
            if (id == 1) {
                size_t v = x + 4;
                for (uint64_t* field : {&plain, &stored, &local})
                    if (*field == 0xFFFFFFFF && v + 8 <= x + 4 + len) *field = le(d + v, 8), v += 8;
            }
            x += 4 + len;
        }
        i += 46 + nameLen + extraLen + commentLen;
        if (method != 0 || stored != plain) continue;
        QByteArray head;
        if (!readAt(local, 30, head) || le(reinterpret_cast<const uchar*>(head.constData()), 4) != 0x04034b50) return why = "a damaged ZIP entry", false;
        const uchar* h = reinterpret_cast<const uchar*>(head.constData());
        const uint64_t start = local + 30 + le(h + 26, 2) + le(h + 28, 2);
        if (start > uint64_t(size) || stored > uint64_t(size) - start) return why = "a ZIP entry out of bounds", false;
        out.push_back({start, start + stored, name});
    }
    std::sort(out.begin(), out.end());
    return true;
}

// A PyTorch checkpoint's index (its data.pkl) as far as finding its tensors needs: a pickle run on a stack of objects
// held in one list (so a crafted nesting costs no recursion), nothing in it called. Each tensor named in the state
// dictionary (the "state_dict" entry's where there is one, as a Lightning checkpoint has, else the whole) gives its
// storage's key, its first element there and the size of one element.
struct CheckpointTensor {
    std::string key;
    uint64_t offset = 0;
    int itemSize = 0;
};

bool checkpointTensors(const QByteArray& pickle, std::map<std::string, CheckpointTensor>& out, std::string& why) {
    out.clear();
    struct Object {
        enum Kind { None, Bool, Int, Float, Str, Bytes, Tuple, List, Dict, Set, Global, Call, Persistent } kind = None;
        int64_t i = 0;
        bool big = false;  // (an Int too wide for 64 bits)
        std::string s, module;  // Str or Bytes; a Global's name and module
        std::vector<size_t> items;  // a Tuple's, List's or Set's; a Call's callable and arguments; a Persistent's id
        std::vector<std::pair<size_t, size_t>> entries;  // a Dict's, or a Call's set on it (an OrderedDict)
    };
    constexpr size_t kMostObjects = size_t(1) << 20;  // (a checkpoint's index holds some ten thousand)
    std::vector<Object> objects;
    std::vector<size_t> stack, marks;
    std::unordered_map<uint64_t, size_t> memo;
    const auto* p = reinterpret_cast<const uchar*>(pickle.constData());
    const size_t n = size_t(pickle.size());
    size_t at = 0;
    bool ok = true;
    auto make = [&](Object o) {
        if (objects.size() >= kMostObjects) return ok = false, size_t(0);
        objects.push_back(std::move(o));
        return objects.size() - 1;
    };
    auto push = [&](Object o) {
        const size_t i = make(std::move(o));
        if (ok) stack.push_back(i);
    };
    auto take = [&](size_t count, uint64_t& v) {
        if (count > n - at) return ok = false;
        v = 0;
        for (size_t k = 0; k < count && k < 8; ++k) v |= uint64_t(p[at + k]) << (8 * k);
        at += count;
        return true;
    };
    auto bytes = [&](uint64_t count, std::string& s) {
        if (count > n - at) return ok = false;
        s.assign(reinterpret_cast<const char*>(p + at), size_t(count));
        at += size_t(count);
        return true;
    };
    auto line = [&](std::string& s) {
        const void* e = std::memchr(p + at, '\n', n - at);
        if (!e) return ok = false;
        const size_t len = size_t(static_cast<const uchar*>(e) - (p + at));
        s.assign(reinterpret_cast<const char*>(p + at), len);
        at += len + 1;
        return true;
    };
    auto pop = [&](size_t& v) {
        if (stack.empty() || (!marks.empty() && stack.size() <= marks.back())) return ok = false;
        v = stack.back();
        stack.pop_back();
        return true;
    };
    auto popMark = [&](std::vector<size_t>& items) {
        if (marks.empty() || marks.back() > stack.size()) return ok = false;
        items.assign(stack.begin() + std::ptrdiff_t(marks.back()), stack.end());
        stack.resize(marks.back());
        marks.pop_back();
        return true;
    };
    auto integer = [&](int64_t v) {
        Object o;
        o.kind = Object::Int, o.i = v;
        push(std::move(o));
    };
    auto text = [&](Object::Kind kind, std::string s) {
        Object o;
        o.kind = kind, o.s = std::move(s);
        push(std::move(o));
    };
    auto sequence = [&](Object::Kind kind, std::vector<size_t> items) {
        Object o;
        o.kind = kind, o.items = std::move(items);
        push(std::move(o));
    };
    auto setItems = [&](const std::vector<size_t>& kv) {
        size_t target;
        if (kv.size() % 2 || !pop(target)) return ok = false;
        stack.push_back(target);
        if (objects[target].kind != Object::Dict && objects[target].kind != Object::Call) return ok = false;
        for (size_t k = 0; k < kv.size(); k += 2) objects[target].entries.push_back({kv[k], kv[k + 1]});
        return true;
    };
    auto addItems = [&](const std::vector<size_t>& items) {
        size_t target;
        if (!pop(target)) return ok = false;
        stack.push_back(target);
        const auto kind = objects[target].kind;
        if (kind != Object::List && kind != Object::Set && kind != Object::Call) return ok = false;
        objects[target].items.insert(objects[target].items.end(), items.begin(), items.end());
        return true;
    };
    auto call = [&](size_t callable, size_t args) {
        Object o;
        o.kind = Object::Call, o.items = {callable, args};
        push(std::move(o));
    };
    auto put = [&](uint64_t index) {
        if (stack.empty()) return ok = false;
        memo[index] = stack.back();
        return true;
    };
    auto get = [&](uint64_t index) {
        const auto it = memo.find(index);
        if (it == memo.end()) return ok = false;
        stack.push_back(it->second);
        return true;
    };
    bool stopped = false;
    while (ok && !stopped) {
        if (at >= n || stack.size() > kMostObjects || marks.size() > kMostObjects || memo.size() > kMostObjects) {
            ok = false;
            break;
        }
        const uchar op = p[at++];
        uint64_t v = 0;
        std::string s;
        std::vector<size_t> items;
        size_t a = 0, b = 0;
        switch (op) {
        case 0x80: take(1, v); break;  // PROTO
        case 0x95: take(8, v); break;  // FRAME
        case '.': stopped = true; break;  // STOP
        case '(': marks.push_back(stack.size()); break;  // MARK
        case '0': pop(a); break;  // POP
        case '1': popMark(items); break;  // POP_MARK
        case '2': if (stack.empty()) ok = false; else stack.push_back(stack.back()); break;  // DUP
        case 'N': push({}); break;  // NONE
        case 0x88: case 0x89: integer(op == 0x88); if (ok) objects.back().kind = Object::Bool; break;  // NEWTRUE, NEWFALSE
        case 'J': if (take(4, v)) integer(int32_t(uint32_t(v))); break;  // BININT
        case 'K': if (take(1, v)) integer(int64_t(v)); break;  // BININT1
        case 'M': if (take(2, v)) integer(int64_t(v)); break;  // BININT2
        case 0x8a: case 0x8b: {  // LONG1, LONG4: little-endian two's complement
            uint64_t len = 0;
            if (!take(op == 0x8a ? 1 : 4, len) || len > n - at) {
                ok = false;
                break;
            }
            int64_t value = 0;
            bool big = len > 8;
            if (!big && len) {
                uint64_t u = 0;
                for (size_t k = 0; k < len; ++k) u |= uint64_t(p[at + k]) << (8 * k);
                if (len < 8 && (p[at + len - 1] & 0x80)) u |= ~uint64_t(0) << (8 * len);
                value = int64_t(u);
            }
            at += size_t(len);
            integer(value);
            if (ok) objects.back().big = big;
            break;
        }
        case 'I': case 'L': {  // INT, LONG (text)
            if (!line(s)) break;
            if (s == "01" || s == "00") {
                integer(s == "01");
                if (ok) objects.back().kind = Object::Bool;
                break;
            }
            if (!s.empty() && s.back() == 'L') s.pop_back();
            bool good = false;
            const qlonglong value = QByteArray::fromStdString(s).toLongLong(&good);
            integer(good ? value : 0);
            if (ok) objects.back().big = !good;
            break;
        }
        case 'F': if (line(s)) push({Object::Float}); break;  // FLOAT (text)
        case 'G': if (take(8, v)) push({Object::Float}); break;  // BINFLOAT
        case 'S': if (line(s)) text(Object::Bytes, s); break;  // STRING (text, quoted)
        case 'V': if (line(s)) text(Object::Str, s); break;  // UNICODE (text, raw-unicode-escape)
        case 'T': if (take(4, v) && bytes(v, s)) text(Object::Bytes, s); break;  // BINSTRING
        case 'U': if (take(1, v) && bytes(v, s)) text(Object::Bytes, s); break;  // SHORT_BINSTRING
        case 'B': if (take(4, v) && bytes(v, s)) text(Object::Bytes, s); break;  // BINBYTES
        case 'C': if (take(1, v) && bytes(v, s)) text(Object::Bytes, s); break;  // SHORT_BINBYTES
        case 0x8e: case 0x96: if (take(8, v) && bytes(v, s)) text(Object::Bytes, s); break;  // BINBYTES8, BYTEARRAY8
        case 'X': if (take(4, v) && bytes(v, s)) text(Object::Str, s); break;  // BINUNICODE
        case 0x8c: if (take(1, v) && bytes(v, s)) text(Object::Str, s); break;  // SHORT_BINUNICODE
        case 0x8d: if (take(8, v) && bytes(v, s)) text(Object::Str, s); break;  // BINUNICODE8
        case ']': sequence(Object::List, {}); break;  // EMPTY_LIST
        case ')': sequence(Object::Tuple, {}); break;  // EMPTY_TUPLE
        case '}': push({Object::Dict}); break;  // EMPTY_DICT
        case 0x8f: sequence(Object::Set, {}); break;  // EMPTY_SET
        case 'l': if (popMark(items)) sequence(Object::List, items); break;  // LIST
        case 't': if (popMark(items)) sequence(Object::Tuple, items); break;  // TUPLE
        case 0x91: if (popMark(items)) sequence(Object::Set, items); break;  // FROZENSET
        case 0x85: case 0x86: case 0x87: {  // TUPLE1, TUPLE2, TUPLE3
            items.resize(size_t(op - 0x84));
            for (size_t k = items.size(); k-- > 0 && ok;) pop(items[k]);
            if (ok) sequence(Object::Tuple, items);
            break;
        }
        case 'd': {  // DICT
            if (!popMark(items) || items.size() % 2) {
                ok = false;
                break;
            }
            push({Object::Dict});
            for (size_t k = 0; ok && k < items.size(); k += 2) objects.back().entries.push_back({items[k], items[k + 1]});
            break;
        }
        case 'a': if (pop(a)) addItems({a}); break;  // APPEND
        case 'e': case 0x90: if (popMark(items)) addItems(items); break;  // APPENDS, ADDITEMS
        case 's': if (pop(b) && pop(a)) setItems({a, b}); break;  // SETITEM
        case 'u': if (popMark(items)) setItems(items); break;  // SETITEMS
        case 'c': {  // GLOBAL: module and name, a line each
            Object o;
            o.kind = Object::Global;
            if (line(o.module) && line(o.s)) push(std::move(o));
            break;
        }
        case 0x93: {  // STACK_GLOBAL
            if (!pop(b) || !pop(a) || objects[a].kind != Object::Str || objects[b].kind != Object::Str) {
                ok = false;
                break;
            }
            Object o;
            o.kind = Object::Global, o.module = objects[a].s, o.s = objects[b].s;
            push(std::move(o));
            break;
        }
        case 'R': case 0x81: if (pop(b) && pop(a)) call(a, b); break;  // REDUCE, NEWOBJ (class, arguments)
        case 0x92: if (pop(b) && pop(b) && pop(a)) call(a, b); break;  // NEWOBJ_EX (class, arguments, keywords)
        case 'b': pop(a); if (ok && stack.empty()) ok = false; break;  // BUILD: the state, not followed
        case 'i': {  // INST: module and name, then the arguments since the mark
            Object g;
            g.kind = Object::Global;
            if (!line(g.module) || !line(g.s) || !popMark(items)) break;
            const size_t callable = make(std::move(g));
            Object args;
            args.kind = Object::Tuple, args.items = items;
            const size_t arguments = make(std::move(args));
            if (ok) call(callable, arguments);
            break;
        }
        case 'o': {  // OBJ: the class and its arguments since the mark
            if (!popMark(items) || items.empty()) {
                ok = false;
                break;
            }
            Object args;
            args.kind = Object::Tuple, args.items.assign(items.begin() + 1, items.end());
            const size_t arguments = make(std::move(args));
            if (ok) call(items[0], arguments);
            break;
        }
        case 'P': {  // PERSID (text)
            if (!line(s)) break;
            Object id;
            id.kind = Object::Str, id.s = s;
            const size_t i = make(std::move(id));
            Object o;
            o.kind = Object::Persistent, o.items = {i};
            if (ok) push(std::move(o));
            break;
        }
        case 'Q': {  // BINPERSID
            if (!pop(a)) break;
            Object o;
            o.kind = Object::Persistent, o.items = {a};
            push(std::move(o));
            break;
        }
        case 'p': if (line(s)) put(uint64_t(QByteArray::fromStdString(s).toULongLong())); break;  // PUT
        case 'q': if (take(1, v)) put(v); break;  // BINPUT
        case 'r': if (take(4, v)) put(v); break;  // LONG_BINPUT
        case 0x94: put(memo.size()); break;  // MEMOIZE
        case 'g': if (line(s)) get(uint64_t(QByteArray::fromStdString(s).toULongLong())); break;  // GET
        case 'h': if (take(1, v)) get(v); break;  // BINGET
        case 'j': if (take(4, v)) get(v); break;  // LONG_BINGET
        default: ok = false;  // (extension codes, out-of-band buffers: not in a checkpoint)
        }
    }
    if (!ok || stack.empty()) return why = "its index of tensors cannot be read", false;
    // The state dictionary: the "state_dict" entry's (a Lightning checkpoint), or the whole (a module's own).
    auto isStr = [&](size_t i, const char* t) { return objects[i].kind == Object::Str && objects[i].s == t; };
    size_t top = stack.back();
    for (const auto& [k, value] : objects[top].entries)
        if (isStr(k, "state_dict")) top = value;
    auto isGlobal = [&](size_t i, const char* module, const char* name) {
        return objects[i].kind == Object::Global && objects[i].module == module && objects[i].s == name;
    };
    static const std::map<std::string, int> kItemSize = {
        {"FloatStorage", 4}, {"DoubleStorage", 8}, {"HalfStorage", 2}, {"BFloat16Storage", 2}, {"LongStorage", 8},
        {"IntStorage", 4}, {"ShortStorage", 2}, {"CharStorage", 1}, {"ByteStorage", 1}, {"BoolStorage", 1},
        {"ComplexFloatStorage", 8}, {"ComplexDoubleStorage", 16}};
    for (const auto& [k, value] : objects[top].entries) {
        if (objects[k].kind != Object::Str) continue;
        size_t t = value;
        // (a parameter: the tensor it wraps)
        if (objects[t].kind == Object::Call && objects[t].items.size() >= 2 &&
            (isGlobal(objects[t].items[0], "torch._utils", "_rebuild_parameter") ||
             isGlobal(objects[t].items[0], "torch._utils", "_rebuild_parameter_with_state"))) {
            const Object& args = objects[objects[t].items[1]];
            if (args.kind != Object::Tuple || args.items.empty()) continue;
            t = args.items[0];
        }
        // _rebuild_tensor_v2(storage, storage_offset, size, stride, ...), its storage the persistent id
        // ("storage", storage type, key, location, number of elements).
        if (objects[t].kind != Object::Call || objects[t].items.size() < 2 ||
            !(isGlobal(objects[t].items[0], "torch._utils", "_rebuild_tensor_v2") ||
              isGlobal(objects[t].items[0], "torch._utils", "_rebuild_tensor")))
            continue;
        const Object& args = objects[objects[t].items[1]];
        if (args.kind != Object::Tuple || args.items.size() < 2 || objects[args.items[0]].kind != Object::Persistent ||
            objects[args.items[1]].kind != Object::Int || objects[args.items[1]].big || objects[args.items[1]].i < 0)
            continue;
        const Object& id = objects[objects[args.items[0]].items[0]];
        if (id.kind != Object::Tuple || id.items.size() < 3 || !isStr(id.items[0], "storage") ||
            objects[id.items[1]].kind != Object::Global || objects[id.items[2]].kind != Object::Str)
            continue;
        const auto size = kItemSize.find(objects[id.items[1]].s);
        if (size == kItemSize.end()) continue;
        out[objects[k].s] = {objects[id.items[2]].s, uint64_t(objects[args.items[1]].i), size->second};
    }
    return true;
}

}  // namespace

bool checkpointFitsGraph(const std::string& model, const std::string& checkpoint, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    // Every external tensor's name, offset and length (ModelProto.graph > GraphProto.initializer > TensorProto: its
    // name and external_data).
    struct Weight {
        std::string name;
        uint64_t offset = 0, length = 0;
    };
    std::vector<Weight> tensors;
    auto entry = [&](std::string& e, std::map<std::string, std::string>& kv) {
        std::string key, value, scratch;
        if (!rewriteFields(e, scratch, 1, [&](std::string& k) { key = k; return true; })) return false;
        if (!rewriteFields(e, scratch, 2, [&](std::string& v) { value = v; return true; })) return false;
        kv[key] = value;
        return true;
    };
    auto tensor = [&](std::string& t) {
        std::map<std::string, std::string> kv;
        std::string scratch, name;
        if (!rewriteFields(t, scratch, 13, [&](std::string& e) { return entry(e, kv); })) return false;
        if (kv.empty()) return true;
        if (!rewriteFields(t, scratch, 8, [&](std::string& v) { name = v; return true; })) return false;
        bool okOffset = false, okLength = false;
        const uint64_t offset = QString::fromStdString(kv["offset"]).toULongLong(&okOffset);
        const uint64_t length = QString::fromStdString(kv["length"]).toULongLong(&okLength);
        if (!okOffset || !okLength) return false;
        tensors.push_back({name, offset, length});
        return true;
    };
    auto graph = [&](std::string& g) {
        std::string scratch;
        return rewriteFields(g, scratch, 5, tensor);
    };
    std::string scratch;
    if (!rewriteFields(model, scratch, 7, graph) || tensors.empty()) return fail("The separation model's graph cannot be read");
    QFile f(QString::fromStdString(checkpoint));
    if (!f.open(QIODevice::ReadOnly)) return fail("Cannot read " + checkpoint);
    std::vector<StoredEntry> entries;
    std::string why;
    if (!storedEntries(f, entries, why)) return fail("The separation model's checkpoint is not as expected: " + why);
    // Its index (data.pkl, stored as PyTorch writes it): which stored entry holds each named tensor, and where in it.
    const auto pkl = std::find_if(entries.begin(), entries.end(), [](const StoredEntry& e) {
        return e.name == "data.pkl" || (e.name.size() > 9 && e.name.compare(e.name.size() - 9, 9, "/data.pkl") == 0);
    });
    constexpr uint64_t kMostIndex = uint64_t(1) << 26;
    QByteArray index;
    if (pkl == entries.end() || pkl->end - pkl->start > kMostIndex || !f.seek(qint64(pkl->start)) ||
        (index = f.read(qint64(pkl->end - pkl->start))).size() != qint64(pkl->end - pkl->start))
        return fail("The separation model's checkpoint is not as expected: it has no index of tensors that can be read");
    const std::string prefix = pkl->name.substr(0, pkl->name.size() - 8) + "data/";
    std::map<std::string, CheckpointTensor> named;
    if (!checkpointTensors(index, named, why)) return fail("The separation model's checkpoint is not as expected: " + why);
    std::map<std::string, const StoredEntry*> byName;
    for (const StoredEntry& e : entries) byName[e.name] = &e;
    // Each tensor's bytes where the checkpoint keeps that tensor: the start of its storage's entry and its first
    // element there. (Inside some entry is not enough: same-sized tensors swapped between storages would be read as
    // each other.)
    size_t misplaced = 0;
    for (const Weight& w : tensors) {
        const auto t = named.find(w.name);
        const auto e = t == named.end() ? byName.end() : byName.find(prefix + t->second.key);
        bool there = e != byName.end() && t->second.offset <= (e->second->end - e->second->start) / uint64_t(t->second.itemSize);
        if (there) {
            const uint64_t start = e->second->start + t->second.offset * uint64_t(t->second.itemSize);
            there = w.offset == start && w.length <= e->second->end - start;
        }
        if (!there) ++misplaced;
    }
    if (misplaced)
        return fail("The separation model's checkpoint " + QFileInfo(QString::fromStdString(checkpoint)).fileName().toStdString() +
                    " is laid out differently from the network Montage brings for it (" + std::to_string(misplaced) + " of " +
                    std::to_string(tensors.size()) + " weights would be read from the wrong place), so it is not used");
    return true;
}

#ifndef MONTAGE_WITH_ONNXRUNTIME

struct BanditSplitter::Impl {};
BanditSplitter::BanditSplitter() = default;
BanditSplitter::~BanditSplitter() = default;
std::unique_ptr<BanditSplitter> BanditSplitter::create(StemSplitter::Output, std::string* error, const std::string&) {
    if (error) *error = "This build of Montage has no ONNX Runtime";
    return nullptr;
}
bool BanditSplitter::push(const float*, size_t, std::string*) { return false; }
bool BanditSplitter::finish(std::string*) { return false; }
std::unique_ptr<BanditSplitter> BanditSplitter::createWithMasks(StemSplitter::Output, Masks) { return nullptr; }
int64_t BanditSplitter::done() const { return 0; }
void BanditSplitter::setCancel(const std::atomic<bool>*) {}

#else

namespace {

// The chunks: the authors' 8 s, but every 6 s rather than every 1 s (a sixth of their work: the network is heavy),
// crossfaded over the 2 s they share, the first chunk from the start and the last to the end at full weight. The
// spectrogram inside each is torchaudio's (centred with reflection, normalised).
constexpr int kChunk = 8 * kDmeRate, kHop = 6 * kDmeRate, kFade = kChunk - kHop;
constexpr int kN = 2048, kStep = 512, kBins = kN / 2 + 1, kFrames = kChunk / kStep + 1, kStems = 3;

struct Model {
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "montage-dme"};
    std::unique_ptr<OrtModel> session;
};

// The graph beside the checkpoint it names (rewritten when this Montage brings a different one).
bool writeGraph(const std::string& language, std::string& graphPath, std::string* error) {
    const ModelPack& pack = dmeModel(language);
    const QString dir = QString::fromStdString(pack.directory());
    const QByteArray english = QByteArray::fromRawData(reinterpret_cast<const char*>(kBanditEngGraph), qsizetype(kBanditEngGraphSize));
    QByteArray want = english;
    QString name = kGraphFile;
    if (pack.files[0].name != checkpointName("eng")) {
        const std::string renamed = onnxWithExternalData(english.toStdString(), pack.files[0].name);
        if (renamed.empty()) {
            if (error) *error = "The separation model's graph cannot be read";
            return false;
        }
        want = QByteArray::fromStdString(renamed);
        name = QString::fromStdString(pack.id) + QStringLiteral(".onnx");
    }
    // (the checkpoint's tensors where the graph reads them: the English graph serves every language's)
    if (!checkpointFitsGraph(want.toStdString(), (dir + '/' + QString::fromStdString(pack.files[0].name)).toStdString(), error)) return false;
    graphPath = (dir + '/' + name).toStdString();
    QFile graph(QString::fromStdString(graphPath));
    if (graph.open(QIODevice::ReadOnly) && graph.readAll() == want) return true;
    graph.close();
    if (graph.open(QIODevice::WriteOnly | QIODevice::Truncate) && graph.write(want) == want.size()) return true;
    if (error) *error = "Cannot write the separation model into " + dir.toStdString();
    return false;
}

std::shared_ptr<Model> loadModel(const std::string& language, std::string* error) {
    static std::mutex m;
    // The last language's model, kept for the session (never torn down); a separation holds its own.
    static auto* cached = new std::pair<std::string, std::shared_ptr<Model>>;
    std::lock_guard lock(m);
    const ModelPack& pack = dmeModel(language);
    if (cached->first == pack.id && keptReady(cached->second, [](auto& k) { return std::vector{k.session.get()}; })) return cached->second;
    if (!ortUsable(error)) return nullptr;
    if (!pack.installed()) {
        if (error) *error = "The " + pack.title + " is not downloaded";
        return nullptr;
    }
    if (!modelPackChecked(pack, error)) return nullptr;
    std::string graph;
    if (!writeGraph(language, graph, error)) return nullptr;
    try {
        cached->second.reset();  // (the one before is let go first: each holds its weights)
        auto model = std::make_shared<Model>();
        Ort::SessionOptions so;
        so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        so.SetIntraOpNumThreads(int(std::max(1u, std::thread::hardware_concurrency())));
#ifdef _WIN32
        const std::wstring path = QString::fromStdString(graph).toStdWString();
#else
        const std::string& path = graph;
#endif
        model->session = openModel(model->env, path.c_str(), so);
        *cached = {pack.id, model};
        return model;
    } catch (const Ort::Exception& e) {
        if (error) *error = std::string("The separation model could not be loaded: ") + e.what();
        return nullptr;
    }
}

}  // namespace

struct BanditSplitter::Impl {
    std::shared_ptr<Model> model;
    Masks masker;  // (instead of the model)
    StemSplitter::Output write;
    std::vector<float> window, fadeIn, envelope;
    float norm = 1;          // the spectrogram's normalisation (the window's energy, square-rooted)
    std::vector<float> in;   // interleaved stereo from inBase
    int64_t inBase = 0;
    int64_t received = 0;
    int64_t chunk = 0;       // the next chunk to separate
    std::vector<std::vector<float>> out;  // each stem, interleaved stereo from outBase
    int64_t outBase = 0;
    int64_t emitted = 0;
    bool stopped = false;
    const std::atomic<bool>* cancel = nullptr;

    // `last`: no chunk follows, so this one is heard at full weight to its end.
    bool separateChunk(bool last, std::string* error);
    bool handOut(int64_t upTo);
};

BanditSplitter::BanditSplitter() : d_(std::make_unique<Impl>()) {}
BanditSplitter::~BanditSplitter() = default;

std::unique_ptr<BanditSplitter> BanditSplitter::create(StemSplitter::Output write, std::string* error, const std::string& language) {
    auto model = loadModel(language, error);
    if (!model) return nullptr;
    auto s = createWithMasks(std::move(write), {});
    s->d_->model = model;
    return s;
}

std::unique_ptr<BanditSplitter> BanditSplitter::createWithMasks(StemSplitter::Output write, Masks masks) {
    std::unique_ptr<BanditSplitter> s(new BanditSplitter());
    Impl& d = *s->d_;
    d.masker = std::move(masks);
    d.write = std::move(write);
    // Periodic Hann windows, as torch.hann_window makes them.
    d.window.resize(kN);
    double energy = 0;
    for (int i = 0; i < kN; ++i) {
        d.window[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * M_PI * i / kN));
        energy += double(d.window[size_t(i)]) * d.window[size_t(i)];
    }
    d.norm = float(std::sqrt(energy));
    d.fadeIn.resize(kFade);  // (and the fade out its complement: they add up to one)
    for (int i = 0; i < kFade; ++i) d.fadeIn[size_t(i)] = float(std::pow(std::sin(M_PI / 2 * (i + 0.5) / kFade), 2));
    // What the windows' squares add up to over the centred frames (torch.istft divides by it).
    d.envelope.assign(size_t(kChunk + kN), 0.0f);
    for (int f = 0; f < kFrames; ++f)
        for (int i = 0; i < kN; ++i) d.envelope[size_t(f * kStep + i)] += d.window[size_t(i)] * d.window[size_t(i)];
    d.out.assign(kStems, {});
    return s;
}

int64_t BanditSplitter::done() const { return d_->emitted; }
void BanditSplitter::setCancel(const std::atomic<bool>* cancel) { d_->cancel = cancel; }

bool BanditSplitter::Impl::handOut(int64_t upTo) {
    if (upTo <= emitted) return true;
    std::vector<std::vector<float>> blocks(kStems);
    const size_t from = size_t(emitted - outBase) * 2, to = size_t(upTo - outBase) * 2;
    for (int k = 0; k < kStems; ++k) {
        std::vector<float>& o = out[size_t(k)];
        if (o.size() < to) o.resize(to, 0.0f);
        blocks[size_t(k)].assign(o.begin() + std::ptrdiff_t(from), o.begin() + std::ptrdiff_t(to));
        o.erase(o.begin(), o.begin() + std::ptrdiff_t(to));
    }
    outBase = upTo;
    emitted = upTo;
    if (!write(blocks)) stopped = true;
    return !stopped;
}

bool BanditSplitter::Impl::separateChunk(bool last, std::string* error) {
    // Chunk c starts at c kHop, except that the last one ends where the input does (the network hears trailing
    // silence as nothing at all), and input shorter than a chunk is looped to fill one (played backwards as well, speech
    // can come out as effects).
    const int64_t from = chunk * kHop;
    const int64_t start = last ? std::max<int64_t>(0, std::min<int64_t>(from, received - kChunk)) : from;
    auto sample = [&](int64_t i, int c) {  // the chunk's i-th sample
        int64_t p = start + i;
        if (p >= received) p %= received;
        const size_t idx = size_t(p - inBase) * 2 + size_t(c);
        return idx < in.size() ? in[idx] : 0.0f;
    };
    // A chunk whose channels are the same (a mono recording) is separated once.
    bool same = true;
    for (int i = 0; i < kChunk && same; ++i) same = sample(i, 0) == sample(i, 1);
    const int channels = same ? 1 : 2;
    // Each channel's spectrogram [channels, T, F, 2], from the chunk reflected at its ends by half a frame.
    std::vector<float> spec(size_t(channels) * kFrames * kBins * 2);
    std::vector<std::complex<float>> buf(kN);
    std::vector<float> x(size_t(kChunk) + kN);
    for (int c = 0; c < channels; ++c) {
        for (int i = 0; i < kChunk + kN; ++i) {
            int j = i - kN / 2;
            if (j < 0) j = -j;
            if (j >= kChunk) j = 2 * (kChunk - 1) - j;
            x[size_t(i)] = sample(j, c);
        }
        for (int f = 0; f < kFrames; ++f) {
            for (int i = 0; i < kN; ++i) buf[size_t(i)] = x[size_t(f * kStep + i)] * window[size_t(i)];
            fftInPlace(buf, false);
            float* dst = &spec[(size_t(c) * kFrames + size_t(f)) * kBins * 2];
            for (int b = 0; b < kBins; ++b) dst[b * 2] = buf[size_t(b)].real() / norm, dst[b * 2 + 1] = buf[size_t(b)].imag() / norm;
        }
    }
    // The masks [2, S, T, F, 2].
    const size_t want = size_t(channels) * kStems * kFrames * kBins * 2;
    std::vector<float> masks;
    if (masker) {
        masks.assign(want, 0.0f);
        masker(channels, spec.data(), masks.data());
    } else try {
        Ort::MemoryInfo cpu = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const int64_t shape[4] = {channels, kFrames, kBins, 2};
        Ort::Value input = Ort::Value::CreateTensor<float>(cpu, spec.data(), spec.size(), shape, 4);
        const char* inName = "spectrogram";
        const char* outName = "masks";
        // A chunk takes seconds: a cancel stops it partway (ONNX Runtime ends the run with an error).
        Ort::RunOptions options;
        std::mutex guard;
        std::condition_variable wake;
        bool ran = false;
        std::thread watch;
        if (cancel)
            watch = std::thread([&] {
                std::unique_lock lock(guard);
                while (!ran && !cancel->load()) wake.wait_for(lock, std::chrono::milliseconds(50));
                if (!ran) options.SetTerminate();
            });
        auto finished = [&] {
            if (!watch.joinable()) return;
            {
                std::lock_guard lock(guard);
                ran = true;
            }
            wake.notify_one();
            watch.join();
        };
        std::vector<Ort::Value> result;
        try {
            result = model->session->Run(options, &inName, &input, 1, &outName, 1);
        } catch (...) {
            finished();
            if (cancel && cancel->load()) {
                if (error) *error = "Cancelled";
                return false;
            }
            throw;
        }
        finished();
        if (result.empty() || result[0].GetTensorTypeAndShapeInfo().GetElementCount() != want) {
            if (error) *error = "The separation model gave masks of the wrong size";
            return false;
        }
        const float* m = result[0].GetTensorData<float>();
        masks.assign(m, m + want);
    } catch (const Ort::Exception& e) {
        if (error) *error = std::string("The separation failed: ") + e.what();
        return false;
    }
    // Each stem: the masked spectrogram turned back into the chunk's sound, crossfaded with the chunks either side:
    // faded in over the kFade from `from` (before which the chunk before is heard alone), faded out over the kFade
    // where the next chunk begins.
    std::vector<float> y(size_t(kChunk) + kN);
    auto weight = [&](int64_t p) {
        if (chunk > 0 && p < from + kFade) return p < from ? 0.0f : fadeIn[size_t(p - from)];
        if (!last && p >= from + kHop) return 1.0f - fadeIn[size_t(p - from - kHop)];
        return 1.0f;
    };
    const int64_t first = std::max(start, outBase);  // (what comes before is out already, the chunk before's alone)
    const int64_t end = std::min<int64_t>(start + kChunk, received);
    for (int k = 0; k < kStems; ++k) {
        std::vector<float>& o = out[size_t(k)];
        const size_t need = size_t(end - outBase) * 2;
        if (o.size() < need) o.resize(need, 0.0f);
        for (int c = 0; c < channels; ++c) {
            std::fill(y.begin(), y.end(), 0.0f);
            for (int f = 0; f < kFrames; ++f) {
                const float* s = &spec[(size_t(c) * kFrames + size_t(f)) * kBins * 2];
                const float* m = &masks[(((size_t(c) * kStems + size_t(k)) * kFrames) + size_t(f)) * kBins * 2];
                for (int b = 0; b < kBins; ++b) {
                    const std::complex<float> v = std::complex<float>(s[b * 2], s[b * 2 + 1]) * std::complex<float>(m[b * 2], m[b * 2 + 1]) * norm;
                    buf[size_t(b)] = v;
                    if (b > 0 && b < kN / 2) buf[size_t(kN - b)] = std::conj(v);
                }
                buf[0] = buf[0].real(), buf[kN / 2] = buf[kN / 2].real();  // (a real signal's)
                fftInPlace(buf, true);
                for (int i = 0; i < kN; ++i) y[size_t(f * kStep + i)] += buf[size_t(i)].real() / kN * window[size_t(i)];
            }
            for (int64_t p = first; p < end; ++p) {
                const size_t at = size_t(p - start + kN / 2);
                const float v = y[at] / envelope[at] * weight(p);
                float* dst = &o[size_t(p - outBase) * 2];
                if (same) dst[0] += v, dst[1] += v;
                else dst[c] += v;
            }
        }
    }
    ++chunk;
    // Input before this chunk's start is no longer needed (the last chunk may begin before the next one would);
    // output before the next chunk is complete (up to the input's end).
    if (from > inBase) {
        const size_t drop = std::min(in.size(), size_t(from - inBase) * 2);
        in.erase(in.begin(), in.begin() + std::ptrdiff_t(drop));
        inBase = from;
    }
    return handOut(last ? end : std::min<int64_t>(chunk * kHop, received));
}

bool BanditSplitter::push(const float* stereo, size_t frames, std::string* error) {
    Impl& d = *d_;
    if (d.stopped) return false;
    d.in.insert(d.in.end(), stereo, stereo + frames * 2);
    d.received += int64_t(frames);
    // (a chunk is separated once the one after it has begun, so that one is known to follow)
    while (d.inBase + int64_t(d.in.size() / 2) > d.chunk * kHop + kChunk)
        if (!d.separateChunk(false, error)) return false;
    return true;
}

bool BanditSplitter::finish(std::string* error) {
    Impl& d = *d_;
    if (d.stopped) return false;
    const int64_t length = d.received;
    if (length == 0) return true;
    while (d.chunk == 0 || d.chunk * kHop < length) {
        const bool last = d.chunk * kHop + kChunk >= length;
        if (!d.separateChunk(last, error)) return false;
        if (last) break;
    }
    return d.handOut(length);
}

#endif

}  // namespace montage
