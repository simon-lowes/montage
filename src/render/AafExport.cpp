#include "AafExport.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <numeric>

#include "AvidMedia.h"
#include "audio/DialogueAlign.h"
#include "audio/ElasticAudio.h"
#include "audio/SpeechCleanup.h"
#include "core/Aaf.h"
#include "core/Automation.h"
#include "core/Effects.h"
#include "core/History.h"
#include "core/Interpretation.h"
#include "core/EditOps.h"
#include "core/Expression.h"
#include "media/Decoder.h"
#include "media/ImageSequence.h"
#include "media/Psd.h"
#include "media/MediaPool.h"

namespace montage {

namespace {

constexpr int kRate = 48000;

// Classes (AUIDs from the AAF object model).
const char* const kHeader = "0d010101-0101-2f00-060e-2b3402060101";
const char* const kContentStorage = "0d010101-0101-1800-060e-2b3402060101";
const char* const kDictionary = "0d010101-0101-2200-060e-2b3402060101";
const char* const kIdentification = "0d010101-0101-3000-060e-2b3402060101";
const char* const kCompositionMob = "0d010101-0101-3500-060e-2b3402060101";
const char* const kMasterMob = "0d010101-0101-3600-060e-2b3402060101";
const char* const kSourceMob = "0d010101-0101-3700-060e-2b3402060101";
const char* const kTimelineMobSlot = "0d010101-0101-3b00-060e-2b3402060101";
const char* const kSequence = "0d010101-0101-0f00-060e-2b3402060101";
const char* const kSourceClip = "0d010101-0101-1100-060e-2b3402060101";
const char* const kFiller = "0d010101-0101-0900-060e-2b3402060101";
const char* const kTimecode = "0d010101-0101-1400-060e-2b3402060101";
const char* const kTaggedValue = "0d010101-0101-3f00-060e-2b3402060101";
const char* const kTransition = "0d010101-0101-1700-060e-2b3402060101";
const char* const kOperationGroup = "0d010101-0101-0a00-060e-2b3402060101";
const char* const kConstantValue = "0d010101-0101-3d00-060e-2b3402060101";
const char* const kVaryingValue = "0d010101-0101-3e00-060e-2b3402060101";
const char* const kControlPoint = "0d010101-0101-1900-060e-2b3402060101";
const char* const kWaveDescriptor = "0d010101-0101-2c00-060e-2b3402060101";
const char* const kCdciDescriptor = "0d010101-0101-2800-060e-2b3402060101";
const char* const kImportDescriptor = "0d010101-0101-4a00-060e-2b3402060101";
const char* const kNetworkLocator = "0d010101-0101-3200-060e-2b3402060101";
const char* const kPcmDescriptor = "0d010101-0101-4800-060e-2b3402060101";
const char* const kTapeDescriptor = "0d010101-0101-2e00-060e-2b3402060101";
const char* const kDataDefinition = "0d010101-0101-1b00-060e-2b3402060101";
const char* const kContainerDefinition = "0d010101-0101-2000-060e-2b3402060101";
const char* const kOperationDefinition = "0d010101-0101-1c00-060e-2b3402060101";
const char* const kParameterDefinition = "0d010101-0101-1d00-060e-2b3402060101";
const char* const kInterpolationDefinition = "0d010101-0101-2100-060e-2b3402060101";

// Definitions.
const char* const kSound = "01030202-0200-0000-060e-2b3404010101";
const char* const kPicture = "01030202-0100-0000-060e-2b3404010101";
const char* const kTimecodeData = "01030201-0100-0000-060e-2b3404010101";
const char* const kContainerAAF = "4313b571-d8ba-11d2-809b-006008143e6f";
const char* const kContainerExternal = "4313b572-d8ba-11d2-809b-006008143e6f";
// MXF generic container ULs, as the OP-Atom files FFmpeg writes name them: VC-3 frame wrapped, and Broadcast Wave
// sound frame wrapped. And the VC-3 picture coding.
const char* const kContainerVc3 = "0d010301-0211-0100-060e-2b340401010a";
const char* const kContainerWav = "0d010301-0206-0100-060e-2b3404010101";
const char* const kVc3Coding = "04010202-7100-0000-060e-2b340401010a";
const char* const kVideoDissolve = "0c3bea40-fc05-11d2-8a29-0050040ef7d2";  // OperationDef_VideoDissolve
const char* const kSpeedControl = "9d2ea890-0968-11d3-8a38-0050040ef7d2";   // OperationDef_VideoSpeedControl
const char* const kSpeedRatio = "72559a80-24d7-11d3-8a50-0050040ef7d2";     // ParameterDef_SpeedRatio
const char* const kAudioGain = "9d2ea894-0968-11d3-8a38-0050040ef7d2";      // OperationDef_MonoAudioGain
const char* const kAudioDissolve = "0c3bea41-fc05-11d2-8a29-0050040ef7d2";  // OperationDef_MonoAudioDissolve
const char* const kAmplitude = "e4962321-2267-11d3-8a4c-0050040ef7d2";      // ParameterDef_Amplitude
const char* const kLinear = "5b6c85a4-0ede-11d3-80a9-006008143e6f";         // InterpolationDef_Linear
const char* const kConstant = "5b6c85a5-0ede-11d3-80a9-006008143e6f";       // InterpolationDef_Constant
const char* const kAudioPan = "9d2ea893-0968-11d3-8a38-0050040ef7d2";       // OperationDef_MonoAudioPan
const char* const kPan = "e4962322-2267-11d3-8a4c-0050040ef7d2";            // ParameterDef_Pan (0 left, 1/2 centre, 1 right)
const char* const kRationalType = "03010100-0000-0000-060e-2b3401040101";
const char* const kTopLevel = "0d010102-0101-0700-060e-2b3404010101";        // Usage_TopLevel
const char* const kOpPattern = "0d011201-0100-0000-060e-2b3404010105";
const char* const kMontageProduct = "6d6f6e74-6167-4500-8000-000000000001";

using Obj = std::unique_ptr<AafObject>;
Obj make(const char* cls) { return std::make_unique<AafObject>(cls); }

Obj definition(const char* cls, const char* id, const std::string& name, const std::string& description) {
    Obj d = make(cls);
    d->text(0x1b02, name).text(0x1b03, description).bytes(0x1b01, aafAuid(id));
    return d;
}

Obj component(const char* cls, int64_t length, const char* dataDef) {
    Obj c = make(cls);
    c->weak(0x0201, AafRefTable::DataDefinitions, 0x1b01, aafAuid(dataDef)).i64(0x0202, length);
    return c;
}
Obj soundComponent(const char* cls, int64_t length) { return component(cls, length, kSound); }

Obj sourceClip(int64_t length, int64_t start, const std::string& mobId, uint32_t slot, const char* dataDef = kSound) {
    Obj c = component(kSourceClip, length, dataDef);
    c->i64(0x1201, start).bytes(0x1101, mobId).u32(0x1102, slot);
    return c;
}

Obj timelineSlot(uint32_t id, const std::string& name, uint32_t physical, int32_t num, int32_t den, Obj segment) {
    Obj s = make(kTimelineMobSlot);
    s->u32(0x4801, id).text(0x4802, name);
    if (physical) s->u32(0x4804, physical);
    s->i64(0x4b02, 0).rational(0x4b01, num, den).strong(0x4803, "Segment", std::move(segment));
    return s;
}

Obj mob(const char* cls, const std::string& name, const std::string& id) {
    Obj m = make(cls);
    m->text(0x4402, name).bytes(0x4401, id).now(0x4405).now(0x4404);
    return m;
}

// A RIFF header with the "fmt " chunk: the WAVE descriptor's summary of the file.
std::string waveSummary(int channels, int bits) {
    std::string s = "RIFF";
    auto u32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) s += char((v >> (8 * i)) & 0xff);
    };
    auto u16 = [&](uint16_t v) {
        s += char(v & 0xff);
        s += char(v >> 8);
    };
    u32(4 + 8 + 16);
    s += "WAVEfmt ";
    u32(16);
    u16(1);
    u16(uint16_t(channels));
    u32(kRate);
    u32(uint32_t(kRate * channels * bits / 8));
    u16(uint16_t(channels * bits / 8));
    u16(uint16_t(bits));
    return s;
}

bool writeMono24(const std::string& path, const AudioBuffer& buf, int channel, std::string* error) {
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = "Cannot write " + path;
        return false;
    }
    const int64_t n = buf.frames();
    const uint32_t dataBytes = uint32_t(n * 3);
    std::string h = waveSummary(1, 24);
    auto put32 = [&](size_t at, uint32_t v) {
        for (int i = 0; i < 4; ++i) h[at + size_t(i)] = char((v >> (8 * i)) & 0xff);
    };
    put32(4, 36 + dataBytes);
    h += "data";
    h += std::string(4, '\0');
    put32(40, dataBytes);
    f.write(h.data(), qint64(h.size()));
    std::string chunk;
    chunk.reserve(3 * 65536);
    for (int64_t i = 0; i < n; ++i) {
        const float v = std::clamp(buf.samples[size_t(i) * 2 + size_t(channel)], -1.0f, 1.0f);
        const int32_t s = int32_t(std::lround(double(v) * 8388607.0));
        chunk += char(s & 0xff);
        chunk += char((s >> 8) & 0xff);
        chunk += char((s >> 16) & 0xff);
        if (chunk.size() >= 3 * 65536) {
            f.write(chunk.data(), qint64(chunk.size()));
            chunk.clear();
        }
    }
    f.write(chunk.data(), qint64(chunk.size()));
    return f.error() == QFile::NoError;
}

std::string safeName(std::string s) {
    for (char& c : s)
        if (std::string("/\\:*?\"<>|").find(c) != std::string::npos) c = '_';
    return s.empty() ? std::string("audio") : s;
}

// One source of sound: a media file, or a clip rendered to a file of its own.
struct Source {
    std::string name;
    std::vector<std::string> files;     // a mono WAV per channel
    std::vector<std::string> fileMobs;  // their source mobs
    std::string masterMob;
    int64_t samples = 0;
    double frames = 0;  // length in sequence frames
    // As OP-Atom files: each its own master clip and tape, as in the file; and the source's timecode (seconds) and tape.
    std::vector<std::string> masterMobs, tapeMobs;
    double timecode = -1;
    std::string reel;
};

// A picture file the composition links to: the camera original where it is, not copied.
struct Picture {
    std::string file, name, masterMob, fileMob;
    Rational rate{25, 1};  // its frame rate (the sequence's for a still)
    double seconds = 0;    // its length; 0 for a still (as long as wanted)
    double used = 0;       // seconds of it the composition reaches (a still's length)
    int width = 0, height = 0;
    double par = 1;           // pixel aspect Interpret Footage gives it (the width above is as shown, par included)
    double timecode = -1;     // its start timecode in seconds, -1 = none
    std::string tapeMob;      // the source it was recorded as, carrying that timecode
    // With Avid media: what is rendered to make it (its media, at `scale` seconds of the file per second of media
    // time; or one clip, baked), and the OP-Atom file it became (VC-3 at `depth` bits, 4:2:2 or 4:4:4).
    const MediaItem* media = nullptr;
    double scale = 1;
    const Clip* baked = nullptr;
    double head = 0, tail = 0;  // a baked clip's media beyond its ends (timeline frames)
    std::string layer;  // a multi-layer EXR's layer it shows
    bool vc3 = false;
    int depth = 8, subsampling = 2;
    std::string reel;      // the tape its timecode is from ("" = the file's name)
    int64_t tcStart = 0;   // an OP-Atom file's timecode in frames
};

// A video clip as placed: its extent with the handles a dissolve reaches into, and where in the file it starts.
struct PlacedPicture {
    const Clip* clip = nullptr;
    Picture* picture = nullptr;
    int64_t start = 0, end = 0;  // timeline frames
    double sourceStart = 0;      // the file's time at `start`, in sequence frames
    double ratio = 1;            // file frames per timeline frame (speed, and a conformed rate)
    int64_t dissolveCut = -1;    // with the clip before: the edit point, when they dissolve
    int64_t headUse = 0;         // frames of its own length the dissolve into it covers
    int64_t own = 0;             // its own length on the timeline, before any handles
};

// A clip as placed in the AAF sequence: its extent with the handles fades and crossfades reach into.
struct Placed {
    const Clip* clip = nullptr;
    Source* source = nullptr;
    int64_t start = 0, end = 0;  // timeline frames
    int64_t sourceStart = 0;     // source frame at `start`
    int64_t fadeIn = 0, fadeOut = 0;
    bool powerIn = true, powerOut = true;
    int64_t crossfadeCut = -1;   // with the clip before: the edit point, when they cross-fade
};

// A lane as AAF holds it: points (the operation's frames, AAF's value), held from each to the next (AAF's constant
// interpolation) or linear between them; `curved` where points were put between the keys to follow a curve.
struct Lane {
    bool held = false, curved = false;
    std::vector<std::pair<double, double>> points;
};

// The points that play a lane: `keys` (in order; `offset` frames added puts them in the operation's frames), its value
// at an operation frame as Montage plays it (`at`), that value as AAF's (`aaf`), and the AAF values close enough to
// stand for it (`band`). Held keys are written as they are; otherwise the keys, and between them, on whole frames, as
// few points as keep what AAF interpolates linearly within the band of what Montage plays.
Lane lanePoints(const std::vector<Keyframe>& keys, double offset, const std::function<double(double)>& at, const std::function<double(double)>& aaf,
                const std::function<std::pair<double, double>(double)>& band) {
    Lane out;
    if (keys.empty()) return out;
    const bool held = std::all_of(keys.begin(), keys.end() - 1, [](const Keyframe& k) { return k.interp == Interp::Hold; });
    if (held || keys.size() == 1) {
        out.held = true;
        for (const Keyframe& k : keys) out.points.emplace_back(k.time() + offset, aaf(at(k.time() + offset)));
        return out;
    }
    // The keys and every whole frame between them, the keys to be kept; and where a key holds to the next among keys
    // that do not (AAF holds a whole lane or none of it), its value kept to a thousandth of a frame before the next,
    // so that the jump is a step of a sample or two.
    std::vector<std::pair<double, bool>> ts;
    for (const Keyframe& k : keys) ts.emplace_back(k.time() + offset, true);
    for (size_t i = 0; i + 1 < keys.size(); ++i)
        if (keys[i].interp == Interp::Hold && keys[i + 1].time() - keys[i].time() > 0.002) ts.emplace_back(keys[i + 1].time() - 0.001 + offset, true);
    for (double f = std::ceil(keys.front().time() + offset); f < keys.back().time() + offset; f += 1) ts.emplace_back(f, false);
    std::sort(ts.begin(), ts.end());
    std::vector<std::pair<double, bool>> uniq;
    for (const auto& t : ts) {
        if (!uniq.empty() && std::fabs(uniq.back().first - t.first) < 1e-9) uniq.back().second = uniq.back().second || t.second;
        else uniq.push_back(t);
    }
    std::vector<double> v(uniq.size()), a(uniq.size());
    for (size_t i = 0; i < uniq.size(); ++i) {
        v[i] = at(uniq[i].first);
        a[i] = aaf(v[i]);
    }
    // From each point kept, as far on as a straight line stays within the band of every point it passes (the slopes
    // that do narrowing as it goes), and never past a key.
    size_t i = 0;
    out.points.emplace_back(uniq[0].first, a[0]);
    while (i + 1 < uniq.size()) {
        double lo = -std::numeric_limits<double>::infinity(), hi = std::numeric_limits<double>::infinity();
        size_t best = i + 1;
        for (size_t j = i + 1; j < uniq.size(); ++j) {
            const double dt = std::max(1e-12, uniq[j].first - uniq[i].first);
            const double slope = (a[j] - a[i]) / dt;
            if (j > i + 1 && (slope < lo || slope > hi)) break;
            best = j;
            if (uniq[j].second) break;  // (a key is kept)
            const auto [bl, bh] = band(v[j]);
            lo = std::max(lo, (bl - a[i]) / dt);
            hi = std::min(hi, (bh - a[i]) / dt);
            if (lo > hi) break;
        }
        out.points.emplace_back(uniq[best].first, a[best]);
        i = best;
    }
    // (curved where points other than the keys were needed)
    out.curved = out.points.size() > keys.size();
    return out;
}

// AAF's gain (an amplitude) and pan (0 left to 1 right) from Montage's dB and -1..1.
// The AAF values that stand for Montage's: gain within 0.003 dB, pan within a 5000th of its travel.
double amplitudeOf(double db) { return std::pow(10.0, std::max(-60.0, db) / 20); }
std::pair<double, double> gainBand(double db) { return {amplitudeOf(db - 0.003), amplitudeOf(db + 0.003)}; }
double panOf(double pan) { return (std::clamp(pan, -1.0, 1.0) + 1) / 2; }
std::pair<double, double> panBand(double pan) { return {panOf(pan) - 0.0002, panOf(pan) + 0.0002}; }

// The part of a lane over an operation `length` frames long: points before its start or after its end replaced by its
// value there.
Lane within(Lane lane, int64_t length) {
    const auto valueAt = [&](double t) {
        const auto& ps = lane.points;
        if (t <= ps.front().first) return ps.front().second;
        for (size_t i = 0; i + 1 < ps.size(); ++i)
            if (t < ps[i + 1].first) {
                if (lane.held) return ps[i].second;
                const double u = (t - ps[i].first) / std::max(1e-12, ps[i + 1].first - ps[i].first);
                return ps[i].second + (ps[i + 1].second - ps[i].second) * u;
            }
        return ps.back().second;
    };
    if (lane.points.empty()) return lane;
    const double end = double(std::max<int64_t>(0, length));
    std::vector<std::pair<double, double>> in;
    if (lane.points.front().first < 0) in.emplace_back(0.0, valueAt(0));
    for (const auto& p : lane.points)
        if (p.first >= 0 && p.first <= end) in.push_back(p);
    if (lane.points.back().first > end) in.emplace_back(end, valueAt(end));
    if (in.empty()) in.emplace_back(0.0, valueAt(0));
    lane.points = std::move(in);
    return lane;
}

// A lane as a parameter of an operation `length` frames long: a constant value, or a varying one with its points'
// times as fractions of that length (a thousandth of a frame apart at least).
Obj laneParameter(const char* parameterDef, Lane lane, int64_t length) {
    lane = within(std::move(lane), length);
    if (lane.points.empty()) return nullptr;
    const auto value = [](double v) { return int32_t(std::llround(v * 1000000)); };
    if (lane.points.size() == 1) {
        Obj c = make(kConstantValue);
        c->bytes(0x4c01, aafAuid(parameterDef)).indirectRational(0x4d01, value(lane.points.front().second), 1000000);
        return c;
    }
    Obj v = make(kVaryingValue);
    v->bytes(0x4c01, aafAuid(parameterDef)).weak(0x4e01, AafRefTable::InterpolationDefinitions, 0x1b01, aafAuid(lane.held ? kConstant : kLinear));
    const int64_t scale = std::clamp<int64_t>(int64_t(2000000000) / std::max<int64_t>(1, length), 1, 1000);
    const int64_t den = std::max<int64_t>(1, length) * scale;
    for (const auto& [t, x] : lane.points) {
        const int64_t num = std::clamp<int64_t>(std::llround(t * double(scale)), 0, den);
        Obj cp = make(kControlPoint);
        cp->rational(0x1a03, int32_t(num), int32_t(den)).indirectRational(0x1a02, value(x), 1000000);
        v->add(0x4e02, "PointList", std::move(cp));
    }
    return v;
}

// The keys a lane is written from: a setting's own, or with an expression, its keys and the clip's ends, linear (the
// lane then follows what the expression gives at every frame between them, as it does a curve).
std::vector<Keyframe> laneKeys(const Param& q, int64_t offset, int64_t length) {
    if (q.expr.empty()) return q.keys;
    Param anchors;
    for (const Keyframe& k : q.keys) anchors.addKeyAt(k.time(), k.v);
    for (const double f : {double(-offset), double(length - offset)})
        if (!anchors.keyAt(FrameTime(f))) anchors.addKey(FrameTime(f), q.atTime(f));
    return anchors.keys;
}

// A clip's gain over an operation from `offset` frames before the clip for `length` frames (`extra` dB on top at each
// clip frame: a track's volume baked in); null when it is 0 dB throughout. An expression's values are carried as a
// curve's are (the clip's own expression scope set by the caller).
Obj gainParameter(const Clip& c, int64_t offset, int64_t length, int* curves, const std::function<double(double)>& extra = {}) {
    auto it = c.audio.params.find("gain_db");
    const Param* gp = it == c.audio.params.end() ? nullptr : &it->second;
    if (extra) {
        // (baked: the two together every frame of the clip, as points where AAF's linear amplitude would miss them)
        Param both;
        for (int64_t f = -offset; f <= length - offset; ++f) both.addKey(FrameTime(f), (gp ? gp->atTime(double(f)) : 0.0) + extra(double(f)));
        if (gp)
            for (const Keyframe& k : gp->keys)
                if (k.sub > 0) both.addKeyAt(k.time(), gp->atTime(k.time()) + extra(k.time()));
        thinKeys(both.keys, 0.0005);
        if (std::all_of(both.keys.begin(), both.keys.end(), [](const Keyframe& k) { return std::fabs(k.v) < 0.01; })) return nullptr;
        const Lane lane = lanePoints(both.keys, double(offset), [&](double f) { return both.atTime(f - double(offset)); }, amplitudeOf, gainBand);
        return laneParameter(kAmplitude, lane, length);
    }
    if (!gp) return nullptr;
    if (!gp->varies()) {
        if (std::fabs(gp->value) < 0.01) return nullptr;
        return laneParameter(kAmplitude, Lane{true, false, {{0.0, amplitudeOf(gp->value)}}}, length);
    }
    const Lane lane = lanePoints(laneKeys(*gp, offset, length), double(offset), [&](double f) { return gp->atTime(f - double(offset)); }, amplitudeOf, gainBand);
    if (lane.curved && curves) ++*curves;
    return laneParameter(kAmplitude, lane, length);
}

// A clip's pan, the same way; null when it is centred throughout.
Obj panParameter(const Clip& c, int64_t offset, int64_t length, int* curves) {
    auto it = c.audio.params.find("pan");
    if (it == c.audio.params.end()) return nullptr;
    const Param& pp = it->second;
    if (!pp.varies()) {
        if (std::fabs(pp.value) < 1e-4) return nullptr;
        return laneParameter(kPan, Lane{true, false, {{0.0, panOf(pp.value)}}}, length);
    }
    const Lane lane = lanePoints(laneKeys(pp, offset, length), double(offset), [&](double f) { return pp.atTime(f - double(offset)); }, panOf, panBand);
    if (lane.curved && curves) ++*curves;
    return laneParameter(kPan, lane, length);
}

// An operation over `input` (`length` frames) with one parameter.
Obj operation(const char* operationDef, const char* parameterDef, int64_t length, Obj input, Obj parameter, const char* dataDef = nullptr) {
    Obj op = dataDef ? component(kOperationGroup, length, dataDef) : soundComponent(kOperationGroup, length);
    op->weak(0x0b01, AafRefTable::OperationDefinitions, 0x1b01, aafAuid(operationDef))
        .add(0x0b02, "InputSegments", std::move(input))
        .addToSet(0x0b03, "Parameters", 0x1b01, aafAuid(parameterDef), std::move(parameter));
    return op;
}

}  // namespace

namespace {

// A clip's whole source through its source effects (warp markers and pitch edits among them), as the mixer plays it.
AudioBufferPtr warpedSource(const Project& p, const Clip& c, int rate) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m) return nullptr;
    const std::string key = audioKey(m->path, c.channels);
    AudioBufferPtr sound = MediaPool::instance().audio(key, rate);
    if (!sound || sound->cutShort) return nullptr;
    std::vector<const Effect*> fx;
    for (const Effect& e : c.effects)
        if (e.enabled && isSourceAudioEffect(e.type) && dialogueAlignmentApplies(e, c) && bandwidthExtensionApplies(e, c)) fx.push_back(&e);
    std::deque<Effect> resolved;
    resolveElasticMembers(p, fx, resolved);
    AudioBufferPtr played = fx.empty() ? sound : cleanedAudio(key, sound, fx, true);
    return played ? played : sound;
}

}  // namespace

bool exportAaf(const Project& p, const Sequence& seq, const std::string& path, AafExportResult* result,
               const ExportProgress& progress, const std::atomic<bool>* cancel, std::string* error, const AafExportOptions& options) {
    AafExportResult res;
    const double fps = seq.fpsValue();
    const Rational seqRate = seq.fps.valid() ? seq.fps : Rational{30, 1};
    const QFileInfo out(QString::fromStdString(path));
    const AafAvidMedia& avid = options.avid;
    // A new numbered folder for Avid media, gone again if the export fails.
    struct Cleanup {
        QString dir;
        std::vector<std::string> made;  // the folders above it made for it
        bool keep = false;
        ~Cleanup() {
            if (keep || dir.isEmpty()) return;
            QDir(dir).removeRecursively();
            for (auto it = made.rbegin(); it != made.rend(); ++it) QDir().rmdir(QString::fromStdString(*it));
        }
    } cleanup;
    QString mediaDir;
    if (avid.enabled) {
        if (const std::string why = avidCodecProblem(avid.codec, seq.width, seq.height, fps); !why.empty()) {
            if (error) *error = why;
            return false;
        }
        const std::string folder = avidMediaFolder(avid.drive.empty() ? out.absolutePath().toStdString() : avid.drive, error, &cleanup.made);
        if (folder.empty()) return false;
        mediaDir = cleanup.dir = QString::fromStdString(folder);
        res.mediaFolder = folder;
    } else {
        mediaDir = out.absolutePath() + "/" + out.completeBaseName() + " Media";
        if (!QDir().mkpath(mediaDir)) {
            if (error) *error = "Cannot make " + mediaDir.toStdString();
            return false;
        }
    }
    auto cancelled = [&] {
        if (cancel && cancel->load()) {
            if (error) *error = "Cancelled";
            return true;
        }
        return false;
    };

    // The clips, and the sources they need.
    std::map<std::string, Source> sources;
    std::map<Id, std::string> sourceOf;  // clip -> source key
    std::vector<const Track*> tracks;
    for (const Track& t : seq.audioTracks) {
        if (t.muted) continue;
        bool any = false;
        for (const Clip& c : t.clips) {
            const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
            if (!c.enabled || !m || (!m->hasAudio && m->kind != MediaKind::Sequence)) continue;
            // (rendered too: a sound placed to the sample, whose partial first and last frames the AAF's frame-rate
            // timeline cannot say are silent)
            const bool render = m->kind == MediaKind::Sequence || std::fabs(c.speed - 1) > 1e-9 || c.reverse || c.ramped() || c.head > 0 || c.tail > 0;
            // Warp markers and pitch edits (audio/ElasticAudio.h): the whole source as they make it, so the clip keeps
            // its handles.
            const bool warped = !render && std::any_of(c.effects.begin(), c.effects.end(), [](const Effect& e) {
                return e.enabled && (e.type == "elastic_audio" || e.type == "pitch_contour");
            });
            const std::string key = render ? "clip:" + std::to_string(c.id) : warped ? "warped:" + std::to_string(c.id) : audioKey(m->path, c.channels);
            sourceOf[c.id] = key;
            Source& s = sources[key];
            if (s.name.empty() && !render && m->timecode >= 0) {
                s.timecode = m->timecode;
                s.reel = QFileInfo(QString::fromStdString(uninterpretedPath(m->path))).completeBaseName().toStdString();
            }
            if (s.name.empty()) {
                s.name = render ? (c.name.empty() ? "Clip" : c.name) + " (rendered)" : QFileInfo(QString::fromStdString(uninterpretedPath(m->path))).completeBaseName().toStdString();
                if (warped) s.name += " (warped " + std::to_string(c.id) + ")";
                if (!render && !c.channels.empty()) {
                    s.name += " ch";
                    for (size_t i = 0; i < c.channels.size(); ++i) s.name += (i ? "+" : " ") + std::to_string(c.channels[i] + 1);
                }
            }
            any = true;
        }
        if (any) tracks.push_back(&t);
    }

    // The picture: each video clip linked to the file it plays, where it is.
    std::map<std::string, Picture> pictures;  // by file
    struct PictureTrack {
        const Track* track = nullptr;
        std::vector<PlacedPicture> clips;
    };
    std::vector<PictureTrack> pictureTracks;
    if (options.picture) {
        int skipped = 0, motion = 0, notDissolve = 0, fades = 0, shortened = 0, overBlack = 0;
        for (const Track& t : seq.videoTracks) {
            if (t.muted) continue;
            PictureTrack pt;
            pt.track = &t;
            std::map<Id, size_t> at;  // clip -> its place in pt.clips
            for (const Clip& c : t.clips) {
                if (!c.enabled) continue;
                const MediaItem* m = c.mediaId && !c.isGenerator() ? p.findMedia(c.mediaId) : nullptr;
                const std::string file = m ? uninterpretedPath(m->path) : std::string();
                std::string psd;
                int layer = 0;
                if (avid.enabled && avid.bake) {
                    // Baked: the clip rendered as it plays, so anything with a picture.
                    if (c.duration <= 0 || (!c.isGenerator() && (!m || m->kind == MediaKind::Audio))) {
                        ++skipped;
                        continue;
                    }
                    Picture& pic = pictures["clip:" + std::to_string(c.id)];
                    pic.baked = &c;
                    pic.media = m;
                    pic.name = !c.name.empty() ? c.name : m ? m->name : std::string("Clip");
                    pic.rate = seq.fps.valid() ? seq.fps : Rational{30, 1};
                    // The media beyond the clip's ends, for handles and dissolves: none for a ramped or reversed clip,
                    // as much as wanted of a still or a generated picture; none at an end it animates in or out at
                    // (the animation is timed from the clip's ends).
                    if (!c.reverse && !c.ramped()) {
                        const double speed = std::max(1e-6, std::fabs(c.speed));
                        if (!m || m->kind == MediaKind::Image || m->duration <= 0) {
                            pic.head = pic.tail = 1e6;
                        } else {
                            pic.head = std::floor(std::max(0.0, c.sourceIn) / speed + 1e-6);
                            pic.tail = std::max(0.0, std::floor((m->duration * fps - c.sourceIn - double(c.duration) * speed) / speed + 1e-6));
                        }
                    }
                    if (!c.animIn.type.empty()) pic.head = 0;
                    if (!c.animOut.type.empty()) pic.tail = 0;
                    if (&t != &seq.videoTracks.front()) ++overBlack;
                    pic.seconds = (pic.head + double(c.duration) + pic.tail) / fps;
                    PlacedPicture pc;
                    pc.clip = &c;
                    pc.picture = &pic;
                    pc.start = c.start;
                    pc.end = c.end();
                    pc.sourceStart = pic.head;
                    pc.own = pc.end - pc.start;
                    at[c.id] = pt.clips.size();
                    pt.clips.push_back(pc);
                    continue;
                }
                // Linked, the files themselves; with Avid media left off, rendered from any picture media.
                if (!m || (m->kind != MediaKind::Video && m->kind != MediaKind::Image) || file.empty() ||
                    (!avid.enabled && (isImageSequencePath(file) || parsePsdLayerPath(file, psd, layer)))) {
                    ++skipped;
                    continue;
                }
                const Interpretation in = interpretationOf(*m);
                const double ts = in.timeScale();  // seconds of the file per second of media time
                Picture& pic = pictures[avid.enabled ? "media:" + std::to_string(m->id) + ":" + c.layer : file];
                if (pic.file.empty()) {
                    pic.file = file;
                    pic.name = m->name.empty() ? QFileInfo(QString::fromStdString(file)).completeBaseName().toStdString() : m->name;
                    const Rational own = in.conformed() ? in.fileFps : m->fps;
                    const bool still = m->kind == MediaKind::Image || m->duration <= 0;
                    pic.rate = still || !own.valid() ? (seq.fps.valid() ? seq.fps : Rational{30, 1}) : own;
                    pic.seconds = still ? 0 : m->duration * ts;
                    pic.width = m->width > 0 ? m->width : seq.width;
                    pic.height = m->height > 0 ? m->height : seq.height;
                    pic.par = in.par > 0 ? in.par : 1;
                    pic.timecode = still ? -1 : m->timecode;
                    if (avid.enabled) {  // its mobs come with the files rendered from it
                        pic.media = m;
                        pic.scale = ts;
                        pic.layer = c.layer;
                    } else {
                        pic.masterMob = aafNewMobId();
                        pic.fileMob = aafNewMobId();
                        if (pic.timecode >= 0) pic.tapeMob = aafNewMobId();
                    }
                }
                PlacedPicture pc;
                pc.clip = &c;
                pc.picture = &pic;
                pc.start = c.start;
                pc.end = c.end();
                // AAF carries a constant speed; a ramp plays at its average and a reversed clip forwards, from its
                // first frame in the file (its source In).
                if (c.reverse) ++motion;
                const double speed = c.ramped() ? c.sourceExtent() / std::max<double>(1, double(c.duration)) : c.speed;
                pc.ratio = std::max(1e-6, std::fabs(speed)) * ts;
                pc.sourceStart = std::max(0.0, c.sourceIn) * ts;
                if (pic.seconds <= 0) pc.sourceStart += 60 * fps;  // a still: any frame is the picture, so room for handles
                // Never past the end of the file.
                if (pic.seconds > 0) {
                    const double room = (pic.seconds * fps - pc.sourceStart) / pc.ratio;
                    if (double(pc.end - pc.start) > room + 1e-6) pc.end = pc.start + std::max<int64_t>(1, int64_t(std::floor(room + 1e-6)));
                }
                pc.own = pc.end - pc.start;
                at[c.id] = pt.clips.size();
                pt.clips.push_back(pc);
            }
            // Dissolves between two carried clips that meet: each reaches into the other's handles as far as the
            // media allows, around the edit, and no further into a clip than the dissolve at its other end leaves
            // (AAF's transitions may not overlap). In timeline order, so each clip's head is settled before its tail.
            std::vector<const Transition*> order;
            for (const Transition& tr : t.transitions) order.push_back(&tr);
            auto edge = [&](const Transition* tr) {
                FrameTime a = 0, b = 0;
                edit::transitionRange(t, *tr, a, b);
                return a;
            };
            std::sort(order.begin(), order.end(), [&](const Transition* x, const Transition* y) { return edge(x) < edge(y); });
            for (const Transition* trp : order) {
                const Transition& tr = *trp;
                FrameTime a, b;
                if (!edit::transitionRange(t, tr, a, b)) continue;
                if (!tr.clipA || !tr.clipB) {
                    ++fades;
                    continue;
                }
                const auto ia = at.find(tr.clipA), ib = at.find(tr.clipB);
                if (ia == at.end() || ib == at.end()) continue;
                PlacedPicture& pa = pt.clips[ia->second];
                PlacedPicture& pb = pt.clips[ib->second];
                if (pa.end != pb.start) continue;
                const FrameTime cut = pb.start;
                const int64_t preroll = int64_t(std::floor(pb.sourceStart / pb.ratio + 1e-6));
                int64_t postroll = std::numeric_limits<int64_t>::max();
                if (pa.picture->seconds > 0) {
                    const double used = pa.sourceStart + double(pa.end - pa.start) * pa.ratio;
                    postroll = int64_t(std::floor((pa.picture->seconds * fps - used) / pa.ratio + 1e-6));
                }
                const int64_t before = std::max<int64_t>(0, std::min<int64_t>({cut - a, preroll, pa.own - pa.headUse}));
                const int64_t after = std::max<int64_t>(0, std::min<int64_t>({b - cut, postroll, pb.own}));
                if (before < cut - a || after < b - cut) ++shortened;
                if (before + after <= 0) continue;
                if (tr.type != "cross_dissolve") ++notDissolve;
                pa.end += after;
                pb.start -= before;
                pb.sourceStart -= double(before) * pb.ratio;
                pb.dissolveCut = cut;
                pb.headUse = after;
            }
            std::sort(pt.clips.begin(), pt.clips.end(), [](const PlacedPicture& x, const PlacedPicture& y) { return x.start < y.start; });
            if (!pt.clips.empty()) pictureTracks.push_back(std::move(pt));
        }
        if (skipped)
            res.warnings.push_back(std::to_string(skipped) +
                                   (!avid.enabled ? " video clip(s) are not linked: titles, generated clips, nested sequences, image sequences and Photoshop layers leave gaps in the picture"
                                    : !avid.bake  ? " video clip(s) are not carried: titles, generated clips and nested sequences leave gaps in the picture (bake effects in to bring them)"
                                                  : " video clip(s) without a picture are not carried"));
        if (overBlack)
            res.warnings.push_back(std::to_string(overBlack) + " clip(s) above V1 were baked over black (the media has no transparency): titles and "
                                   "pictures in pictures there cover the tracks below");
        if (motion) res.warnings.push_back(std::to_string(motion) + " reversed video clip(s) play forwards in the AAF");
        if (notDissolve) res.warnings.push_back(std::to_string(notDissolve) + " video transition(s) became dissolves");
        if (fades) res.warnings.push_back(std::to_string(fades) + " fade(s) to or from black are not carried");
        if (shortened) res.warnings.push_back(std::to_string(shortened) + " dissolve(s) were shortened or cut: not enough media beyond the edit");
    }
    if (tracks.empty() && pictureTracks.empty()) {
        QDir().rmdir(mediaDir);
        if (error) *error = "There is nothing on the timeline to export";
        return false;
    }

    // Each source as mono 24-bit WAVs (OP-Atom files for Media Composer, their package IDs the mobs').
    std::map<std::string, int> usedNames;
    size_t done = 0;
    const double soundShare = avid.enabled && !pictureTracks.empty() ? 0.2 : 0.9;
    for (auto& [key, s] : sources) {
        if (cancelled()) return false;
        std::vector<int> picked;  // the channels a clip plays, if it chose some
        const bool warped = key.rfind("warped:", 0) == 0;
        std::string from = key.rfind("clip:", 0) == 0 || warped ? key : audioKeyFile(key, &picked);
        std::string temp;
        if (key.rfind("clip:", 0) == 0) {
            const Id clip = Id(std::stoull(key.substr(5)));
            temp = (mediaDir + "/.render-" + QString::number(clip) + ".wav").toStdString();
            if (!renderClipAudio(p, seq, clip, temp, error)) return false;
            from = temp;
        }
        AudioBufferPtr buf;
        if (warped) {
            const Clip* c = edit::clipById(seq, Id(std::stoull(key.substr(7))));
            buf = c ? warpedSource(p, *c, kRate) : nullptr;
            if (!buf) {
                if (error) *error = "Cannot read the sound of " + s.name;
                return false;
            }
            picked = c->channels;
            // The pool plays a mono file as two equal channels: one file, as for the clip unwarped.
            const MediaItem* m = c->mediaId ? p.findMedia(c->mediaId) : nullptr;
            MediaItem probe;
            if (picked.empty() && m && probeMedia(m->path, probe) && probe.channels == 1) picked = {0};
            if (buf->channels == 1 && picked.size() != 1) picked = {0};
        } else {
            // A mono file as its one channel (as the pool plays it), not upmixed to two at -3 dB and one of those written.
            MediaItem probe;
            if (picked.empty() && temp.empty() && probeMedia(from, probe) && probe.channels == 1) picked = {0};
            buf = decodeAudio(from, kRate, error, nullptr, picked);
        }
        if (!temp.empty()) QFile::remove(QString::fromStdString(temp));
        if (!buf) return false;
        const int channels = picked.size() == 1 ? 1 : 2;
        s.samples = buf->frames();
        s.frames = double(s.samples) * fps / kRate;
        std::string base = safeName(s.name);
        if (usedNames[base]++) base += " " + std::to_string(usedNames[base]);
        for (int ch = 0; ch < channels; ++ch) {
            const std::string file = (mediaDir + "/" + QString::fromStdString(base) + (channels == 1 ? "" : ch == 0 ? " L" : " R") +
                                      (avid.enabled ? ".mxf" : ".wav"))
                                         .toStdString();
            if (avid.enabled) {
                OpAtomFile made;
                const std::string tc = formatTimecode(FrameTime(std::llround(std::max(0.0, s.timecode) * fps)), seqRate, false);
                if (!writeOpAtomSound(file, *buf, ch, seqRate, tc, s.name, s.reel, error) || !readOpAtom(file, made, error)) return false;
                if (made.materialPackage.empty() || made.filePackage.empty()) {
                    if (error) *error = file + " has no package IDs";
                    return false;
                }
                s.masterMobs.push_back(made.materialPackage);
                s.fileMobs.push_back(made.filePackage);
                s.tapeMobs.push_back(made.tapePackage);
            } else if (!writeMono24(file, *buf, ch, error)) {
                return false;
            }
            s.files.push_back(file);
            res.mediaFiles.push_back(file);
        }
        ++done;
        if (progress) progress(soundShare * double(done) / double(sources.size()), 0);
    }

    // With Avid media, the picture as OP-Atom files: each source's used stretches with their handles, or each clip
    // rendered through its effects (baked), the clips pointed into them.
    if (avid.enabled && !pictureTracks.empty()) {
        std::string profile, pixFmt;
        int64_t bitrate = 0;
        avidCodecSettings(avid.codec, fps, profile, pixFmt, bitrate);
        const int handles = std::max(0, avid.handles);
        const Rational rate = seq.fps.valid() ? seq.fps : Rational{30, 1};
        struct Job {
            Picture* from = nullptr;
            Clip clip;              // what is rendered, from frame 0
            double first = 0;       // left off: the media time (sequence frames) at its first frame
            FrameTime head = 0;     // baked: the frames before the clip's own first
            double timecode = -1;   // seconds
            std::vector<PlacedPicture*> uses;
        };
        std::vector<Job> jobs;
        std::vector<std::pair<Picture*, std::vector<PlacedPicture*>>> uses;  // in the order the cut first uses them
        for (PictureTrack& pt : pictureTracks)
            for (PlacedPicture& pc : pt.clips) {
                auto it = std::find_if(uses.begin(), uses.end(), [&](const auto& u) { return u.first == pc.picture; });
                if (it == uses.end()) it = uses.insert(uses.end(), {pc.picture, {}});
                it->second.push_back(&pc);
            }
        for (auto& [pic, placed] : uses) {
            if (pic->baked) {
                PlacedPicture& pc = *placed.front();
                const Clip& c = *pic->baked;
                Job job;
                job.from = pic;
                const FrameTime head = FrameTime(std::min(pic->head, double(std::max<FrameTime>(handles, c.start - pc.start))));
                const FrameTime tail = FrameTime(std::min(pic->tail, double(std::max<FrameTime>(handles, pc.end - c.end()))));
                job.clip = c;
                job.clip.start = 0;
                job.clip.linkGroup = 0;
                job.clip.blendMode = "normal";
                const bool timed = pic->media && pic->media->kind != MediaKind::Image && pic->media->duration > 0;
                if (timed) job.clip.sourceIn -= double(head) * job.clip.speed;
                job.clip.duration += head + tail;
                edit::shiftKeyframes(job.clip, head);
                job.head = head;
                if (timed && pic->media->kind == MediaKind::Video && pic->media->timecode >= 0 && !c.reverse && !c.ramped())
                    job.timecode = pic->media->timecode + job.clip.sourceIn / fps * interpretationOf(*pic->media).timeScale();
                job.uses = placed;
                jobs.push_back(std::move(job));
                continue;
            }
            // Left off: the stretches of the media its clips reach, with handles, merged where they meet.
            const bool still = pic->seconds <= 0;
            const double frames = still ? 1e12 : std::floor(pic->media->duration * fps + 1e-6);
            struct Stretch {
                double lo, hi;
                std::vector<PlacedPicture*> uses;
            };
            std::vector<Stretch> stretches;
            for (PlacedPicture* pc : placed) {
                const double m0 = pc->sourceStart / pic->scale, m1 = m0 + double(pc->end - pc->start) * pc->ratio / pic->scale;
                const double lo = std::max(0.0, std::floor(m0 + 1e-6) - handles);
                const double hi = std::max(lo + 1, std::min(frames, std::ceil(m1 - 1e-6) + handles));
                stretches.push_back({lo, std::max(hi, std::ceil(m1 - 1e-6)), {pc}});
            }
            std::sort(stretches.begin(), stretches.end(), [](const Stretch& a, const Stretch& b) { return a.lo < b.lo; });
            std::vector<Stretch> merged;
            for (Stretch& st : stretches) {
                if (!merged.empty() && st.lo <= merged.back().hi) {
                    merged.back().hi = std::max(merged.back().hi, st.hi);
                    merged.back().uses.insert(merged.back().uses.end(), st.uses.begin(), st.uses.end());
                } else {
                    merged.push_back(std::move(st));
                }
            }
            for (Stretch& st : merged) {
                Job job;
                job.from = pic;
                const Id id = Id(0x7f000000) + Id(4 * jobs.size());  // its own, apart from the project's, for the renderer's caches
                job.clip.id = id;
                job.clip.mediaId = pic->media->id;
                job.clip.name = pic->name;
                job.clip.duration = FrameTime(st.hi - st.lo);
                job.clip.sourceIn = still ? 0 : st.lo;
                job.clip.motion = makeEffect("transform", id + 1);
                job.clip.audio = makeEffect("volume", id + 2);
                job.clip.timing = makeEffect("time", id + 3);
                job.clip.layer = pic->layer;
                job.first = st.lo;
                if (!still && pic->timecode >= 0) job.timecode = pic->timecode + st.lo / fps * pic->scale;
                job.uses = std::move(st.uses);
                jobs.push_back(std::move(job));
            }
        }
        for (size_t j = 0; j < jobs.size(); ++j) {
            if (cancelled()) return false;
            Job& job = jobs[j];
            Picture& from = *job.from;
            std::string base = safeName(from.name);
            if (usedNames[base]++) base += " " + std::to_string(usedNames[base]);
            const std::string file = (mediaDir + "/" + QString::fromStdString(base) + " V.mxf").toStdString();
            const std::string source = !from.file.empty()                                   ? from.file
                                       : from.media && from.media->kind != MediaKind::Sequence ? uninterpretedPath(from.media->path)
                                                                                               : std::string();
            const std::string reel = source.empty() ? std::string() : QFileInfo(QString::fromStdString(source)).completeBaseName().toStdString();
            Sequence alone = seq;
            alone.videoTracks.assign(1, Track{});
            alone.videoTracks[0].kind = TrackKind::Video;
            alone.videoTracks[0].clips.push_back(job.clip);
            alone.audioTracks.clear();
            alone.buses.clear();
            alone.captionTracks.clear();
            alone.markers.clear();
            ExportSettings st;
            st.path = file;
            st.format = "mxf_opatom";
            st.videoCodec = "dnxhd";
            st.profile = profile;
            st.pixFmt = pixFmt;
            st.videoBitrate = bitrate;
            st.audioCodec = "none";
            st.smartRender = false;
            st.chapters = false;
            st.in = 0;
            st.out = job.clip.duration;
            const FrameTime tcStart = FrameTime(std::llround(std::max(0.0, job.timecode) * fps));
            st.startTimecode = formatTimecode(tcStart, rate, false);
            st.formatMetadata["material_package_name"] = from.name;
            if (!reel.empty()) st.formatMetadata["reel_name"] = reel;
            const double share = (0.95 - soundShare) / double(jobs.size());
            const ExportProgress step = [&](double f, double eta) {
                if (progress) progress(soundShare + share * (double(j) + f), eta);
            };
            if (!exportSequence(p, alone, st, step, cancel, error)) return false;
            OpAtomFile made;
            if (!readOpAtom(file, made, error)) return false;
            if (made.materialPackage.empty() || made.filePackage.empty()) {
                if (error) *error = file + " has no package IDs";
                return false;
            }
            Picture& pic = pictures[file];
            pic.file = file;
            pic.name = from.name;
            pic.masterMob = made.materialPackage;
            pic.fileMob = made.filePackage;
            pic.rate = rate;
            pic.seconds = double(made.length) / rate.toDouble();
            pic.width = seq.width;
            pic.height = seq.height;
            pic.timecode = job.timecode;
            pic.tapeMob = made.tapePackage;
            pic.reel = reel;
            pic.tcStart = tcStart;
            pic.vc3 = true;
            pic.depth = pixFmt.find("10") != std::string::npos ? 10 : 8;
            pic.subsampling = pixFmt.rfind("yuv444", 0) == 0 ? 1 : 2;
            res.mediaFiles.push_back(file);
            for (PlacedPicture* pc : job.uses) {
                pc->picture = &pic;
                if (from.baked) {
                    pc->sourceStart = double(pc->start - (from.baked->start - job.head));
                    pc->ratio = 1;
                } else {
                    pc->sourceStart = pc->sourceStart / from.scale - job.first;
                    pc->ratio /= from.scale;
                }
            }
        }
    }

    // Dictionary.
    Obj dict = make(kDictionary);
    dict->addToSet(0x2605, "DataDefinitions", 0x1b01, aafAuid(kSound), definition(kDataDefinition, kSound, "DataDef_Sound", "Sound data"));
    dict->addToSet(0x2605, "DataDefinitions", 0x1b01, aafAuid(kTimecodeData),
                   definition(kDataDefinition, kTimecodeData, "DataDef_Timecode", "Timecode data"));
    dict->addToSet(0x2608, "ContainerDefinitions", 0x1b01, aafAuid(kContainerAAF), definition(kContainerDefinition, kContainerAAF, "ContainerDef_AAF", ""));
    if (avid.enabled) {
        dict->addToSet(0x2608, "ContainerDefinitions", 0x1b01, aafAuid(kContainerVc3),
                       definition(kContainerDefinition, kContainerVc3, "MXF-GC Frame-wrapped VC-3 Pictures", ""));
        dict->addToSet(0x2608, "ContainerDefinitions", 0x1b01, aafAuid(kContainerWav),
                       definition(kContainerDefinition, kContainerWav, "MXF-GC Frame-wrapped Broadcast Wave audio data", ""));
    }
    if (!pictureTracks.empty()) {
        dict->addToSet(0x2605, "DataDefinitions", 0x1b01, aafAuid(kPicture), definition(kDataDefinition, kPicture, "DataDef_Picture", "Picture data"));
        dict->addToSet(0x2608, "ContainerDefinitions", 0x1b01, aafAuid(kContainerExternal),
                       definition(kContainerDefinition, kContainerExternal, "ContainerDef_External", "Essence in a file of its own"));
        Obj dissolve = definition(kOperationDefinition, kVideoDissolve, "Video Dissolve", "Video dissolve");
        dissolve->weak(0x1e01, AafRefTable::DataDefinitions, 0x1b01, aafAuid(kPicture)).u8(0x1e02, 0).u32(0x1e07, 2);
        dict->addToSet(0x2603, "OperationDefinitions", 0x1b01, aafAuid(kVideoDissolve), std::move(dissolve));
        Obj speed = definition(kOperationDefinition, kSpeedControl, "Motion Control", "Video speed control");
        speed->weak(0x1e01, AafRefTable::DataDefinitions, 0x1b01, aafAuid(kPicture)).u8(0x1e02, 1).u32(0x1e07, 1);
        speed->weakSet(0x1e09, "ParametersDefined", AafRefTable::ParameterDefinitions, 0x1b01, {aafAuid(kSpeedRatio)});
        dict->addToSet(0x2603, "OperationDefinitions", 0x1b01, aafAuid(kSpeedControl), std::move(speed));
        Obj ratio = definition(kParameterDefinition, kSpeedRatio, "Speed Ratio", "Speed ratio");
        ratio->weak(0x1f01, AafRefTable::TypeDefinitions, 0x0005, aafAuid(kRationalType));
        dict->addToSet(0x2604, "ParameterDefinitions", 0x1b01, aafAuid(kSpeedRatio), std::move(ratio));
    }
    {
        Obj gain = definition(kOperationDefinition, kAudioGain, "Audio Gain", "Mono audio gain");
        gain->weak(0x1e01, AafRefTable::DataDefinitions, 0x1b01, aafAuid(kSound)).u8(0x1e02, 0).u32(0x1e07, 1);
        gain->weakSet(0x1e09, "ParametersDefined", AafRefTable::ParameterDefinitions, 0x1b01, {aafAuid(kAmplitude)});
        dict->addToSet(0x2603, "OperationDefinitions", 0x1b01, aafAuid(kAudioGain), std::move(gain));
        Obj dissolve = definition(kOperationDefinition, kAudioDissolve, "Audio Dissolve", "Mono audio dissolve");
        dissolve->weak(0x1e01, AafRefTable::DataDefinitions, 0x1b01, aafAuid(kSound)).u8(0x1e02, 0).u32(0x1e07, 2);
        dict->addToSet(0x2603, "OperationDefinitions", 0x1b01, aafAuid(kAudioDissolve), std::move(dissolve));
        Obj amplitude = definition(kParameterDefinition, kAmplitude, "Amplitude", "level");
        amplitude->weak(0x1f01, AafRefTable::TypeDefinitions, 0x0005, aafAuid(kRationalType));
        dict->addToSet(0x2604, "ParameterDefinitions", 0x1b01, aafAuid(kAmplitude), std::move(amplitude));
        dict->addToSet(0x2609, "InterpolationDefinitions", 0x1b01, aafAuid(kLinear),
                       definition(kInterpolationDefinition, kLinear, "LinearInterp", "Linear keyframe interpolation"));
        dict->addToSet(0x2609, "InterpolationDefinitions", 0x1b01, aafAuid(kConstant),
                       definition(kInterpolationDefinition, kConstant, "ConstantInterp", "Constant keyframe interpolation"));
        Obj pan = definition(kOperationDefinition, kAudioPan, "Audio Pan", "Mono audio pan");
        pan->weak(0x1e01, AafRefTable::DataDefinitions, 0x1b01, aafAuid(kSound)).u8(0x1e02, 0).u32(0x1e07, 1);
        pan->weakSet(0x1e09, "ParametersDefined", AafRefTable::ParameterDefinitions, 0x1b01, {aafAuid(kPan)});
        dict->addToSet(0x2603, "OperationDefinitions", 0x1b01, aafAuid(kAudioPan), std::move(pan));
        Obj panDef = definition(kParameterDefinition, kPan, "Pan", "Pan: 0 left, 1/2 centre, 1 right");
        panDef->weak(0x1f01, AafRefTable::TypeDefinitions, 0x0005, aafAuid(kRationalType));
        dict->addToSet(0x2604, "ParameterDefinitions", 0x1b01, aafAuid(kPan), std::move(panDef));
    }

    // Mobs: for each source a master mob, and a file source mob per channel.
    Obj content = make(kContentStorage);
    // An OP-Atom file's packages as AAF mobs, slot for slot as the file has them (its timecode track 1, the essence 2):
    // its master clip, the file and the tape it is from, so Media Composer's index of the file and the AAF agree.
    const auto mirror = [&](const std::string& name, const std::string& masterId, const std::string& fileId, const std::string& tapeId,
                            const std::string& reel, const char* dataDef, Rational rate, int64_t length, int64_t tcStart, Obj desc) {
        const int64_t tcLength = std::max<int64_t>(1, int64_t(std::ceil(double(length) * seqRate.toDouble() / rate.toDouble() - 1e-9)));
        const auto timecode = [&] {
            Obj tc = make(kTimecode);
            tc->weak(0x0201, AafRefTable::DataDefinitions, 0x1b01, aafAuid(kTimecodeData))
                .i64(0x0202, tcLength)
                .i64(0x1501, tcStart)
                .u16(0x1502, uint16_t(std::max<long>(1, std::lround(fps))))
                .u8(0x1503, 0);
            return timelineSlot(1, "", 0, seqRate.num, seqRate.den, std::move(tc));
        };
        const auto essence = [&](const std::string& from) {
            return timelineSlot(2, "", 1, rate.num, rate.den, sourceClip(length, 0, from.empty() ? std::string(32, '\0') : from, from.empty() ? 0 : 2, dataDef));
        };
        if (!tapeId.empty()) {
            Obj tape = mob(kSourceMob, reel, tapeId);
            tape->add(0x4403, "Slots", timecode()).add(0x4403, "Slots", essence({}));
            tape->strong(0x4701, "EssenceDescription", make(kTapeDescriptor));
            content->addToSet(0x1901, "Mobs", 0x4401, tapeId, std::move(tape));
        }
        Obj file = mob(kSourceMob, name, fileId);
        file->add(0x4403, "Slots", timecode()).add(0x4403, "Slots", essence(tapeId));
        file->strong(0x4701, "EssenceDescription", std::move(desc));
        content->addToSet(0x1901, "Mobs", 0x4401, fileId, std::move(file));
        Obj master = mob(kMasterMob, name, masterId);
        master->add(0x4403, "Slots", timecode()).add(0x4403, "Slots", essence(fileId));
        content->addToSet(0x1901, "Mobs", 0x4401, masterId, std::move(master));
    };
    for (auto& [key, s] : sources) {
        if (avid.enabled) {
            for (size_t ch = 0; ch < s.files.size(); ++ch) {
                Obj locator = make(kNetworkLocator);
                locator->text(0x4001, QUrl::fromLocalFile(QString::fromStdString(s.files[ch])).toString(QUrl::FullyEncoded).toStdString());
                Obj desc = make(kPcmDescriptor);
                desc->rational(0x3001, kRate, 1)
                    .i64(0x3002, s.samples)
                    .weak(0x3004, AafRefTable::ContainerDefinitions, 0x1b01, aafAuid(kContainerWav))
                    .rational(0x3d03, kRate, 1)
                    .u32(0x3d07, 1)
                    .u32(0x3d01, 24)
                    .u16(0x3d0a, 3)
                    .u32(0x3d09, kRate * 3)
                    .add(0x2f01, "Locator", std::move(locator));
                mirror(QFileInfo(QString::fromStdString(s.files[ch])).completeBaseName().toStdString(), s.masterMobs[ch], s.fileMobs[ch],
                       s.tapeMobs[ch], s.reel, kSound, {kRate, 1}, s.samples, std::llround(std::max(0.0, s.timecode) * fps), std::move(desc));
            }
            continue;
        }
        s.masterMob = aafNewMobId();
        Obj master = mob(kMasterMob, s.name, s.masterMob);
        for (size_t ch = 0; ch < s.files.size(); ++ch) {
            const std::string fileMob = aafNewMobId();
            s.fileMobs.push_back(fileMob);
            Obj file = mob(kSourceMob, QFileInfo(QString::fromStdString(s.files[ch])).fileName().toStdString(), fileMob);
            file->add(0x4403, "Slots", timelineSlot(1, "", 1, kRate, 1, sourceClip(s.samples, 0, std::string(32, '\0'), 0)));
            Obj wave = make(kWaveDescriptor);
            Obj locator = make(kNetworkLocator);
            locator->text(0x4001, QUrl::fromLocalFile(QString::fromStdString(s.files[ch])).toString(QUrl::FullyEncoded).toStdString());
            wave->rational(0x3001, kRate, 1)
                .bytes(0x3801, waveSummary(1, 24))
                .i64(0x3002, s.samples)
                .weak(0x3004, AafRefTable::ContainerDefinitions, 0x1b01, aafAuid(kContainerAAF))
                .add(0x2f01, "Locator", std::move(locator));
            file->strong(0x4701, "EssenceDescription", std::move(wave));
            content->addToSet(0x1901, "Mobs", 0x4401, fileMob, std::move(file));
            master->add(0x4403, "Slots",
                        timelineSlot(uint32_t(ch + 1), "", uint32_t(ch + 1), kRate, 1, sourceClip(s.samples, 0, fileMob, 1)));
        }
        content->addToSet(0x1901, "Mobs", 0x4401, s.masterMob, std::move(master));
    }

    // The composition: a timecode track, then each audio track as one mono slot per channel.
    const std::string compId = aafNewMobId();
    Obj comp = mob(kCompositionMob, seq.name, compId);
    comp->bytes(0x4408, aafAuid(kTopLevel));
    // Its colour, as comments on it (Mob::UserComments), when graded scene-referred: what it delivers, the space it is
    // graded in and the output transform between them.
    if (!seq.workingSpace.empty())
        for (const auto& [name, value] : {std::pair<std::string, std::string>{"Montage color space", seq.colorSpace},
                                          {"Montage working space", seq.workingSpace},
                                          {"Montage output transform", seq.outputTransform.empty() ? "filmic" : seq.outputTransform}}) {
            Obj tag = make(kTaggedValue);
            tag->text(0x5001, name).indirectText(0x5003, value);
            comp->add(0x4406, "UserComments", std::move(tag));
        }
    const int32_t num = seq.fps.valid() ? int32_t(seq.fps.num) : 30, den = seq.fps.valid() ? int32_t(seq.fps.den) : 1;
    {
        Obj tc = make(kTimecode);
        tc->weak(0x0201, AafRefTable::DataDefinitions, 0x1b01, aafAuid(kTimecodeData))
            .i64(0x0202, std::max<FrameTime>(1, seq.duration()))
            .i64(0x1501, 0)
            .u16(0x1502, uint16_t(std::lround(fps)))
            .u8(0x1503, 0);
        comp->add(0x4403, "Slots", timelineSlot(1, "TC1", 1, num, den, std::move(tc)));
    }
    uint32_t slotId = 2, physical = 1;
    // Picture tracks: V1 up, each clip a source clip into its file's master mob (inside a Motion Control operation
    // when it plays at another speed), dissolves as transitions at their edit points.
    {
        uint32_t picturePhysical = 1;
        for (const PictureTrack& pt : pictureTracks) {
            Obj sequence = component(kSequence, 0, kPicture);
            int64_t cursor = 0;
            const PlacedPicture* prev = nullptr;
            for (const PlacedPicture& pc : pt.clips) {
                int64_t start = pc.start;
                double sourceStart = pc.sourceStart;
                const int64_t overlap = prev ? prev->end - start : 0;
                if (prev && pc.dissolveCut >= 0 && overlap > 0) {
                    Obj op = component(kOperationGroup, overlap, kPicture);
                    op->weak(0x0b01, AafRefTable::OperationDefinitions, 0x1b01, aafAuid(kVideoDissolve));
                    Obj tr = component(kTransition, overlap, kPicture);
                    tr->i64(0x1802, std::clamp<int64_t>(pc.dissolveCut - start, 0, overlap)).strong(0x1801, "OperationGroup", std::move(op));
                    sequence->add(0x1001, "Components", std::move(tr));
                    cursor -= overlap;
                    ++res.videoTransitions;
                } else {
                    if (start < cursor) {  // overlapping the clip before (no dissolve): start where it ends
                        sourceStart += double(cursor - start) * pc.ratio;
                        start = cursor;
                    }
                    if (start > cursor) sequence->add(0x1001, "Components", component(kFiller, start - cursor, kPicture));
                }
                const int64_t length = pc.end - start;
                if (length <= 0) continue;
                const int64_t in = std::max<int64_t>(0, std::llround(sourceStart));
                const double needed = sourceStart + double(length) * pc.ratio;  // sequence frames into the file
                pc.picture->used = std::max(pc.picture->used, needed / fps);
                if (std::fabs(pc.ratio - 1) < 1e-9) {
                    sequence->add(0x1001, "Components", sourceClip(length, in, pc.picture->masterMob, pc.picture->vc3 ? 2 : 1, kPicture));
                } else if (const Clip& c = *pc.clip; c.ramped() && !(avid.enabled && avid.bake)) {
                    // A speed ramp: Motion Control with the speed varying as the clip's does (file frames per timeline
                    // frame, its average the ratio the clip was placed by), so each frame shows the file's frame the
                    // cut does.
                    const double average = c.sourceExtent() / std::max<double>(1, double(c.duration));
                    const double unit = pc.ratio / std::max(1e-9, average);
                    const int64_t offset = c.start - start;  // (from the operation's start to the clip's)
                    const auto speedAt = [&](double f) { return c.speedAt(f - double(offset)) * unit; };
                    std::vector<Keyframe> keys = c.timing.params.at("speed").keys;
                    if (keys.empty()) keys.push_back(Keyframe{});
                    // (the whole operation: its first and last frames too)
                    Keyframe first, last;
                    first.t = FrameTime(-offset);
                    last.t = FrameTime(length - offset);
                    const bool held = std::all_of(keys.begin(), keys.end() - 1, [](const Keyframe& k) { return k.interp == Interp::Hold; }) && keys.size() > 1;
                    first.interp = last.interp = held ? Interp::Hold : Interp::Linear;
                    if (keys.front().time() > double(first.t) + 1e-9) keys.insert(keys.begin(), first);
                    if (keys.back().time() < double(last.t) - 1e-9) keys.push_back(last);
                    const Lane lane = lanePoints(keys, double(offset), speedAt, [](double v) { return v; },
                                                 [](double v) { return std::pair{v - 1e-4 * std::max(1.0, v), v + 1e-4 * std::max(1.0, v)}; });
                    if (lane.curved) ++res.curves;
                    const double extent = c.sourceOffset(double(length - offset)) - c.sourceOffset(double(-offset));
                    const int64_t used = std::max<int64_t>(1, int64_t(std::ceil(extent * unit - 1e-9)));
                    sequence->add(0x1001, "Components",
                                  operation(kSpeedControl, kSpeedRatio, length, sourceClip(used, in, pc.picture->masterMob, pc.picture->vc3 ? 2 : 1, kPicture),
                                            laneParameter(kSpeedRatio, lane, length), kPicture));
                } else {
                    const int64_t used = std::max<int64_t>(1, int64_t(std::ceil(double(length) * pc.ratio - 1e-9)));  // every frame it shows
                    Obj op = component(kOperationGroup, length, kPicture);
                    Obj ratio = make(kConstantValue);
                    ratio->bytes(0x4c01, aafAuid(kSpeedRatio)).indirectRational(0x4d01, int32_t(std::llround(pc.ratio * 100000)), 100000);
                    op->weak(0x0b01, AafRefTable::OperationDefinitions, 0x1b01, aafAuid(kSpeedControl))
                        .add(0x0b02, "InputSegments", sourceClip(used, in, pc.picture->masterMob, pc.picture->vc3 ? 2 : 1, kPicture))
                        .addToSet(0x0b03, "Parameters", 0x1b01, aafAuid(kSpeedRatio), std::move(ratio));
                    sequence->add(0x1001, "Components", std::move(op));
                }
                cursor = start + length;
                prev = &pc;
                ++res.videoClips;
            }
            sequence->i64(0x0202, cursor);
            const std::string name = pt.track->name.empty() ? "V" + std::to_string(picturePhysical) : pt.track->name;
            comp->add(0x4403, "Slots", timelineSlot(slotId++, name, picturePhysical++, num, den, std::move(sequence)));
            ++res.videoTracks;
        }
    }
    int stereoPans = 0;  // stereo clips and tracks with a pan (a balance), which AAF's mono pan does not hold
    const bool bakeVolume = options.bakeAutomation;
    for (const Track* t : tracks) {
        // The clips, extended into their handles where fades and crossfades reach.
        std::vector<Placed> placed;
        for (const Clip& c : t->clips) {
            auto key = sourceOf.find(c.id);
            if (key == sourceOf.end()) continue;
            Placed pc;
            pc.clip = &c;
            pc.source = &sources[key->second];
            const bool rendered = key->second.rfind("clip:", 0) == 0;
            pc.start = c.start;
            pc.end = c.end();
            pc.sourceStart = rendered ? 0 : int64_t(std::llround(c.sourceIn));
            for (const Transition& tr : t->transitions) {
                FrameTime a, b;
                if (!edit::transitionRange(*t, tr, a, b)) continue;
                if (tr.clipB == c.id) {
                    pc.sourceStart -= pc.start - a;
                    pc.start = a;
                    pc.fadeIn = b - a;
                    pc.powerIn = tr.type != "crossfade_linear";
                    if (tr.clipA) pc.crossfadeCut = c.start;
                }
                if (tr.clipA == c.id) {
                    pc.end = b;
                    pc.fadeOut = b - a;
                    pc.powerOut = tr.type != "crossfade_linear";
                }
            }
            // Only as far as the source goes.
            if (pc.sourceStart < 0) {
                pc.fadeIn = std::max<int64_t>(0, pc.fadeIn + pc.sourceStart);
                pc.start -= pc.sourceStart;
                pc.sourceStart = 0;
                if (pc.crossfadeCut >= 0) res.warnings.push_back("\"" + c.name + "\": not enough media before it for its crossfade");
            }
            const int64_t room = int64_t(std::floor(pc.source->frames + 1e-6)) - pc.sourceStart;
            if (pc.end - pc.start > room) pc.end = pc.start + std::max<int64_t>(1, room);
            placed.push_back(pc);
        }
        const int channels = std::any_of(placed.begin(), placed.end(), [](const Placed& x) { return x.source->files.size() > 1; }) ? 2 : 1;
        for (int ch = 0; ch < channels; ++ch) {
            Obj sequence = soundComponent(kSequence, 0);
            int64_t cursor = 0;
            const Placed* prev = nullptr;
            for (const Placed& pc : placed) {
                int64_t start = pc.start, sourceStart = pc.sourceStart, fadeIn = pc.fadeIn;
                const int64_t overlap = prev ? prev->end - start : 0;
                const bool crossfade = prev && pc.crossfadeCut >= 0 && overlap > 0 && prev->fadeOut > 0;
                if (crossfade) {
                    Obj op = soundComponent(kOperationGroup, overlap);
                    op->weak(0x0b01, AafRefTable::OperationDefinitions, 0x1b01, aafAuid(kAudioDissolve));
                    Obj tr = soundComponent(kTransition, overlap);
                    tr->i64(0x1802, std::clamp<int64_t>(pc.crossfadeCut - start, 0, overlap)).strong(0x1801, "OperationGroup", std::move(op));
                    sequence->add(0x1001, "Components", std::move(tr));
                    cursor -= overlap;
                    fadeIn = 0;
                    ++res.transitions;
                } else {
                    if (start < cursor) {  // reaching back over the clip before: start where it ends
                        const int64_t cut = cursor - start;
                        sourceStart += cut;
                        fadeIn = std::max<int64_t>(0, fadeIn - cut);
                        start = cursor;
                    }
                    if (start > cursor) sequence->add(0x1001, "Components", soundComponent(kFiller, start - cursor));
                }
                const int64_t length = pc.end - start;
                if (length <= 0) continue;
                const Placed* next = nullptr;
                for (const Placed& n : placed)
                    if (n.crossfadeCut >= 0 && n.crossfadeCut == pc.clip->end()) next = &n;
                const uint32_t slot = uint32_t(std::min<size_t>(size_t(ch), pc.source->files.size() - 1) + 1);
                Obj clip = avid.enabled ? sourceClip(length, sourceStart, pc.source->masterMobs[slot - 1], 2) : sourceClip(length, sourceStart, pc.source->masterMob, slot);
                if (fadeIn > 0) clip->i64(0x1202, fadeIn).u8(0x1203, pc.powerIn ? 2 : 1);
                if (pc.fadeOut > 0 && !next) clip->i64(0x1204, pc.fadeOut).u8(0x1205, pc.powerOut ? 2 : 1);
                // Its gain (with the track's volume, baked), then its pan (a mono track's), each an operation over it.
                std::function<double(double)> baked;
                if (bakeVolume) baked = [t, at = pc.clip->start](double f) { return trackVolumeAt(*t, double(at) + f); };
                Obj segment = std::move(clip);
                ExpressionScope expressions(&p, &seq, pc.clip);  // (its gain's and pan's expressions, as the clip plays them)
                if (Obj gain = gainParameter(*pc.clip, pc.clip->start - start, length, ch == 0 ? &res.curves : nullptr, baked))
                    segment = operation(kAudioGain, kAmplitude, length, std::move(segment), std::move(gain));
                if (channels == 1)
                    if (Obj pan = panParameter(*pc.clip, pc.clip->start - start, length, &res.curves))
                        segment = operation(kAudioPan, kPan, length, std::move(segment), std::move(pan));
                if (channels > 1 && ch == 0 && pc.clip->audio.params.count("pan") &&
                    (pc.clip->audio.params.at("pan").varies() || std::fabs(pc.clip->audio.params.at("pan").value) > 1e-4))
                    ++stereoPans;
                sequence->add(0x1001, "Components", std::move(segment));
                cursor = start + length;
                prev = &pc;
                ++res.clips;
            }
            sequence->i64(0x0202, cursor);
            // The track's volume and pan (its fader, and its automation lanes as it plays them), as operations over its
            // sequence: the volume over both sides of a stereo track, the pan over a mono one's.
            Obj segment = std::move(sequence);
            const auto lane = [&](const std::function<double(double)>& at, bool moves, double still, const char* parameter, double nothing,
                                  const std::function<double(double)>& aaf, const std::function<std::pair<double, double>(double)>& band) -> Obj {
                if (!moves) {
                    if (std::fabs(still - nothing) < 1e-4) return nullptr;
                    return laneParameter(parameter, Lane{true, false, {{0.0, aaf(still)}}}, cursor);
                }
                Param heard;
                for (int64_t f = 0; f <= cursor; ++f) heard.addKey(FrameTime(f), at(double(f)));
                thinKeys(heard.keys, parameter == kAmplitude ? 0.0005 : 0.00001);
                if (std::all_of(heard.keys.begin(), heard.keys.end(), [&](const Keyframe& k) { return std::fabs(k.v - nothing) < 1e-4; })) return nullptr;
                return laneParameter(parameter, lanePoints(heard.keys, 0, [&](double f) { return heard.atTime(f); }, aaf, band), cursor);
            };
            if (channels == 1 && cursor > 0)
                if (Obj pan = lane([t](double f) { return trackPanAt(*t, f); }, automationReads(trackAutomation(*t)) && t->panAuto.animated(), trackPanAt(*t, 0), kPan, 0, panOf,
                                   panBand)) {
                    segment = operation(kAudioPan, kPan, cursor, std::move(segment), std::move(pan));
                    if (ch == 0) ++res.trackLanes;
                }
            if (!bakeVolume && cursor > 0)
                if (Obj volume = lane([t](double f) { return trackVolumeAt(*t, f); }, trackVolumeAnimated(*t), trackVolumeAt(*t, 0), kAmplitude, 0,
                                      amplitudeOf, gainBand)) {
                    segment = operation(kAudioGain, kAmplitude, cursor, std::move(segment), std::move(volume));
                    if (ch == 0) ++res.trackLanes;
                }
            if (channels > 1 && ch == 0 && (std::fabs(t->pan) > 1e-4 || t->panAuto.animated())) ++stereoPans;
            const std::string name = t->name.empty() ? "A" + std::to_string(physical) : t->name;
            comp->add(0x4403, "Slots", timelineSlot(slotId++, channels == 1 ? name : name + (ch == 0 ? " L" : " R"), physical++, num, den,
                                                    std::move(segment)));
            ++res.audioTracks;
        }
    }
    if (stereoPans) res.warnings.push_back(std::to_string(stereoPans) + " pan(s) of stereo clips or tracks are not carried: AAF pans mono sound");
    if (res.curves)
        res.warnings.push_back(std::to_string(res.curves) + " keyframed lane(s) with curves AAF cannot hold were written as points along the curve");
    content->addToSet(0x1901, "Mobs", 0x4401, compId, std::move(comp));

    // Each picture file: a master mob, and a file source mob whose descriptor (CDCI) and locator name the file.
    for (auto& [file, pic] : pictures) {
        if (pic.masterMob.empty()) continue;
        const double rate = pic.rate.toDouble();
        const int64_t frames = std::max<int64_t>(1, std::llround((pic.seconds > 0 ? pic.seconds : pic.used) * rate));
        Obj desc = make(kCdciDescriptor);
        Obj locator = make(kNetworkLocator);
        locator->text(0x4001, QUrl::fromLocalFile(QString::fromStdString(file)).toString(QUrl::FullyEncoded).toStdString());
        // The picture's shape as shown (anamorphic footage stretched out) and its stored size.
        const int w = std::max(1, pic.width), h = std::max(1, pic.height);
        const int stored = std::max(1, int(std::lround(double(w) / pic.par)));
        const int64_t aw = w, ah = h;
        const int64_t g = std::gcd(aw, ah);
        std::string lineMap(8, '\0');
        if (pic.vc3) desc->bytes(0x3201, aafAuid(kVc3Coding));
        desc->rational(0x3001, pic.rate.num, pic.rate.den)
            .i64(0x3002, frames)
            .weak(0x3004, AafRefTable::ContainerDefinitions, 0x1b01, aafAuid(pic.vc3 ? kContainerVc3 : kContainerExternal))
            .u32(0x3202, uint32_t(h))
            .u32(0x3203, uint32_t(stored))
            .u8(0x320c, 0)  // full frame
            .bytes(0x320d, lineMap)
            .rational(0x320e, int32_t(aw / g), int32_t(ah / g))
            .u32(0x3301, uint32_t(pic.depth))
            .u32(0x3302, uint32_t(pic.subsampling))
            .u32(0x3308, 1)
            .add(0x2f01, "Locator", std::move(locator));
        if (pic.vc3) {
            mirror(pic.name, pic.masterMob, pic.fileMob, pic.tapeMob, pic.reel, kPicture, pic.rate, frames, pic.tcStart, std::move(desc));
            continue;
        }
        // A file with a start timecode was recorded as a source carrying it (pyaaf2's and Media Composer's "tape" mob):
        // the file's first frame sits at that timecode in it, which is how other editors match the file to the camera
        // original.
        const int64_t tcFrames = pic.tapeMob.empty() ? 0 : std::llround(pic.timecode * rate);
        if (!pic.tapeMob.empty()) {
            const int64_t length = tcFrames + frames;
            Obj tape = mob(kSourceMob, QFileInfo(QString::fromStdString(file)).completeBaseName().toStdString(), pic.tapeMob);
            tape->add(0x4403, "Slots", timelineSlot(1, "", 1, pic.rate.num, pic.rate.den, sourceClip(length, 0, std::string(32, '\0'), 0, kPicture)));
            Obj tc = make(kTimecode);
            tc->weak(0x0201, AafRefTable::DataDefinitions, 0x1b01, aafAuid(kTimecodeData))
                .i64(0x0202, length)
                .i64(0x1501, 0)
                .u16(0x1502, uint16_t(std::max<long>(1, std::lround(rate))))
                .u8(0x1503, 0);
            tape->add(0x4403, "Slots", timelineSlot(2, "TC1", 1, pic.rate.num, pic.rate.den, std::move(tc)));
            tape->strong(0x4701, "EssenceDescription", make(kImportDescriptor));
            content->addToSet(0x1901, "Mobs", 0x4401, pic.tapeMob, std::move(tape));
        }
        Obj fileMob = mob(kSourceMob, QFileInfo(QString::fromStdString(file)).fileName().toStdString(), pic.fileMob);
        fileMob->add(0x4403, "Slots", timelineSlot(1, "", 1, pic.rate.num, pic.rate.den,
                                                   pic.tapeMob.empty() ? sourceClip(frames, 0, std::string(32, '\0'), 0, kPicture)
                                                                       : sourceClip(frames, tcFrames, pic.tapeMob, 1, kPicture)));
        fileMob->strong(0x4701, "EssenceDescription", std::move(desc));
        content->addToSet(0x1901, "Mobs", 0x4401, pic.fileMob, std::move(fileMob));
        Obj master = mob(kMasterMob, pic.name, pic.masterMob);
        master->add(0x4403, "Slots", timelineSlot(1, "", 1, pic.rate.num, pic.rate.den, sourceClip(frames, 0, pic.fileMob, 1, kPicture)));
        content->addToSet(0x1901, "Mobs", 0x4401, pic.masterMob, std::move(master));
    }

    // Header.
    AafObject header(kHeader);
    header.strong(0x3b04, "Dictionary", std::move(dict)).strong(0x3b03, "Content", std::move(content));
    header.bytes(0x3b09, aafAuid(kOpPattern)).u32(0x3b07, 1).bytes(0x3b05, std::string("\x01\x02", 2));
    {
        Obj id = make(kIdentification);
        id->text(0x3c01, "Montage").text(0x3c02, "Montage").text(0x3c04, "0.1").bytes(0x3c05, aafAuid(kMontageProduct)).now(0x3c06).text(0x3c08, "Montage");
        id->bytes(0x3c09, aafNewMobId().substr(16));
        header.add(0x3b06, "IdentificationList", std::move(id));
    }
    header.now(0x3b02).u16(0x3b01, 0x4949);
    if (cancelled()) return false;
    if (!writeAafFile(path, header, error)) return false;
    if (tracks.empty()) QDir().rmdir(mediaDir);  // no sound files: no folder for them
    cleanup.keep = true;
    if (progress) progress(1.0, 0);
    if (result) *result = res;
    return true;
}

}  // namespace montage
