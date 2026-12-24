#include "AafImport.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <QString>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>

#include "Aaf.h"
#include "Automation.h"
#include "AvidMediaIndex.h"
#include "Cfb.h"
#include "EditOps.h"
#include "Effects.h"
#include "ImportBuilder.h"
#include "Numbers.h"

namespace montage {

namespace {

// ---- The object model, read back ----------------------------------------------

uint16_t rd16(const std::string& d, size_t at) { return at + 2 <= d.size() ? uint16_t(uint8_t(d[at]) | uint8_t(d[at + 1]) << 8) : 0; }
uint32_t rd32(const std::string& d, size_t at) { return at + 4 <= d.size() ? uint32_t(rd16(d, at)) | uint32_t(rd16(d, at + 2)) << 16 : 0; }
int64_t rd64(const std::string& d, size_t at) { return at + 8 <= d.size() ? int64_t(uint64_t(rd32(d, at)) | uint64_t(rd32(d, at + 4)) << 32) : 0; }

std::string utf16z(const std::string& d) {
    std::u16string s;
    for (size_t i = 0; i + 1 < d.size(); i += 2) {
        const char16_t c = char16_t(rd16(d, i));
        if (!c) break;
        s.push_back(c);
    }
    return QString::fromStdU16String(s).toStdString();
}

struct Prop {
    uint16_t format = 0;
    std::string data;
};

// One object: its storage, class and properties.
struct Obj {
    const CfbEntry* entry = nullptr;
    std::map<uint16_t, Prop> props;

    explicit operator bool() const { return entry != nullptr; }
    bool is(const char* classAuid) const {
        const std::string want = aafAuid(classAuid);
        return entry && std::memcmp(entry->clsid.data(), want.data(), 16) == 0;
    }
    bool has(uint16_t pid) const { return props.count(pid) > 0; }
    const std::string& raw(uint16_t pid) const {
        static const std::string none;
        const auto it = props.find(pid);
        return it == props.end() ? none : it->second.data;
    }
    int64_t i64(uint16_t pid, int64_t def = 0) const { return has(pid) ? rd64(raw(pid), 0) : def; }
    uint32_t u32(uint16_t pid, uint32_t def = 0) const { return has(pid) ? rd32(raw(pid), 0) : def; }
    uint16_t u16(uint16_t pid, uint16_t def = 0) const { return has(pid) ? rd16(raw(pid), 0) : def; }
    std::string text(uint16_t pid) const { return utf16z(raw(pid)); }
    Rational rational(uint16_t pid, Rational def = {0, 1}) const {
        if (raw(pid).size() < 8) return def;
        return {int(int32_t(rd32(raw(pid), 0))), int(int32_t(rd32(raw(pid), 4)))};
    }
    // A weak reference's key (the referenced object's identification, e.g. a definition's AUID).
    std::string weakKey(uint16_t pid) const {
        const std::string& d = raw(pid);
        if (d.size() < 5) return {};
        const size_t n = uint8_t(d[4]);
        return d.size() >= 5 + n ? d.substr(5, n) : std::string();
    }
};

Obj object(const CfbEntry* e) {
    Obj o;
    if (!e || !e->storage) return o;
    const CfbEntry* ps = e->find("properties");
    if (!ps || ps->data.size() < 4 || uint8_t(ps->data[0]) != 0x4c) return o;  // little-endian property streams only
    const std::string& d = ps->data;
    const uint16_t count = rd16(d, 2);
    size_t head = 4, data = 4 + size_t(count) * 6;
    for (uint16_t i = 0; i < count; ++i, head += 6) {
        const uint16_t pid = rd16(d, head), format = rd16(d, head + 2), size = rd16(d, head + 4);
        if (data + size > d.size()) return Obj{};
        o.props[pid] = {format, d.substr(data, size)};
        data += size;
    }
    o.entry = e;
    return o;
}

// Strong references: a child storage, or a vector / set of them through the index stream.
Obj strong(const Obj& o, uint16_t pid) {
    if (!o.has(pid)) return {};
    return object(o.entry->find(utf16z(o.raw(pid))));
}
std::vector<Obj> strongList(const Obj& o, uint16_t pid) {
    std::vector<Obj> out;
    if (!o.has(pid)) return out;
    const Prop& p = o.props.at(pid);
    const std::string name = utf16z(p.data);
    const CfbEntry* index = o.entry->find(name + " index");
    if (!index) return out;
    const std::string& ix = index->data;
    const uint32_t count = rd32(ix, 0);
    const bool set = p.format == 0x3A;
    size_t at = 12, keySize = 0;
    if (set) {
        keySize = ix.size() > 14 ? uint8_t(ix[14]) : 0;
        at = 15;
    }
    for (uint32_t i = 0; i < count && at + 4 <= ix.size(); ++i) {
        const uint32_t key = rd32(ix, at);
        at += set ? 8 + keySize : 4;
        char buf[24];
        std::snprintf(buf, sizeof buf, "{%x}", key);
        const CfbEntry* child = o.entry->find(name + buf);
        if (!child) {
            std::snprintf(buf, sizeof buf, "{%X}", key);
            child = o.entry->find(name + buf);
        }
        if (Obj c = object(child)) out.push_back(std::move(c));
    }
    return out;
}

// ---- Classes, properties and definitions (the AAF object model's IDs) ---------

const char* const kCompositionMob = "0d010101-0101-3500-060e-2b3402060101";
const char* const kMasterMob = "0d010101-0101-3600-060e-2b3402060101";
const char* const kSourceMob = "0d010101-0101-3700-060e-2b3402060101";
const char* const kEventMobSlot = "0d010101-0101-3900-060e-2b3402060101";
const char* const kSequence = "0d010101-0101-0f00-060e-2b3402060101";
const char* const kSourceClip = "0d010101-0101-1100-060e-2b3402060101";
const char* const kFiller = "0d010101-0101-0900-060e-2b3402060101";
const char* const kTransition = "0d010101-0101-1700-060e-2b3402060101";
const char* const kOperationGroup = "0d010101-0101-0a00-060e-2b3402060101";
const char* const kSelector = "0d010101-0101-0e00-060e-2b3402060101";
const char* const kEssenceGroup = "0d010101-0101-0500-060e-2b3402060101";
const char* const kNestedScope = "0d010101-0101-0b00-060e-2b3402060101";
const char* const kTimecode = "0d010101-0101-1400-060e-2b3402060101";
const char* const kConstantValue = "0d010101-0101-3d00-060e-2b3402060101";
const char* const kVaryingValue = "0d010101-0101-3e00-060e-2b3402060101";
const char* const kMultipleDescriptor = "0d010101-0101-4400-060e-2b3402060101";

bool isAuid(const std::string& key, std::initializer_list<const char*> ids) {
    return std::any_of(ids.begin(), ids.end(), [&](const char* id) { return key == aafAuid(id); });
}
bool picture(const std::string& dataDef) {
    return isAuid(dataDef, {"01030202-0100-0000-060e-2b3404010101", "6f3c8ce1-6cef-11d2-807d-006008143e6f", "05cba731-1daa-11d3-80ad-006008143e6f"});
}
bool sound(const std::string& dataDef) {
    return isAuid(dataDef, {"01030202-0200-0000-060e-2b3404010101", "78e1ebe1-6cef-11d2-807d-006008143e6f"});
}
const char* const kUsageTopLevel = "0d010102-0101-0700-060e-2b3404010101";
const char* const kAmplitude = "e4962321-2267-11d3-8a4c-0050040ef7d2";
const char* const kSpeedRatio = "72559a80-24d7-11d3-8a50-0050040ef7d2";
const char* const kPan = "e4962322-2267-11d3-8a4c-0050040ef7d2";               // 0 left, 1/2 centre, 1 right
const char* const kConstantInterp = "5b6c85a5-0ede-11d3-80a9-006008143e6f";    // each point held to the next

// An Indirect value (byte order, the type's AUID, then the value) holding a Rational or an integer, as a number.
std::optional<double> indirectNumber(const std::string& v) {
    if (v.size() < 17) return std::nullopt;
    const std::string value = v.substr(17);
    if (value.size() >= 8) {
        const int32_t num = int32_t(rd32(value, 0)), den = int32_t(rd32(value, 4));
        if (den) return double(num) / double(den);
    }
    if (value.size() == 4) return double(int32_t(rd32(value, 0)));
    return std::nullopt;
}

// A parameter's value as a number: a constant (or, with `firstPoint`, a varying value's first point).
std::optional<double> parameterValue(const Obj& group, const char* parameterDef, bool firstPoint = true) {
    for (const Obj& prm : strongList(group, 0x0b03)) {
        if (prm.raw(0x4c01) != aafAuid(parameterDef)) continue;
        if (prm.is(kConstantValue)) return indirectNumber(prm.raw(0x4d01));
        if (firstPoint && prm.is(kVaryingValue))
            if (const std::vector<Obj> pts = strongList(prm, 0x4e02); !pts.empty()) return indirectNumber(pts.front().raw(0x1a02));
    }
    return std::nullopt;
}

// A varying parameter's points: (time as a fraction of the operation's length, value), in time order; `held` set
// where its interpolation holds each point to the next (else they are linear between).
std::vector<std::pair<double, double>> parameterPoints(const Obj& group, const char* parameterDef, bool* held = nullptr) {
    std::vector<std::pair<double, double>> out;
    for (const Obj& prm : strongList(group, 0x0b03)) {
        if (prm.raw(0x4c01) != aafAuid(parameterDef) || !prm.is(kVaryingValue)) continue;
        if (held) *held = prm.weakKey(0x4e01) == aafAuid(kConstantInterp);
        for (const Obj& pt : strongList(prm, 0x4e02)) {
            const Rational t = pt.rational(0x1a03);
            const auto v = indirectNumber(pt.raw(0x1a02));
            if (t.den && v) out.emplace_back(std::clamp(double(t.num) / double(t.den), 0.0, 1.0), *v);
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return out;
}

// Amplitude as gain in dB, silence as the gain control's floor.
double amplitudeDb(double amplitude) { return amplitude > 0.001 ? std::max(-60.0, 20 * std::log10(amplitude)) : -60.0; }

// A lane read from the AAF: points (where, AAF's value), held from each to the next or linear between.
struct Lane {
    bool held = false;
    std::vector<std::pair<double, double>> points;
    bool empty() const { return points.empty(); }
};

// A parameter's points placed on the timeline: an operation at `pos`, `len` long, in the slot's units.
Lane laneOf(const Obj& group, const char* parameterDef, double pos, double len) {
    Lane l;
    for (const auto& [t, v] : parameterPoints(group, parameterDef, &l.held)) l.points.emplace_back(pos + t * len, v);
    return l;
}

// How closely gain read from an AAF follows it: AAF's amplitude, linear between its points, is followed in dB at every
// frame to within this (a lane Montage wrote, its points within 0.003 dB of Montage's, comes back as its keys).
constexpr double kGainTolerance = 0.005;

// A frame count as it was meant: whole where it is within a millionth of a frame of one.
double snapped(double f) { return std::fabs(f - std::round(f)) < 1e-6 ? std::round(f) : f; }

// Frames further out than this are taken as this far: no timeline reaches them, and past it a double no longer counts
// single frames.
constexpr double kFarthestFrame = 4503599627370496.0;  // 2^52

// A key added after the ones before it, so a lane is built in one pass: on the last key's frame it takes that key's
// place (the later point wins its frame, as with addKeyAt).
void appendKey(Param& p, double time, double v, Interp interp) {
    time = std::isnan(time) ? 0.0 : std::clamp(time, -kFarthestFrame, kFarthestFrame);
    const FrameTime t = wholeNumber(std::floor(time));
    if (!p.keys.empty() && p.keys.back().t > t) {  // (out of order: not expected, but kept right)
        p.addKeyAt(time, v, interp);
        return;
    }
    if (p.keys.empty() || p.keys.back().t < t) p.keys.push_back(Keyframe{t, v, interp});
    Keyframe& k = p.keys.back();
    k.v = v;
    k.interp = interp;
    k.sub = std::clamp(time - double(t), 0.0, 0.999999);
}

// The keys that play a lane in Montage (`toFrames` takes its times to frames, `from` is the frame they count from,
// `value` takes AAF's values to Montage's), one key per point: held points become held keys, linear ones linear keys.
Param keysOf(const Lane& l, double toFrames, double from, const std::function<double(double)>& value) {
    Param out;
    out.keys.reserve(l.points.size());
    for (const auto& [t, v] : l.points) appendKey(out, snapped(t * toFrames) - from, value(v), l.held ? Interp::Hold : Interp::Linear);
    return out;
}

// How far apart in dB the curve is followed between two AAF points, and how far Montage's straight line in dB between
// two of those frames can be from the curve: amplitude linear between points is a logarithm in dB, and its chord over a
// stretch where it moves by s dB is at most s^2 / 69.5 dB from it (0.00058 dB at 0.2 dB).
constexpr double kFollowStepDb = 0.2;
constexpr double kFollowErrorDb = 0.001;
// At most this many frames are followed for one lane; a lane that would need more (only a file with absurd levels or a
// great many points) is followed in larger steps.
constexpr double kMostFollowed = 2'000'000;

// The keys that play a gain lane in Montage: AAF's amplitude, linear between its points, in dB with `offsetDb` added and
// never below Montage's -60 dB floor. Held points become held keys. Between linear points, which are a curve in dB,
// the curve is followed at the frames where it has moved by kFollowStepDb (and at the frames either side of each), so
// every frame between two of them is within kFollowErrorDb of the line between them, and the result is thinned to
// within what is left of `tolerance`. However far apart two points are, that is a few hundred keys between them at
// most, and the work is in proportion to the keys.
Param gainKeysOf(const Lane& l, double toFrames, double from, double offsetDb, double tolerance) {
    // Below `floorAmp` the level is the floor; above it, 20 log10 of the amplitude plus the offset.
    const double floorAmp = std::max(0.001, std::pow(10.0, (-60.0 - offsetDb) / 20.0));
    const double floorDb = std::max(-60.0, amplitudeDb(floorAmp) + offsetDb);
    const auto db = [&](double a) { return a > floorAmp ? 20 * std::log10(a) + offsetDb : floorDb; };
    if (l.held || l.points.size() < 2) return keysOf(l, toFrames, from, db);
    const auto frame = [&](double t) {
        const double f = snapped(t * toFrames) - from;
        return std::isnan(f) ? 0.0 : std::clamp(f, -kFarthestFrame, kFarthestFrame);
    };
    // How many steps each stretch between points takes, the step widened where the whole lane would need too many.
    double step = kFollowStepDb, steps = 0;
    for (size_t i = 0; i + 1 < l.points.size(); ++i) steps += std::ceil(std::fabs(db(l.points[i + 1].second) - db(l.points[i].second)) / step);
    if (steps * 2 > kMostFollowed) step *= steps * 2 / kMostFollowed;
    Param out;
    appendKey(out, frame(l.points.front().first), db(l.points.front().second), Interp::Linear);
    for (size_t i = 0; i + 1 < l.points.size(); ++i) {
        const double a0 = l.points[i].second, a1 = l.points[i + 1].second;
        const double fa = frame(l.points[i].first), fb = frame(l.points[i + 1].first);
        const double g0 = db(a0), g1 = db(a1);
        if (fb - fa > 1 && a0 != a1 && g0 != g1) {
            // Where the amplitude crosses each step's level (and the floor), as a frame; the frames either side of it.
            const auto ampAt = [&](double f) { return a0 + (a1 - a0) * (f - fa) / (fb - fa); };
            const auto add = [&](double f) {
                if (f > fa && f < fb && (out.keys.empty() || double(out.keys.back().t) < f)) appendKey(out, f, db(ampAt(f)), Interp::Linear);
            };
            const double n = std::ceil(std::fabs(g1 - g0) / step);
            for (double k = 0; k <= n; ++k) {
                const double d = g0 + (g1 - g0) * k / n;
                const double amp = d <= floorDb ? floorAmp : std::pow(10.0, (d - offsetDb) / 20.0);
                const double x = fa + (amp - a0) / (a1 - a0) * (fb - fa);
                if (!(x >= fa && x <= fb)) continue;
                add(std::floor(x));
                add(std::ceil(x));
            }
        }
        appendKey(out, fb, g1, Interp::Linear);  // (the points themselves win their frames)
    }
    thinKeys(out.keys, std::max(0.0, tolerance - kFollowErrorDb));
    return out;
}

// ---- Mobs ------------------------------------------------------------------------

struct Slot {
    uint32_t id = 0;
    std::string name;
    Rational rate{25, 1};
    Obj segment;
    bool event = false;
};
struct Mob {
    Obj obj;
    std::string id, name;
    std::map<std::string, std::string> comments;  // its UserComments that hold text
    std::vector<Slot> mobSlots;
    const Slot* slot(uint32_t id) const {
        for (const Slot& s : mobSlots)
            if (s.id == id) return &s;
        return nullptr;
    }
};

double rateOf(Rational r) { return r.den ? double(r.num) / double(r.den) : 0; }

// Where a source clip leads: the file (its locator), its name, the time into it and which of its sound slots.
struct Source {
    std::string url, name;
    double seconds = 0;   // offset into the file
    double length = 0;    // the file's length, when known
    int channel = -1;     // the file's sound slot (channel) played
    bool found = false;
    std::string fileMob;  // the file mob's ID: Media Composer's media are found by it
};

class Reader {
public:
    Reader(const CfbEntry& root, std::vector<std::string>& warnings) : warnings_(warnings) {
        Obj top = object(&root);
        Obj header = strong(top, 0x0002);
        if (!header) header = object(root.find("Header-2"));
        Obj content = strong(header, 0x3b03);
        for (Obj& m : strongList(content, 0x1901)) {
            Mob mob;
            mob.id = m.raw(0x4401);
            mob.name = m.text(0x4402);
            for (Obj& c : strongList(m, 0x4406)) {
                // (an Indirect value: byte order, the type's ID, then the value; a String's is UTF-16)
                const std::string v = c.raw(0x5003);
                if (v.size() > 17 && v.compare(1, 16, aafAuid("01100200-0000-0000-060e-2b3401040101")) == 0)
                    mob.comments[c.text(0x5001)] = utf16z(v.substr(17));
            }
            for (Obj& s : strongList(m, 0x4403)) {
                Slot slot;
                slot.id = s.u32(0x4801);
                slot.name = s.text(0x4802);
                slot.event = s.is(kEventMobSlot);
                slot.rate = s.rational(slot.event ? 0x4901 : 0x4b01, {25, 1});
                if (!slot.rate.num || !slot.rate.den) slot.rate = {25, 1};
                slot.segment = strong(s, 0x4803);
                mob.mobSlots.push_back(std::move(slot));
            }
            mob.obj = std::move(m);
            if (!mobs_.count(mob.id)) order_.push_back(mob.id);
            mobs_[mob.id] = std::move(mob);
        }
    }

    // The compositions to import, in the file's order: those marked top level, else those no other uses.
    std::vector<const Mob*> compositions() const {
        std::vector<const Mob*> all, top;
        std::set<std::string> referenced;
        for (const std::string& id : order_) {
            const Mob& m = mobs_.at(id);
            if (!m.obj.is(kCompositionMob)) continue;
            all.push_back(&m);
            if (m.obj.raw(0x4408) == aafAuid(kUsageTopLevel)) top.push_back(&m);
            for (const Slot& s : m.mobSlots) collectRefs(s.segment, referenced);
        }
        if (!top.empty()) return top;
        std::vector<const Mob*> roots;  // compositions no other composition uses
        for (const Mob* m : all)
            if (!referenced.count(m->id)) roots.push_back(m);
        return roots.empty() ? all : roots;
    }

    // Follows a reference to (mob, slot) at `start` units of the caller's rate to the file it ends in.
    Source resolve(const std::string& mobId, uint32_t slotId, double start, Rational callerRate, int depth = 0) const {
        Source out;
        const auto it = mobs_.find(mobId);
        if (it == mobs_.end() || depth > 16) return out;
        const Mob& m = it->second;
        out.name = m.name;
        const Slot* slot = m.slot(slotId);
        const Rational rate = slot ? slot->rate : callerRate;
        const double here = start * rateOf(rate) / std::max(1e-9, rateOf(callerRate));  // in this slot's units
        // A file mob: its descriptor's locator names the file.
        if (m.obj.is(kSourceMob)) {
            const Obj desc = strong(m.obj, 0x4701);
            if (desc && desc.has(0x3001)) out.fileMob = m.id;  // a file's descriptor (a tape's has no sample rate)
            std::string url = locator(desc);
            if (url.empty() && desc.is(kMultipleDescriptor))
                for (const Obj& d : strongList(desc, 0x3f01))
                    if (url.empty()) url = locator(d);
            if (desc.has(0x3002) && desc.has(0x3001)) {
                const double r = rateOf(desc.rational(0x3001));
                if (r > 0) out.length = double(desc.i64(0x3002)) / r;
            }
            // Which of the file's sound slots this is: its channel.
            int index = 0;
            for (const Slot& s : m.mobSlots) {
                if (!s.segment || !sound(s.segment.weakKey(0x0201))) continue;
                if (s.id == slotId) out.channel = index;
                ++index;
            }
            if (index <= 1) out.channel = -1;
            if (!url.empty()) {
                out.url = url;
                out.seconds = here / std::max(1e-9, rateOf(rate));
                out.found = true;
                return out;
            }
        }
        // Otherwise down the slot's source clip (a master mob to its file, a file mob to its tape or import source).
        if (slot && slot->segment) {
            Obj seg = slot->segment;
            if (seg.is(kSequence))
                if (const std::vector<Obj> parts = strongList(seg, 0x1001); !parts.empty()) seg = parts.front();
            if (seg.is(kEssenceGroup))
                if (const std::vector<Obj> choices = strongList(seg, 0x0501); !choices.empty()) seg = choices.front();
            if (seg.is(kSourceClip) && seg.raw(0x1101) != std::string(32, '\0') && seg.has(0x1101)) {
                Source deeper = resolve(seg.raw(0x1101), seg.u32(0x1102), here + double(seg.i64(0x1201)), rate, depth + 1);
                if (deeper.found || !deeper.url.empty()) {
                    if (!m.obj.is(kSourceMob) && !m.name.empty()) deeper.name = m.name;  // the master mob's name is the clip's
                    if (out.channel >= 0 && deeper.channel < 0) deeper.channel = out.channel;
                    if (!out.fileMob.empty()) deeper.fileMob = out.fileMob;
                    return deeper;
                }
                if (out.length <= 0) out.length = deeper.length;
                if (out.fileMob.empty()) out.fileMob = deeper.fileMob;
            }
        }
        return out;
    }

    const std::map<std::string, Mob>& mobs() const { return mobs_; }
    // The composition (a nested sequence) a source clip names, if it names one.
    const Mob* composition(const std::string& mobId) const {
        const auto it = mobs_.find(mobId);
        return it != mobs_.end() && it->second.obj.is(kCompositionMob) ? &it->second : nullptr;
    }
    void warn(const std::string& w) {
        if (std::find(warnings_.begin(), warnings_.end(), w) == warnings_.end()) warnings_.push_back(w);
    }

private:
    static std::string locator(const Obj& desc) {
        for (const Obj& l : strongList(desc, 0x2f01))
            if (l.has(0x4001)) return l.text(0x4001);
        return {};
    }
    void collectRefs(const Obj& seg, std::set<std::string>& out) const {
        if (!seg) return;
        if (seg.is(kSourceClip)) out.insert(seg.raw(0x1101));
        for (uint16_t pid : {uint16_t(0x1001), uint16_t(0x0b02), uint16_t(0x0c01), uint16_t(0x0501), uint16_t(0x0f02)})
            for (const Obj& c : strongList(seg, pid)) collectRefs(c, out);
        for (uint16_t pid : {uint16_t(0x0f01), uint16_t(0x1801), uint16_t(0x4803)})
            collectRefs(strong(seg, pid), out);
    }

    std::map<std::string, Mob> mobs_;
    std::vector<std::string> order_;  // mob ids as the file lists them
    std::vector<std::string>& warnings_;
};

// A placed piece of a slot, in the slot's edit units.
struct Piece {
    enum Kind { Clip, Transition } kind = Clip;
    double pos = 0, len = 0;
    std::string mob;
    uint32_t slot = 0;
    double start = 0;     // into the referenced mob slot, in this slot's units
    double gainDb = 0;
    Lane gain;            // keyframed gain: (slot units on the timeline, amplitude)
    std::optional<double> pan;  // a constant pan (0 left, 1/2 centre, 1 right)
    Lane panKeys;         // keyframed pan, the same way
    double speed = 1;     // with `ramp`, the average: what the clip takes of its source over its length
    Lane ramp;            // a speed that varies: (slot units on the timeline, input units per slot unit)
    double fadeIn = 0, fadeOut = 0;  // fade lengths (a sound clip's own), in slot units
    bool linearIn = false, linearOut = false;
    double cutPoint = 0;  // transitions: where the cut falls, from its start
};

// What the operations around a segment do to it.
struct Effects {
    double gainDb = 0;
    Lane gain;
    std::optional<double> pan;
    Lane panKeys;
    double speed = 1;
    Lane ramp;
};

// The pieces of a segment placed from `pos`; returns the length it takes.
double place(Reader& r, const Obj& seg, double pos, std::vector<Piece>& out, const Effects& fx = {}, int depth = 0) {
    if (!seg || depth > 64) return 0;
    const double len = double(std::max<int64_t>(0, seg.i64(0x0202)));
    if (seg.is(kSequence)) {
        double cursor = pos;
        for (const Obj& c : strongList(seg, 0x1001)) {
            if (c.is(kTransition)) {
                // A transition overlaps the pieces on either side (never reaching back before the sequence).
                const double l = std::min(double(std::max<int64_t>(0, c.i64(0x0202))), cursor - pos);
                cursor -= l;
                Piece t;
                t.kind = Piece::Transition;
                t.pos = cursor;
                t.len = l;
                t.cutPoint = std::clamp(double(c.i64(0x1802, wholeNumber(l / 2))), 0.0, l);
                out.push_back(t);
                continue;
            }
            cursor += place(r, c, cursor, out, fx, depth + 1);
        }
        return cursor - pos;
    }
    if (seg.is(kSourceClip)) {
        if (seg.has(0x1101) && seg.raw(0x1101) != std::string(32, '\0')) {
            Piece p;
            p.pos = pos;
            p.len = len;
            p.mob = seg.raw(0x1101);
            p.slot = seg.u32(0x1102);
            p.start = double(seg.i64(0x1201));
            p.gainDb = fx.gainDb;
            p.gain = fx.gain;
            p.pan = fx.pan;
            p.panKeys = fx.panKeys;
            p.speed = fx.speed;
            p.ramp = fx.ramp;
            p.fadeIn = std::clamp(double(seg.i64(0x1202)), 0.0, len);
            p.fadeOut = std::clamp(double(seg.i64(0x1204)), 0.0, len);
            p.linearIn = seg.has(0x1203) && uint8_t(seg.raw(0x1203)[0]) == 1;  // LinearAmp, not LinearPower
            p.linearOut = seg.has(0x1205) && uint8_t(seg.raw(0x1205)[0]) == 1;
            out.push_back(p);
        }
        return len;
    }
    if (seg.is(kFiller) || seg.is(kTimecode)) return len;
    if (seg.is(kOperationGroup)) {
        const std::vector<Obj> inputs = strongList(seg, 0x0b02);
        Effects inner = fx;
        double warp = 1;  // a speed change: input units per output unit (a varying one's average)
        if (const Lane gain = laneOf(seg, kAmplitude, pos, len); !gain.empty()) {
            if (inner.gain.empty()) inner.gain = gain;
        } else if (const auto amp = parameterValue(seg, kAmplitude, false)) {
            inner.gainDb += amplitudeDb(*amp);
        } else if (const Lane pan = laneOf(seg, kPan, pos, len); !pan.empty()) {
            if (!inner.pan && inner.panKeys.empty()) inner.panKeys = pan;
        } else if (const auto pan = parameterValue(seg, kPan, false)) {
            if (!inner.pan && inner.panKeys.empty()) inner.pan = std::clamp(*pan, 0.0, 1.0);
        } else if (Lane ramp = laneOf(seg, kSpeedRatio, pos, len); !ramp.empty() && inner.ramp.empty() && !inputs.empty() && len > 0) {
            // Motion Control with the speed varying: the input plays as fast as the lane says at each point, so the
            // whole input takes the operation's length.
            const double input = double(std::max<int64_t>(0, inputs.front().i64(0x0202)));
            warp = input > 0 ? input / len : 1;
            for (auto& pt : ramp.points) pt.second = std::max(0.0, pt.second);
            inner.ramp = std::move(ramp);
            inner.speed *= warp;
        } else if (const auto ratio = parameterValue(seg, kSpeedRatio); ratio && *ratio > 0) {
            warp = *ratio;
            inner.speed *= warp;
        } else if (!inputs.empty()) {
            r.warn("Some effects in the AAF could not be carried over; their clips came in without them");
        }
        if (!inputs.empty()) {
            std::vector<Piece> pieces;
            place(r, inputs.front(), pos, pieces, inner, depth + 1);
            for (Piece& p : pieces) {
                if (warp != 1) {  // the input is in its own (source) time: on the timeline it takes 1/warp as long
                    p.pos = pos + (p.pos - pos) / warp;
                    p.len /= warp;
                    p.cutPoint /= warp;
                    p.fadeIn /= warp;
                    p.fadeOut /= warp;
                    // Lanes from operations inside this one, in its input's time too (those from around it are on the
                    // timeline already); a speed lane inside it plays at this speed as well.
                    const auto onTimeline = [&](Lane& l, double scale) {
                        for (auto& pt : l.points) pt.first = pos + (pt.first - pos) / warp, pt.second *= scale;
                    };
                    if (inner.gain.empty()) onTimeline(p.gain, 1);
                    if (!inner.pan && inner.panKeys.empty()) onTimeline(p.panKeys, 1);
                    if (inner.ramp.empty()) onTimeline(p.ramp, warp);
                }
                if (p.kind == Piece::Clip) p.len = std::max(0.0, std::min(p.len, pos + len - p.pos));  // what plays is the operation's length
            }
            out.insert(out.end(), pieces.begin(), pieces.end());
        }
        return len;
    }
    if (seg.is(kSelector)) {
        place(r, strong(seg, 0x0f01), pos, out, fx, depth + 1);
        return len;
    }
    if (seg.is(kEssenceGroup)) {
        if (const std::vector<Obj> choices = strongList(seg, 0x0501); !choices.empty()) place(r, choices.front(), pos, out, fx, depth + 1);
        return len;
    }
    if (seg.is(kNestedScope)) {
        if (const std::vector<Obj> scopes = strongList(seg, 0x0c01); !scopes.empty()) place(r, scopes.back(), pos, out, fx, depth + 1);
        return len;
    }
    r.warn("Parts of the AAF Montage does not read came in as gaps");
    return len;
}

}  // namespace

ImportResult importAaf(Project& p, const std::string& path, const MediaProber& probe) {
    ImportResult res;
    CfbEntry root;
    std::string err;
    if (!readCompoundFile(path, root, &err)) {
        res.error = "Not an AAF file Montage can read: " + err;
        return res;
    }
    std::vector<std::string> warnings;
    Reader reader(root, warnings);
    const std::vector<const Mob*> comps = reader.compositions();
    if (comps.empty()) {
        res.error = "The AAF holds no sequence (composition)";
        return res;
    }
    const std::string aafDir = QFileInfo(QString::fromStdString(path)).absolutePath().toStdString();
    AvidMediaIndex avidMedia(aafDir);
    // Each composition becomes a sequence; one that another plays (a nested sequence) is made once, when first met,
    // and played there as a nested sequence clip.
    std::map<std::string, Id> built;    // composition mob -> sequence
    std::map<Id, Id> nestedMedia;       // sequence -> its media item
    std::set<std::string> building;
    std::function<Id(const Mob*)> build = [&](const Mob* comp) -> Id {
        if (const auto it = built.find(comp->id); it != built.end()) return it->second;
        if (building.count(comp->id) || building.size() > 32) return 0;  // a loop, or nesting too deep
        building.insert(comp->id);
        // The sequence's rate: its first picture slot's (else its first slot's, when it is a video rate).
        Rational fps{0, 1};
        for (const Slot& s : comp->mobSlots)
            if (!fps.num && s.segment && picture(s.segment.weakKey(0x0201))) fps = s.rate;
        for (const Slot& s : comp->mobSlots)
            if (!fps.num && !s.event && rateOf(s.rate) > 0 && rateOf(s.rate) <= 120) fps = s.rate;
        if (!fps.valid()) fps = {25, 1};
        TimelineBuilder b(p, comp->name, fps, probe);
        // Montage's colour (from its own AAF), graded scene-referred.
        if (const auto ws = comp->comments.find("Montage working space"); ws != comp->comments.end()) {
            b.sequence().workingSpace = ws->second;
            if (const auto cs = comp->comments.find("Montage color space"); cs != comp->comments.end()) b.sequence().colorSpace = cs->second;
            if (const auto ot = comp->comments.find("Montage output transform"); ot != comp->comments.end() && ot->second == "aces2")
                b.sequence().outputTransform = ot->second;
        }
        const double f = rateOf(fps);
        int videoTrack = 0, audioTrack = 0;
        for (const Slot& s : comp->mobSlots) {
            if (!s.segment) continue;
            const std::string dataDef = s.segment.weakKey(0x0201);
            // Markers (Media Composer's locators): events, with a position and a comment, in an event or data slot.
            {
                std::vector<Obj> events = strongList(s.segment, 0x1001);
                if (events.empty()) events.push_back(s.segment);
                bool any = false;
                for (const Obj& e : events) {
                    if (!e.has(0x0601)) continue;
                    Marker m;
                    m.t = FrameTime(roundedNumber(double(e.i64(0x0601)) * f / rateOf(s.rate)));
                    m.name = e.text(0x0602);
                    b.sequence().markers.push_back(m);
                    any = true;
                }
                if (any || s.event) continue;
            }
            const bool pic = picture(dataDef), snd = sound(dataDef);
            if (!pic && !snd) continue;  // timecode, edgecode, data
            const TrackKind kind = pic ? TrackKind::Video : TrackKind::Audio;
            const int index = pic ? videoTrack++ : audioTrack++;
            Track& track = b.track(kind, index);
            if (!s.name.empty()) track.name = s.name;
            const double toFrames = rateOf(s.rate) > 0 ? f / rateOf(s.rate) : 1;  // (a slot with no rate at the sequence's)
            // A sound track's volume and pan: gain and pan operations over the whole of its sequence (its fader, still
            // or riding as automation lanes).
            // (only operations over a sequence: those over a clip with no sequence around it are the clip's own)
            const auto overSequence = [](Obj o) {
                for (int depth = 0; o.is(kOperationGroup) && depth < 64; ++depth) {
                    const std::vector<Obj> in = strongList(o, 0x0b02);
                    if (in.empty()) return false;
                    o = in.front();
                }
                return o.is(kSequence);
            };
            Obj top = s.segment;
            while (snd && top.is(kOperationGroup) && overSequence(top)) {
                const std::vector<Obj> inputs = strongList(top, 0x0b02);
                if (inputs.empty() || !(inputs.front().is(kSequence) || inputs.front().is(kOperationGroup))) break;
                const double len = double(std::max<int64_t>(0, top.i64(0x0202)));
                const Lane gain = laneOf(top, kAmplitude, 0, len), pan = laneOf(top, kPan, 0, len);
                if (!gain.empty() && !track.volumeAuto.animated()) {
                    track.volumeAuto = gainKeysOf(gain, toFrames, 0, 0, kGainTolerance);
                    track.volumeDb = track.volumeAuto.keys.front().v;
                } else if (const auto amp = parameterValue(top, kAmplitude, false); amp && gain.empty()) {
                    track.volumeDb += amplitudeDb(*amp);
                } else if (!pan.empty() && !track.panAuto.animated()) {
                    track.panAuto = keysOf(pan, toFrames, 0, [](double v) { return std::clamp(v, 0.0, 1.0) * 2 - 1; });
                    track.pan = track.panAuto.keys.front().v;
                } else if (const auto still = parameterValue(top, kPan, false); still && pan.empty()) {
                    track.pan = std::clamp(*still, 0.0, 1.0) * 2 - 1;
                } else {
                    break;  // (another effect: played over the clips as before)
                }
                top = inputs.front();
            }
            std::vector<Piece> pieces;
            place(reader, top, 0, pieces);
            // Clips first, then transitions between the clips either side of each (or fades, beside a gap).
            struct Placed {
                Id id;
                double pos, len;  // slot units
            };
            std::vector<Placed> placed;
            for (const Piece& pc : pieces) {
                if (pc.kind != Piece::Clip || pc.len <= 0) continue;
                const FrameTime start = FrameTime(roundedNumber(pc.pos * toFrames));
                const FrameTime end = FrameTime(roundedNumber((pc.pos + pc.len) * toFrames));
                if (end <= start) continue;
                Id media = 0;
                double sourceIn = 0;
                std::string name;
                int channel = -1;
                if (const Mob* nested = reader.composition(pc.mob)) {
                    // A nested sequence: played whole (picture composited, sound mixed), once per stretch of time.
                    const Id seq = build(nested);
                    if (!seq) {
                        reader.warn("A nested sequence that contains itself was left out");
                        continue;
                    }
                    auto [it, added] = nestedMedia.try_emplace(seq, 0);
                    if (added) {
                        const Sequence* ns = p.findSequence(seq);
                        MediaItem m;
                        m.id = p.newId();
                        m.kind = MediaKind::Sequence;
                        m.name = nested->name;
                        m.sequenceId = seq;
                        m.hasVideo = m.hasAudio = true;
                        if (ns) {
                            m.width = ns->width;
                            m.height = ns->height;
                            m.fps = ns->fps;
                            m.duration = double(ns->duration()) / std::max(1e-9, ns->fpsValue());
                        }
                        p.media.push_back(m);
                        it->second = m.id;
                    }
                    media = it->second;
                    sourceIn = pc.start * toFrames;
                    name = nested->name;
                    const auto same = [&](const Clip& c) { return c.mediaId == media && c.start == start && std::fabs(c.sourceIn - sourceIn) < 0.5; };
                    bool already = false;
                    for (const Track& t : snd ? b.sequence().audioTracks : b.sequence().videoTracks)
                        already = already || std::any_of(t.clips.begin(), t.clips.end(), same);
                    if (already) continue;  // its other sound (or picture) slots: the nested mix already plays them
                } else {
                    const Source src = reader.resolve(pc.mob, pc.slot, pc.start, s.rate);
                    std::string file = src.url.empty() ? std::string() : findInterchangeFile(src.url, aafDir);
                    if ((file.empty() || !QFileInfo(QString::fromStdString(file)).isFile()) && !src.fileMob.empty())
                        if (const std::string found = avidMedia.find(src.fileMob, src.url); !found.empty()) file = found;
                    const double seconds = std::max(src.length, src.seconds + pc.len * pc.speed / rateOf(s.rate));
                    media = b.media(file, src.name, pic, snd, seconds);
                    sourceIn = src.seconds * f;
                    name = src.name;
                    channel = src.channel;
                }
                Clip* c = b.addClip(kind, index, media, start, end - start, sourceIn, name);
                if (!c) continue;
                if (Param ramp = keysOf(pc.ramp, toFrames, double(start), [](double v) { return v * 100; }); ramp.animated()) {
                    // A speed that varies: a ramp, its speed (as a percentage) keyed where the AAF's points are.
                    const bool still = std::all_of(ramp.keys.begin(), ramp.keys.end(), [&](const Keyframe& k) { return std::fabs(k.v - ramp.keys.front().v) < 1e-6; });
                    if (still) {
                        c->speed = std::max(1e-6, ramp.keys.front().v / 100);
                    } else {
                        c->speed = 1;
                        c->timing = makeEffect(p, "time");
                        c->timing.params["speed"] = std::move(ramp);
                    }
                } else if (pc.speed != 1) {
                    c->speed = pc.speed;
                }
                if (snd && !pc.gain.empty()) {
                    c->audio.params["gain_db"] = gainKeysOf(pc.gain, toFrames, double(start), pc.gainDb, kGainTolerance);
                } else if (snd && std::fabs(pc.gainDb) > 1e-6) {
                    c->audio.params["gain_db"] = Param(pc.gainDb);
                }
                const auto montagePan = [](double v) { return std::clamp(v, 0.0, 1.0) * 2 - 1; };
                if (snd && !pc.panKeys.empty())
                    c->audio.params["pan"] = keysOf(pc.panKeys, toFrames, double(start), montagePan);
                else if (snd && pc.pan && std::fabs(montagePan(*pc.pan)) > 1e-6)
                    c->audio.params["pan"] = Param(montagePan(*pc.pan));
                if (snd && channel >= 0)
                    if (const MediaItem* mi = p.findMedia(media); mi && mi->channels > 1 && channel < mi->channels) c->channels = {channel};
                const Id id = c->id;
                const FrameTime fadeIn = FrameTime(roundedNumber(pc.fadeIn * toFrames)), fadeOut = FrameTime(roundedNumber(pc.fadeOut * toFrames));
                if (fadeIn > 0) b.addTransition(kind, index, 0, id, fadeIn, pc.linearIn ? "crossfade_linear" : "crossfade");
                if (fadeOut > 0) b.addTransition(kind, index, id, 0, fadeOut, pc.linearOut ? "crossfade_linear" : "crossfade");
                placed.push_back({id, pc.pos, pc.len});
            }
            for (const Piece& pc : pieces) {
                if (pc.kind != Piece::Transition || pc.len <= 0) continue;
                // The clips that end and begin across it.
                const Placed* a = nullptr;
                const Placed* bb = nullptr;
                for (const Placed& x : placed) {
                    if (std::fabs(x.pos + x.len - (pc.pos + pc.len)) < 0.5) a = &x;
                    if (std::fabs(x.pos - pc.pos) < 0.5) bb = &x;
                }
                const FrameTime length = FrameTime(roundedNumber(pc.len * toFrames));
                // Beside a gap (filler): a fade in from nothing or out to nothing, inside the clip.
                if (!a && bb) {
                    b.addTransition(kind, index, 0, bb->id, length, {});
                    continue;
                }
                if (a && !bb) {
                    b.addTransition(kind, index, a->id, 0, length, {});
                    continue;
                }
                if (!a || !bb) continue;
                // Montage's clips meet at the cut: the outgoing one ends there, the incoming one starts there.
                Clip* ca = edit::clipById(b.sequence(), a->id);
                Clip* cb = edit::clipById(b.sequence(), bb->id);
                if (!ca || !cb) continue;
                const FrameTime cut = FrameTime(roundedNumber((pc.pos + pc.cutPoint) * toFrames));
                const FrameTime trimB = cut - cb->start;
                if (cut <= ca->start || trimB >= cb->duration) continue;
                ca->duration = cut - ca->start;
                cb->sourceIn += cb->sourceOffset(double(trimB));
                cb->start = cut;
                cb->duration -= trimB;
                for (Param* keyed : {cb->audio.params.count("gain_db") ? &cb->audio.params["gain_db"] : nullptr,
                                     cb->audio.params.count("pan") ? &cb->audio.params["pan"] : nullptr,
                                     cb->ramped() ? &cb->timing.params["speed"] : nullptr})
                    if (keyed)
                        for (Keyframe& k : keyed->keys) k.t -= trimB;  // keyframes stay where they were on the timeline
                b.addTransition(kind, index, ca->id, cb->id, length, {});
            }
        }
        ImportResult one = b.finish();
        building.erase(comp->id);
        built[comp->id] = one.sequence;
        res.clips += one.clips;
        res.offline.insert(res.offline.end(), one.offline.begin(), one.offline.end());
        res.warnings.insert(res.warnings.end(), one.warnings.begin(), one.warnings.end());
        return one.sequence;
    };
    for (const Mob* comp : comps) {
        const Id seq = build(comp);
        if (!res.sequence) res.sequence = seq;
    }
    res.ok = res.sequence != 0;
    if (!res.ok) res.error = "The AAF's sequences could not be read";
    p.activeSequence = res.sequence;  // the first composition
    res.warnings.insert(res.warnings.end(), warnings.begin(), warnings.end());
    std::sort(res.warnings.begin(), res.warnings.end());
    res.warnings.erase(std::unique(res.warnings.begin(), res.warnings.end()), res.warnings.end());
    std::sort(res.offline.begin(), res.offline.end());
    res.offline.erase(std::unique(res.offline.begin(), res.offline.end()), res.offline.end());
    return res;
}

}  // namespace montage
