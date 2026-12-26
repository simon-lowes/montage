#include "DawProject.h"

#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <memory>
#include <set>

#include "Automation.h"
#include "EditOps.h"
#include "Effects.h"
#include "ImportBuilder.h"
#include "InterchangeCurves.h"
#include "Interpretation.h"
#include "Numbers.h"
#include "Zip.h"
#include "core/Expression.h"

namespace montage {

namespace {

QString qs(const std::string& s) { return QString::fromStdString(s); }
QString num(double v) {
    if (std::fabs(v) < 1e-12) v = 0;
    return QString::number(v, 'g', 15);
}

// The interpolations a session's points have: linear and hold.
std::optional<Interp> sessionInterp(Interp i) {
    return i == Interp::Linear || i == Interp::Hold ? std::optional<Interp>(i) : std::nullopt;
}

// A setting as a lane's points: `value(t)` at clip (or sequence) frame t over [0, length], each point's time in
// seconds from frame `zero`. A setting that does not change: one point, or none when it is `rest`.
std::vector<DawPoint> lane(const Param& q, double length, double zero, double fps, double rest) {
    std::vector<DawPoint> out;
    if (!q.varies()) {
        if (std::fabs(q.value - rest) > 1e-9) out.push_back({0, q.value, false});
        return out;
    }
    const auto values = [&q](double t) { return std::vector<double>{q.atTime(t)}; };
    for (const CurvePoint& k : interchangeCurve(values, curveKeys({&q}), length, sessionInterp))
        out.push_back({(k.t - zero) / fps, k.v.front(), k.interp == Interp::Hold});
    return out;
}

// A lane's points as a setting's keys (frames from `zero`), or its value when it has one point.
Param laneParam(const std::vector<DawPoint>& pts, double zero, double fps, double rest) {
    Param q(rest);
    if (pts.size() == 1) {
        q.value = pts.front().v;
        return q;
    }
    // A setting keeps a key a frame. Points sharing a frame (a jump: two at one time; or a fast move) keep both where
    // the next frame is free: the first where it is (held, for a jump), the second on that next frame; else the last.
    std::vector<std::pair<double, const DawPoint*>> at;
    for (const DawPoint& d : pts) {
        double t = zero + d.t * fps;
        if (std::fabs(t - std::round(t)) < 1e-6) t = std::round(t);  // (a frame, not a hair before it, which would share the frame before)
        at.push_back({t, &d});
    }
    std::stable_sort(at.begin(), at.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < at.size(); ++i) {
        double t = at[i].first;
        const DawPoint& d = *at[i].second;
        if (i > 0) {
            const FrameTime f = wholeNumber(std::floor(t)), last = q.keys.empty() ? f - 1 : q.keys.back().t;
            if (f < last) {
                t = double(last);  // (a frame already taken by a point moved on: the later value there)
            } else if (f == last && (i + 1 == at.size() || wholeNumber(std::floor(at[i + 1].first)) > last + 1)) {
                if (std::fabs(at[i].first - at[i - 1].first) < 1e-6)  // (a jump: the value before held up to it)
                    q.keys.back().interp = Interp::Hold;
                t = double(last + 1);
            }
        }
        q.addKeyAt(t, d.v, d.hold ? Interp::Hold : Interp::Linear);
    }
    if (!q.keys.empty()) q.value = q.keys.front().v;
    return q;
}

bool sameLane(const std::vector<DawPoint>& a, const std::vector<DawPoint>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::fabs(a[i].t - b[i].t) > 1e-6 || std::fabs(a[i].v - b[i].v) > 1e-6 || a[i].hold != b[i].hold) return false;
    return true;
}

const MediaItem* soundMedia(const Project& p, const Clip& c) {
    if (c.isGenerator() || !c.mediaId) return nullptr;
    const MediaItem* m = p.findMedia(c.mediaId);
    if (!m || m->kind == MediaKind::Sequence || !m->hasAudio || m->path.empty()) return nullptr;
    return m;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Writing

DawSession dawSessionOf(const Project& p, const Sequence& s) {
    DawSession out;
    out.name = s.name;
    out.rate = s.fpsValue();
    out.sampleRate = s.sampleRate > 0 ? s.sampleRate : 48000;
    const double F = out.rate;
    const double seqLength = double(std::max<FrameTime>(1, s.duration()));
    int nested = 0, reversed = 0;
    for (size_t ti = 0; ti < s.audioTracks.size(); ++ti) {
        const Track& t = s.audioTracks[ti];
        DawTrack dt;
        dt.name = t.name;
        dt.color = t.color;
        dt.volumeDb = t.volumeDb;
        dt.pan = t.pan;
        dt.muted = t.muted;
        dt.solo = t.solo;
        if (automationReads(trackAutomation(t))) {
            if (t.volumeAuto.animated()) dt.volume = lane(t.volumeAuto, seqLength, 0, F, t.volumeDb);
            if (t.panAuto.animated()) dt.panLane = lane(t.panAuto, seqLength, 0, F, t.pan);
        }
        out.tracks.push_back(dt);
        for (const Clip& c : t.clips) {
            const MediaItem* m = soundMedia(p, c);
            if (!m) {
                if (!c.isGenerator() && c.mediaId) ++nested;
                continue;
            }
            DawClip d;
            d.clip = c.id;
            d.track = int(ti);
            d.path = uninterpretedPath(m->path);
            d.name = c.name;
            d.enabled = c.enabled;
            d.channels = std::max(1, m->channels);
            d.sampleRate = m->sampleRate > 0 ? m->sampleRate : out.sampleRate;
            d.fileSeconds = m->duration;
            if (c.reverse || c.ramped()) ++reversed;
            d.speed = c.ramped() ? c.sourceExtent() / double(std::max<FrameTime>(1, c.duration)) : c.speed;
            // Where it sounds (frames), and from where in the file; a crossfade reaches into the clips' handles.
            double x0 = double(c.start) + c.head, x1 = double(c.end()) - c.tail;
            double src0 = c.sourceAt(c.head);
            for (const Transition& tr : t.transitions) {
                FrameTime a = 0, b = 0;
                if (!edit::transitionRange(t, tr, a, b)) continue;
                if (tr.clipB == c.id) {
                    if (tr.clipA) {
                        src0 = c.sourceAt(double(a - c.start));
                        x0 = double(a);
                        d.fadeIn = double(b - a) / F;
                    } else {
                        d.fadeIn = std::max(0.0, double(b) - x0) / F;
                    }
                }
                if (tr.clipA == c.id) {
                    if (tr.clipB) {
                        x1 = double(b);
                        d.fadeOut = double(b - a) / F;
                    } else {
                        d.fadeOut = std::max(0.0, x1 - double(a)) / F;
                    }
                }
            }
            if (src0 < 0) {  // (a crossfade reaching before the file's start: from where it starts)
                const double late = -src0 / std::max(1e-9, d.speed);
                x0 += late;
                d.fadeIn = std::max(0.0, d.fadeIn - late / F);
                src0 = 0;
                out.warnings.push_back("\"" + c.name + "\": not enough of its file before it for its crossfade");
            }
            d.time = x0 / F;
            d.duration = std::max(0.0, x1 - x0) / F;
            d.source = src0 / F;
            // Its volume and pan as envelopes, from where it starts sounding.
            ExpressionScope expressions(&p, &s, &c);
            const double zero = x0 - double(c.start);
            if (auto it = c.audio.params.find("gain_db"); it != c.audio.params.end()) d.gain = lane(it->second, double(c.duration), zero, F, 0);
            if (auto it = c.audio.params.find("pan"); it != c.audio.params.end()) d.pan = lane(it->second, double(c.duration), zero, F, 0);
            out.clips.push_back(std::move(d));
        }
    }
    for (const Marker& m : s.markers) out.markers.push_back({(double(m.t) + m.sub) / F, m.name, m.comment});
    if (nested) out.warnings.push_back(std::to_string(nested) + " sound clip(s) of nested sequences or without a file are not in the session");
    if (reversed) out.warnings.push_back(std::to_string(reversed) + " reversed or speed-ramped clip(s) written forwards at their average speed");
    return out;
}

namespace {

struct XmlOut {
    QXmlStreamWriter& w;
    int next = 0;
    QString id() { return QString("id%1").arg(next++); }
};

void writePoints(XmlOut& x, const std::vector<DawPoint>& pts, const char* unit, const QString& parameter, const char* expression,
                 double origin, const std::function<double(double)>& value) {
    QXmlStreamWriter& w = x.w;
    w.writeStartElement("Points");
    w.writeAttribute("unit", unit);
    w.writeAttribute("id", x.id());
    w.writeEmptyElement("Target");
    if (!parameter.isEmpty()) w.writeAttribute("parameter", parameter);
    if (expression) w.writeAttribute("expression", expression);
    for (const DawPoint& d : pts) {
        w.writeEmptyElement("RealPoint");
        w.writeAttribute("time", num(origin + d.t));
        w.writeAttribute("value", num(value(d.v)));
        w.writeAttribute("interpolation", d.hold ? "hold" : "linear");
    }
    w.writeEndElement();
}

double panNormalized(double pan) { return (std::clamp(pan, -1.0, 1.0) + 1) / 2; }

}  // namespace

std::string dawProjectXml(const DawSession& session) {
    QString text;
    QXmlStreamWriter w(&text);
    w.setAutoFormatting(true);
    w.setAutoFormattingIndent(2);
    w.writeStartDocument("1.0", true);
    XmlOut x{w};
    w.writeStartElement("Project");
    w.writeAttribute("version", "1.0");
    w.writeEmptyElement("Application");
    w.writeAttribute("name", "Montage");
    w.writeAttribute("version", MONTAGE_VERSION);
    w.writeStartElement("Transport");
    w.writeEmptyElement("Tempo");
    w.writeAttribute("unit", "bpm");
    w.writeAttribute("min", "20");
    w.writeAttribute("max", "666");
    w.writeAttribute("value", "120");
    w.writeAttribute("id", x.id());
    w.writeAttribute("name", "Tempo");
    w.writeEmptyElement("TimeSignature");
    w.writeAttribute("numerator", "4");
    w.writeAttribute("denominator", "4");
    w.writeAttribute("id", x.id());
    w.writeEndElement();  // Transport

    // The tracks, each with its channel (fader in decibels, pan normalised, mute), then the master.
    const QString master = "master";
    std::vector<QString> trackIds, volumeIds, panIds;
    w.writeStartElement("Structure");
    for (const DawTrack& t : session.tracks) {
        trackIds.push_back(x.id());
        w.writeStartElement("Track");
        w.writeAttribute("contentType", "audio");
        w.writeAttribute("loaded", "true");
        w.writeAttribute("id", trackIds.back());
        w.writeAttribute("name", qs(t.name));
        if (!t.color.empty() && t.color[0] == '#') w.writeAttribute("color", qs(t.color));
        w.writeStartElement("Channel");
        w.writeAttribute("audioChannels", QString::number(t.channels));
        w.writeAttribute("destination", master);
        w.writeAttribute("role", "regular");
        w.writeAttribute("solo", t.solo ? "true" : "false");
        w.writeAttribute("id", x.id());
        w.writeEmptyElement("Mute");
        w.writeAttribute("value", t.muted ? "true" : "false");
        w.writeAttribute("id", x.id());
        w.writeAttribute("name", "Mute");
        panIds.push_back(x.id());
        w.writeEmptyElement("Pan");
        w.writeAttribute("unit", "normalized");
        w.writeAttribute("min", "0");
        w.writeAttribute("max", "1");
        w.writeAttribute("value", num(panNormalized(t.pan)));
        w.writeAttribute("id", panIds.back());
        w.writeAttribute("name", "Pan");
        volumeIds.push_back(x.id());
        w.writeEmptyElement("Volume");
        w.writeAttribute("unit", "decibel");
        w.writeAttribute("min", "-144");
        w.writeAttribute("max", "12");
        w.writeAttribute("value", num(t.volumeDb));
        w.writeAttribute("id", volumeIds.back());
        w.writeAttribute("name", "Volume");
        w.writeEndElement();  // Channel
        w.writeEndElement();  // Track
    }
    w.writeStartElement("Track");
    w.writeAttribute("contentType", "audio");
    w.writeAttribute("loaded", "true");
    w.writeAttribute("id", x.id());
    w.writeAttribute("name", "Master");
    w.writeStartElement("Channel");
    w.writeAttribute("audioChannels", "2");
    w.writeAttribute("role", "master");
    w.writeAttribute("solo", "false");
    w.writeAttribute("id", master);
    w.writeEmptyElement("Volume");
    w.writeAttribute("unit", "decibel");
    w.writeAttribute("min", "-144");
    w.writeAttribute("max", "12");
    w.writeAttribute("value", "0");
    w.writeAttribute("id", x.id());
    w.writeAttribute("name", "Volume");
    w.writeEndElement();
    w.writeEndElement();
    w.writeEndElement();  // Structure

    w.writeStartElement("Arrangement");
    w.writeAttribute("id", x.id());
    w.writeStartElement("Lanes");
    w.writeAttribute("timeUnit", "seconds");
    w.writeAttribute("id", x.id());
    for (size_t ti = 0; ti < session.tracks.size(); ++ti) {
        const DawTrack& t = session.tracks[ti];
        w.writeStartElement("Lanes");
        w.writeAttribute("track", trackIds[ti]);
        w.writeAttribute("id", x.id());
        w.writeStartElement("Clips");
        w.writeAttribute("id", x.id());
        for (const DawClip& d : session.clips) {
            if (d.track != int(ti)) continue;
            const bool warped = std::fabs(d.speed - 1) > 1e-9;
            // Its content's time: the file's for a clip at its own speed; for a warped one, seconds from its start.
            const double playStart = warped ? 0 : d.source;
            w.writeStartElement("Clip");
            w.writeAttribute("time", num(d.time));
            w.writeAttribute("duration", num(d.duration));
            w.writeAttribute("contentTimeUnit", "seconds");
            w.writeAttribute("playStart", num(playStart));
            w.writeAttribute("fadeTimeUnit", "seconds");
            w.writeAttribute("fadeInTime", num(d.fadeIn));
            w.writeAttribute("fadeOutTime", num(d.fadeOut));
            if (!d.enabled) w.writeAttribute("enable", "false");
            w.writeAttribute("name", qs(d.name));
            const bool lanes = !d.gain.empty() || !d.pan.empty();
            if (lanes) {
                w.writeStartElement("Lanes");
                w.writeAttribute("id", x.id());
            }
            auto audio = [&] {
                w.writeStartElement("Audio");
                w.writeAttribute("algorithm", warped ? "stretch" : "raw");
                w.writeAttribute("channels", QString::number(d.channels));
                w.writeAttribute("sampleRate", QString::number(d.sampleRate));
                w.writeAttribute("duration", num(d.fileSeconds > 0 ? d.fileSeconds : d.source + d.duration * d.speed));
                w.writeAttribute("id", x.id());
                w.writeEmptyElement("File");
                w.writeAttribute("path", qs(d.path));
                w.writeAttribute("external", "true");
                w.writeEndElement();
            };
            if (warped) {
                w.writeStartElement("Warps");
                w.writeAttribute("timeUnit", "seconds");
                w.writeAttribute("contentTimeUnit", "seconds");
                w.writeAttribute("id", x.id());
                audio();
                w.writeEmptyElement("Warp");
                w.writeAttribute("time", "0");
                w.writeAttribute("contentTime", num(d.source));
                w.writeEmptyElement("Warp");
                w.writeAttribute("time", num(d.duration));
                w.writeAttribute("contentTime", num(d.source + d.duration * d.speed));
                w.writeEndElement();
            } else {
                audio();
            }
            if (!d.gain.empty()) writePoints(x, d.gain, "decibel", {}, "gain", playStart, [](double v) { return v; });
            if (!d.pan.empty()) writePoints(x, d.pan, "normalized", {}, "pan", playStart, panNormalized);
            if (lanes) w.writeEndElement();  // Lanes
            w.writeEndElement();             // Clip
        }
        w.writeEndElement();  // Clips
        if (!t.volume.empty()) writePoints(x, t.volume, "decibel", volumeIds[ti], nullptr, 0, [](double v) { return v; });
        if (!t.panLane.empty()) writePoints(x, t.panLane, "normalized", panIds[ti], nullptr, 0, panNormalized);
        w.writeEndElement();  // Lanes (track)
    }
    w.writeEndElement();  // Lanes
    if (!session.markers.empty()) {
        w.writeStartElement("Markers");
        w.writeAttribute("id", x.id());
        for (const DawMarker& m : session.markers) {
            w.writeEmptyElement("Marker");
            w.writeAttribute("time", num(m.time));
            w.writeAttribute("name", qs(m.name));
            if (!m.comment.empty()) w.writeAttribute("comment", qs(m.comment));
        }
        w.writeEndElement();
    }
    w.writeEndElement();  // Arrangement
    w.writeEmptyElement("Scenes");
    w.writeEndElement();  // Project
    w.writeEndDocument();
    return text.toStdString();
}

bool exportDawProject(const Project& p, const Sequence& s, const std::string& path, DawExportResult* result, std::string* error) {
    const DawSession session = dawSessionOf(p, s);
    std::string meta;
    {
        QString text;
        QXmlStreamWriter w(&text);
        w.setAutoFormatting(true);
        w.writeStartDocument("1.0", true);
        w.writeStartElement("MetaData");
        w.writeTextElement("Title", qs(session.name));
        w.writeTextElement("Comment", QString("Sound of a Montage sequence at %1 frames a second").arg(num(session.rate)));
        w.writeEndElement();
        w.writeEndDocument();
        meta = text.toStdString();
    }
    ZipWriter zip;
    zip.add("project.xml", dawProjectXml(session));
    zip.add("metadata.xml", meta);
    const std::string bytes = zip.finish();
    QSaveFile f(qs(path));
    if (!zip.ok() || !f.open(QIODevice::WriteOnly) || f.write(bytes.data(), qint64(bytes.size())) != qint64(bytes.size()) || !f.commit()) {
        if (error) *error = "Cannot write " + path;
        return false;
    }
    if (result) {
        result->tracks = int(session.tracks.size());
        result->clips = int(session.clips.size());
        result->markers = int(session.markers.size());
        int x = 0;
        for (const Track& t : s.audioTracks)
            for (const Transition& tr : t.transitions) x += tr.clipA && tr.clipB;
        result->crossfades = x;
        result->warnings = session.warnings;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Reading

namespace {

// The longest a session may run (and the furthest a time in it may be): 100 hours. A time or length beyond it, or not a
// number, is refused, so a crafted session cannot make a clip of a billion frames or a time no frame count can hold.
constexpr double kMaxSessionSeconds = 100 * 3600.0;
constexpr int kMaxNesting = 64;  // folders, lanes and warps inside each other

bool saneTime(double t) { return std::isfinite(t) && std::fabs(t) <= kMaxSessionSeconds; }

struct Reader {
    DawSession& out;
    double bpm = 120;
    std::map<QString, int> trackOf;                   // a track's (or its channel's) id -> track index
    std::map<QString, std::pair<int, int>> paramOf;   // a parameter's id -> (track, 0 volume / 1 pan)
    std::map<QString, QString> paramUnit;

    double seconds(double v, const QString& unit) const { return unit == "beats" ? v * 60.0 / std::max(1e-9, bpm) : v; }
    static double attr(const QDomElement& e, const char* name, double def = 0) {
        bool ok = false;
        const double v = e.attribute(name).toDouble(&ok);
        return ok ? v : def;
    }
    // A parameter's value in Montage's terms: decibels for a volume or gain (an amplitude converted), -1..1 for a pan.
    static double volumeDb(double v, const QString& unit) {
        if (unit == "linear") return v > 0 ? 20 * std::log10(v) : -144;
        return v;
    }
    static double panValue(double v, const QString& unit, double lo = 0, double hi = 1) {
        if (unit == "percent") return std::clamp(v / 100, -1.0, 1.0);
        if (unit == "normalized" || unit.isEmpty()) return std::clamp((v - lo) / std::max(1e-12, hi - lo) * 2 - 1, -1.0, 1.0);
        return std::clamp(v, -1.0, 1.0);
    }

    // A volume in normalized units is a fader's travel, whose law the file does not give (it is not decibels, nor an
    // amplitude): not guessed.
    static bool unknownVolume(const QString& unit) { return unit == "normalized"; }
    std::set<std::string> warnedOnce;
    bool warnedBus = false;
    void warnOnce(const std::string& w) {
        if (warnedOnce.insert(w).second) out.warnings.push_back(w);
    }

    // A track of the structure, and the folders' inside it (`folderMuted`: a folder around it is muted, so it is too).
    void track(const QDomElement& t, int depth = 0, bool folderMuted = false) {
        if (depth > kMaxNesting) {
            nestedTooDeep();
            return;
        }
        const QDomElement ch = t.firstChildElement("Channel");
        const QString role = ch.attribute("role");
        const bool isMaster = role == "master";
        // (a return's or VCA's channel is a bus, not a track of clips: what is sent to it is not carried, so it is left out)
        const bool isBus = role == "effect" || role == "vca";
        const QString content = t.attribute("contentType");
        const bool audio = content.isEmpty() || content.contains("audio");
        const bool muted = folderMuted || ch.firstChildElement("Mute").attribute("value") == "true";
        if (isBus && audio && !warnedBus) {
            out.warnings.push_back("Return and VCA channels are left out (\"" + t.attribute("name").toStdString() +
                                   "\" and any like it): what the tracks send to them is not carried");
            warnedBus = true;
        }
        if (!isMaster && !isBus && audio && !ch.isNull()) {
            DawTrack dt;
            dt.name = t.attribute("name").toStdString();
            dt.color = t.attribute("color").toStdString();
            dt.channels = std::max(1, ch.attribute("audioChannels", "2").toInt());
            dt.solo = ch.attribute("solo") == "true";
            const QDomElement vol = ch.firstChildElement("Volume"), pan = ch.firstChildElement("Pan");
            if (!vol.isNull()) dt.volumeDb = volumeDb(attr(vol, "value", 1), vol.attribute("unit"));
            if (vol.attribute("unit") == "linear" && vol.attribute("value").isEmpty()) dt.volumeDb = 0;
            if (unknownVolume(vol.attribute("unit"))) {
                dt.volumeDb = 0;
                out.warnings.push_back("Track \"" + dt.name + "\"'s fader is in normalized units, whose scale the file does not give: left at 0 dB");
            }
            if (!pan.isNull()) dt.pan = panValue(attr(pan, "value", 0.5), pan.attribute("unit"), attr(pan, "min", 0), attr(pan, "max", 1));
            dt.muted = muted;  // (its own mute, or a folder's around it)
            const int index = int(out.tracks.size());
            out.tracks.push_back(dt);
            trackOf[t.attribute("id")] = index;
            trackOf[ch.attribute("id")] = index;
            if (!vol.isNull()) paramOf[vol.attribute("id")] = {index, 0}, paramUnit[vol.attribute("id")] = vol.attribute("unit");
            if (!pan.isNull()) paramOf[pan.attribute("id")] = {index, 1}, paramUnit[pan.attribute("id")] = pan.attribute("unit");
        }
        for (QDomElement c = t.firstChildElement("Track"); !c.isNull(); c = c.nextSiblingElement("Track")) track(c, depth + 1, muted);  // (folders)
    }

    bool warnedDeep = false;
    void nestedTooDeep() {
        if (!warnedDeep) out.warnings.push_back("The session nests folders or lanes more than 64 deep: what is deeper is left out");
        warnedDeep = true;
    }

    // A lane of points: its times (in `unit`, less `origin`) as seconds, its values by `value`.
    std::vector<DawPoint> points(const QDomElement& pts, const QString& unit, double origin, const std::function<double(double)>& value) const {
        std::vector<DawPoint> out;
        for (QDomElement e = pts.firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) {
            if (e.tagName() != "RealPoint" && e.tagName() != "Point") continue;
            bool ok = false;
            const double v = e.attribute("value").toDouble(&ok);
            const double t = seconds(attr(e, "time"), unit) - origin;
            if (!ok || !std::isfinite(v) || !saneTime(t)) continue;
            out.push_back({t, value(v), e.attribute("interpolation") == "hold"});
        }
        std::stable_sort(out.begin(), out.end(), [](const DawPoint& a, const DawPoint& b) { return a.t < b.t; });
        return out;
    }

    // What a clip holds, in its content's time: the file and where the content's time is in it (a warp's map), and
    // the clip's own envelopes.
    struct Content {
        QString path;
        int channels = 2, sampleRate = 48000;
        double fileSeconds = 0;
        std::vector<std::pair<double, double>> warps;  // (content seconds, file seconds); empty: the same
        std::vector<DawPoint> gain, pan;               // times in content seconds
        std::vector<QDomElement> inner;                // clips inside it (Clips), in content time
        bool any = false;
    };
    void content(const QDomElement& e, const QString& unit, Content& c, int depth = 0) {
        if (depth > kMaxNesting) {
            nestedTooDeep();
            return;
        }
        const QString tag = e.tagName();
        const QString u = e.attribute("timeUnit", unit);
        if (tag == "Audio") {
            c.path = e.firstChildElement("File").attribute("path");
            c.channels = std::max(1, e.attribute("channels", "2").toInt());
            c.sampleRate = std::max(1, e.attribute("sampleRate", "48000").toInt());
            c.fileSeconds = attr(e, "duration");
            c.any = true;
        } else if (tag == "Warps") {
            const QString cu = e.attribute("contentTimeUnit", "seconds");
            for (QDomElement k = e.firstChildElement(); !k.isNull(); k = k.nextSiblingElement()) {
                if (k.tagName() == "Warp") {
                    const double at = seconds(attr(k, "time"), u), in = seconds(attr(k, "contentTime"), cu);
                    if (saneTime(at) && saneTime(in)) c.warps.emplace_back(at, in);  // (not a number: no order to sort)
                } else content(k, cu, c, depth + 1);
            }
            std::sort(c.warps.begin(), c.warps.end());
        } else if (tag == "Lanes") {
            for (QDomElement k = e.firstChildElement(); !k.isNull(); k = k.nextSiblingElement()) content(k, u, c, depth + 1);
        } else if (tag == "Clips") {
            for (QDomElement k = e.firstChildElement("Clip"); !k.isNull(); k = k.nextSiblingElement("Clip")) c.inner.push_back(k);
        } else if (tag == "Points") {
            const QDomElement target = e.firstChildElement("Target");
            const QString unitOf = e.attribute("unit");
            if (target.attribute("expression") == "gain" && unknownVolume(unitOf))
                warnOnce("A clip's gain is in normalized units, whose scale the file does not give: left out");
            else if (target.attribute("expression") == "gain")
                c.gain = points(e, u, 0, [unitOf](double v) { return volumeDb(v, unitOf); });
            else if (target.attribute("expression") == "pan")
                c.pan = points(e, u, 0, [unitOf](double v) { return panValue(v, unitOf); });
        }
    }
    static double warp(const std::vector<std::pair<double, double>>& w, double t) {
        if (w.empty()) return t;
        if (w.size() == 1) return w.front().second + (t - w.front().first);
        size_t i = 0;
        while (i + 2 < w.size() && t > w[i + 1].first) ++i;
        const double dt = w[i + 1].first - w[i].first;
        const double k = dt > 0 ? (w[i + 1].second - w[i].second) / dt : 1;
        return w[i].second + (t - w[i].first) * k;
    }

    // A clip at `offset` seconds (its parent's timeline time of content time 0) seen through [lo, hi] seconds.
    void clip(const QDomElement& e, int track, const QString& unit, double offset, double lo, double hi, int depth) {
        if (depth > 8) return;
        const double time = seconds(attr(e, "time"), unit) + offset;
        double duration = e.hasAttribute("duration") ? seconds(attr(e, "duration"), unit) : -1;
        const QString cu = e.attribute("contentTimeUnit", unit);
        const QString fu = e.attribute("fadeTimeUnit", unit);
        const double playStart = seconds(attr(e, "playStart"), cu);
        Content c;
        for (QDomElement k = e.firstChildElement(); !k.isNull(); k = k.nextSiblingElement()) content(k, cu, c);
        if (duration < 0) duration = c.fileSeconds > 0 ? c.fileSeconds - playStart : 0;
        if (!saneTime(time) || !saneTime(duration) || !saneTime(playStart) || !saneTime(c.fileSeconds)) {
            out.warnings.push_back("\"" + e.attribute("name").toStdString() + "\" is left out: its time or length is not a number or over 100 hours");
            return;
        }
        const double from = std::max(time, lo), to = std::min(time + duration, hi);
        if (to <= from + 1e-9) return;
        if (!c.inner.empty()) {
            // Clips inside it: in its content's time, from playStart at its start.
            for (const QDomElement& k : c.inner) clip(k, track, cu, time - playStart, from, to, depth + 1);
            return;
        }
        if (!c.any || c.path.isEmpty()) return;
        DawClip d;
        d.track = track;
        d.path = c.path.toStdString();
        d.name = e.attribute("name").toStdString();
        d.enabled = e.attribute("enable", "true") != "false";
        d.channels = c.channels;
        d.sampleRate = c.sampleRate;
        d.fileSeconds = c.fileSeconds;
        d.time = from;
        d.duration = to - from;
        const double content0 = playStart + (from - time);  // the content's time where it starts sounding
        d.source = warp(c.warps, content0);
        d.speed = c.warps.size() >= 2 ? (warp(c.warps, content0 + 1) - d.source) : 1;
        if (!saneTime(d.source) || !std::isfinite(d.speed) || std::fabs(d.speed) > 1e6) {
            out.warnings.push_back("\"" + d.name + "\" is left out: its warps put it outside its file");
            return;
        }
        // (fades belong to the clip's own ends: cut off by the clip around it, they are gone; no longer than the clip)
        const auto fade = [&](const char* name) {
            const double f = seconds(attr(e, name), fu);
            return std::isfinite(f) ? std::clamp(f, 0.0, d.duration) : 0.0;
        };
        if (std::fabs(from - time) < 1e-9) d.fadeIn = fade("fadeInTime");
        if (std::fabs(to - (time + duration)) < 1e-9) d.fadeOut = fade("fadeOutTime");
        for (DawPoint pt : c.gain) d.gain.push_back({pt.t - content0, pt.v, pt.hold});
        for (DawPoint pt : c.pan) d.pan.push_back({pt.t - content0, pt.v, pt.hold});
        out.clips.push_back(std::move(d));
    }

    void lanes(const QDomElement& e, int track, const QString& unit, int depth = 0) {
        if (depth > kMaxNesting) {
            nestedTooDeep();
            return;
        }
        const QString u = e.attribute("timeUnit", unit);
        if (e.hasAttribute("track")) {
            auto it = trackOf.find(e.attribute("track"));
            track = it == trackOf.end() ? -1 : it->second;
        }
        for (QDomElement k = e.firstChildElement(); !k.isNull(); k = k.nextSiblingElement()) {
            if (k.tagName() == "Lanes") {
                lanes(k, track, u, depth + 1);
            } else if (k.tagName() == "Clips" && track >= 0) {
                const QString cu = k.attribute("timeUnit", u);
                for (QDomElement c = k.firstChildElement("Clip"); !c.isNull(); c = c.nextSiblingElement("Clip"))
                    clip(c, track, cu, 0, -1e300, 1e300, 0);
            } else if (k.tagName() == "Points") {
                const QString id = k.firstChildElement("Target").attribute("parameter");
                auto it = paramOf.find(id);
                if (it == paramOf.end()) continue;
                const QString pu = k.attribute("unit", paramUnit[id]);
                DawTrack& t = out.tracks[size_t(it->second.first)];
                if (it->second.second == 0 && unknownVolume(pu))
                    out.warnings.push_back("Track \"" + t.name + "\"'s volume automation is in normalized units, whose scale the file does not give: left out");
                else if (it->second.second == 0) t.volume = points(k, k.attribute("timeUnit", u), 0, [pu](double v) { return volumeDb(v, pu); });
                else t.panLane = points(k, k.attribute("timeUnit", u), 0, [pu](double v) { return panValue(v, pu); });
            }
        }
    }
};

}  // namespace

bool readDawProjectXml(const std::string& xml, DawSession& out, std::string* error) {
    QDomDocument doc;
    if (!doc.setContent(QByteArray::fromStdString(xml))) {
        if (error) *error = "Not a DAW session: project.xml is not XML";
        return false;
    }
    const QDomElement root = doc.documentElement();
    if (root.tagName() != "Project") {
        if (error) *error = "Not a DAW session: project.xml holds no Project";
        return false;
    }
    out = DawSession();
    Reader r{out};
    const QDomElement tempo = root.firstChildElement("Transport").firstChildElement("Tempo");
    if (!tempo.isNull()) r.bpm = std::max(1.0, Reader::attr(tempo, "value", 120));
    const QDomElement structure = root.firstChildElement("Structure");
    for (QDomElement t = structure.firstChildElement("Track"); !t.isNull(); t = t.nextSiblingElement("Track")) r.track(t);
    const QDomElement arrangement = root.firstChildElement("Arrangement");
    for (QDomElement l = arrangement.firstChildElement("Lanes"); !l.isNull(); l = l.nextSiblingElement("Lanes")) r.lanes(l, -1, "beats");
    for (QDomElement m = arrangement.firstChildElement("Markers").firstChildElement("Marker"); !m.isNull(); m = m.nextSiblingElement("Marker")) {
        const double at = r.seconds(Reader::attr(m, "time"), arrangement.firstChildElement("Lanes").attribute("timeUnit", "beats"));
        if (saneTime(at)) out.markers.push_back({at, m.attribute("name").toStdString(), m.attribute("comment").toStdString()});
    }
    if (tempo.isNull() && arrangement.firstChildElement("Lanes").attribute("timeUnit", "beats") == "beats")
        out.warnings.push_back("The session has no tempo: beats read at 120 a minute");
    if (!arrangement.firstChildElement("TempoAutomation").isNull())
        out.warnings.push_back("The session's tempo changes: beats are read at its first tempo");
    return true;
}

namespace {

// An embedded file's name as a path inside the session's media folder, or empty when it would leave it: absolute
// (either kind of slash, a drive or a share), or climbing out through "..".
QString embeddedName(const QString& name) {
    QString n = name;
    n.replace('\\', '/');
    if (n.isEmpty() || n.startsWith('/') || n.contains(':') || n.contains(QChar(0))) return {};
    const QString clean = QDir::cleanPath(n);
    if (clean.isEmpty() || clean == "." || clean == ".." || clean.startsWith("../") || clean.startsWith('/')) return {};
    for (const QString& part : clean.split('/'))
        if (part == ".." || part.isEmpty()) return {};
    return clean;
}

}  // namespace

bool readDawProject(const std::string& path, DawSession& out, std::string* error) {
    ZipReader zip;
    if (!zip.openFile(path)) {
        if (error) *error = "Not a DAW session (not a ZIP): " + path;
        return false;
    }
    std::string xml;
    if (!zip.read("project.xml", xml, error)) {
        if (error && error->empty()) *error = "The session holds no project.xml";
        return false;
    }
    if (!readDawProjectXml(xml, out, error)) return false;
    const QFileInfo info(qs(path));
    const QDir base = info.absoluteDir();
    const QString unpacked = base.filePath(info.completeBaseName() + " Media");
    for (DawClip& d : out.clips) {
        const QString file = qs(d.path);
        if (QFileInfo(file).isAbsolute() && QFileInfo::exists(file)) continue;
        if (const ZipReader::Entry* e = zip.find(d.path)) {
            // Embedded: unpacked beside the session, once, and only inside its media folder (a name that climbs out of
            // it, or is a whole path of its own, is refused: the session cannot put a file anywhere else on disk).
            const QString inside = embeddedName(file);
            if (inside.isEmpty()) {
                out.warnings.push_back("Not unpacked: \"" + d.path + "\" would land outside the session's media folder");
                d.path = QFileInfo(base.filePath(QFileInfo(file).fileName())).absoluteFilePath().toStdString();  // (offline)
                continue;
            }
            const QString to = QDir(unpacked).filePath(inside);
            // (Nor through a link: a media folder, or a folder in it, that is a link to elsewhere, or a link where the
            // file would go, would have the file written wherever it points. Each part of the path is looked at as it
            // is on disk before anything is made; an existing file is still read, as it is beside the session.)
            bool linked = false;
            {
                QString at = unpacked;
                const QStringList parts = inside.split('/');
                for (qsizetype i = -1; i < parts.size() && !linked; ++i) {
                    if (i >= 0) at += '/' + parts[i];
                    const QFileInfo fi(at);
                    linked = fi.isSymLink() || fi.isShortcut() || fi.isJunction();
                    if (!linked && !fi.exists()) break;  // (nothing further along is there yet)
                }
            }
            if (!QFileInfo::exists(to) && linked) {
                out.warnings.push_back("Not unpacked: \"" + d.path + "\" would be written through a link out of the session's media folder");
                d.path = QFileInfo(base.filePath(QFileInfo(file).fileName())).absoluteFilePath().toStdString();  // (offline)
                continue;
            }
            if (!QFileInfo::exists(to)) {
                std::string bytes;
                QDir().mkpath(QFileInfo(to).absolutePath());
                QFile f(to);
                if (!zip.read(*e, bytes) || !f.open(QIODevice::WriteOnly) || f.write(bytes.data(), qint64(bytes.size())) != qint64(bytes.size())) {
                    out.warnings.push_back("Cannot unpack " + d.path);
                    continue;
                }
            }
            d.path = QFileInfo(to).absoluteFilePath().toStdString();
        } else if (!QFileInfo(file).isAbsolute()) {
            d.path = QFileInfo(base.filePath(file)).absoluteFilePath().toStdString();
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// From a session to Montage's clips

namespace {

// Where a session's clip goes on Montage's timeline (frames: whole at the start and end, with the silent parts of its
// first and last frames), and the fades and crossfades of a track.
struct Placement {
    size_t clip = 0;  // index in the session's clips
    FrameTime start = 0, duration = 1;
    double head = 0, tail = 0, sourceIn = 0, speed = 1;
    double zero = 0;  // the clip frame where its envelopes' time 0 is
};
struct PlannedFade {
    long a = -1, b = -1;  // indexes into the track's placements (-1: none)
    FrameTime length = 0;
};
struct TrackPlan {
    std::vector<Placement> place;
    std::vector<PlannedFade> fades;
};

// The points of a lane (in time order) that set its values over [from, to]: those inside, and the nearest on each side,
// their times less `shift`. Where several nearest points share their time the last two of them are taken: the value held
// up to that time and the value from it on, which are all laneParam makes of them. (So a clip cut into many pieces holds
// a point more than once only as the neighbour of a piece, two at each end, however many points the lane has.)
std::vector<DawPoint> laneOver(const std::vector<DawPoint>& lane, double from, double to, double shift) {
    const auto early = [](const DawPoint& p, double t) { return p.t < t; };
    const auto late = [](double t, const DawPoint& p) { return t < p.t; };
    const auto lo = std::lower_bound(lane.begin(), lane.end(), from, early);
    const auto hi = std::upper_bound(lo, lane.end(), to, late);
    auto before = lo;  // [before, lo): the nearest earlier ones
    for (int k = 0; k < 2 && before != lane.begin() && std::prev(before)->t == std::prev(lo)->t; ++k) --before;
    const auto end = hi == lane.end() ? hi : std::upper_bound(hi, lane.end(), hi->t, late);
    auto after = end;  // [after, end): the nearest later ones
    for (int k = 0; k < 2 && after != hi; ++k) --after;
    std::vector<DawPoint> out(before, hi);
    out.insert(out.end(), after, end);
    for (DawPoint& p : out) p.t -= shift;
    return out;
}

// A clip that holds another inside it on its track (the other on top, as a DAW plays it) split in two around it: its
// first part runs into the inner clip (over the inner one's fade in, a crossfade), its second from the inner clip's
// fade out on. Montage's clips on a track follow one another, so the outer one would otherwise be cut where the inner
// one starts, and the inner one meet it in the middle of their overlap. Returns how many it split.
// Each track's clips are gone through once in time order, each part made put in its place in that order (the second
// part starts after the clip it came from, so it is come to in turn and split again around the next clip inside it);
// each part keeps only the points of the outer clip's gain and pan that it plays, taken once every split is made (the
// points were copied on to the rest of the clip at each split: 100,000 points round 100,000 clips, 10^10 copies). A
// crafted session (thousands of clips inside one, or all overlapping) is bounded: at most 100,000 splits and 2^26 clips
// looked at.
int splitContained(DawSession& session) {
    constexpr int kMostSplits = 100000;
    constexpr size_t kMostLooks = size_t(1) << 26;
    int splits = 0;
    size_t looks = 0;
    bool bounded = false;
    // The gain and pan of a clip that was split, in time order, shared by its parts, and where each part starts in them.
    struct Lanes {
        std::vector<DawPoint> gain, pan;
    };
    std::map<size_t, std::pair<std::shared_ptr<const Lanes>, double>> parts;
    // (by time, then as the session gives them: a part made later comes after a clip that starts with it)
    std::map<int, std::set<std::pair<double, size_t>>> tracks;
    for (size_t i = 0; i < session.clips.size(); ++i) tracks[session.clips[i].track].insert({session.clips[i].time, i});
    for (auto& [track, order] : tracks) {
        for (auto k = order.begin(); k != order.end() && !bounded; ++k) {
            const size_t oi = k->second;
            for (auto m = std::next(k); m != order.end(); ++m) {
                if (++looks > kMostLooks || splits >= kMostSplits) {
                    bounded = true;
                    break;
                }
                const DawClip& outer = session.clips[oi];
                const DawClip& inner = session.clips[m->second];
                const double outerEnd = outer.time + outer.duration, innerEnd = inner.time + inner.duration;
                if (inner.time >= outerEnd) break;
                if (inner.time <= outer.time + 1e-9 || innerEnd >= outerEnd - 1e-9) continue;
                DawClip& o = session.clips[oi];
                auto part = parts.find(oi);
                if (part == parts.end()) {
                    auto lanes = std::make_shared<Lanes>();
                    lanes->gain = std::move(o.gain), lanes->pan = std::move(o.pan);
                    for (std::vector<DawPoint>* lane : {&lanes->gain, &lanes->pan})
                        if (!std::is_sorted(lane->begin(), lane->end(), [](const DawPoint& a, const DawPoint& b) { return a.t < b.t; }))
                            std::stable_sort(lane->begin(), lane->end(), [](const DawPoint& a, const DawPoint& b) { return a.t < b.t; });
                    o.gain.clear(), o.pan.clear();
                    part = parts.emplace(oi, std::make_pair(std::move(lanes), 0.0)).first;
                }
                DawClip second = o;  // (its lanes taken out: a copy of the rest)
                const double innerFadeIn = inner.fadeIn, innerFadeOut = inner.fadeOut, innerTime = inner.time;
                o.duration = std::min(innerTime + innerFadeIn, innerEnd) - o.time;
                o.fadeOut = innerFadeIn;
                const double from = std::max(innerEnd - innerFadeOut, o.time + o.duration);
                const double shift = from - o.time;
                second.time = from;
                second.duration = outerEnd - from;
                second.source = o.source + shift * o.speed;
                second.fadeIn = innerFadeOut;
                const size_t index = session.clips.size();
                parts.emplace(index, std::make_pair(part->second.first, part->second.second + shift));
                session.clips.push_back(std::move(second));
                order.insert({from, index});
                ++splits;
                break;  // (nothing else of this part lies inside it: the next clip it held is in the second part)
            }
        }
    }
    for (const auto& [index, part] : parts) {
        DawClip& c = session.clips[index];
        c.gain = laneOver(part.first->gain, part.second, part.second + c.duration, part.second);
        c.pan = laneOver(part.first->pan, part.second, part.second + c.duration, part.second);
    }
    if (bounded)
        session.warnings.push_back("The session has more clips inside one another than are split apart: the rest are left overlapping");
    return splits;
}

TrackPlan planTrack(const DawSession& session, std::vector<size_t> idx, double F, std::vector<std::string>& warnings) {
    const double SR = double(std::max(1, session.sampleRate));
    const auto snap = [&](double seconds) { return std::round(seconds * SR) / SR * F; };  // (to the sample, in frames)
    std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return session.clips[a].time < session.clips[b].time; });
    const size_t n = idx.size();
    std::vector<double> x0(n), x1(n);
    std::vector<FrameTime> cutIn(n, -1), cutOut(n, -1);
    TrackPlan plan;
    for (size_t i = 0; i < n; ++i) {
        const DawClip& d = session.clips[idx[i]];
        x0[i] = snap(d.time);
        x1[i] = std::max(x0[i] + 1e-6, snap(d.time + d.duration));
    }
    for (size_t i = 0; i + 1 < n; ++i) {
        const DawClip& a = session.clips[idx[i]];
        const DawClip& b = session.clips[idx[i + 1]];
        const double overlap = x1[i] - x0[i + 1];
        if (overlap <= 1e-6) continue;
        if (a.fadeOut > 0 || b.fadeIn > 0) {
            // A crossfade: Montage's clips meet at the middle of the overlap (as its transitions are centred on the cut).
            const FrameTime length = std::max<FrameTime>(1, FrameTime(roundedNumber(overlap)));
            const FrameTime from = FrameTime(roundedNumber(x0[i + 1]));
            cutOut[i] = cutIn[i + 1] = from + length / 2;
            plan.fades.push_back({long(i), long(i + 1), length});
        } else {
            x1[i] = x0[i + 1];
            warnings.push_back("\"" + a.name + "\" overlapped \"" + b.name + "\" without fades: it now ends where that starts");
        }
    }
    for (size_t i = 0; i < n; ++i) {
        const DawClip& d = session.clips[idx[i]];
        Placement pl;
        pl.clip = idx[i];
        pl.speed = std::max(0.01, d.speed);
        double s0 = x0[i], s1 = x1[i];
        FrameTime start = cutIn[i] >= 0 ? cutIn[i] : wholeNumber(std::floor(s0 + 1e-6));
        FrameTime end = cutOut[i] >= 0 ? cutOut[i] : wholeNumber(std::ceil(s1 - 1e-6));
        if (cutIn[i] < 0) pl.head = std::max(0.0, s0 - double(start));
        if (cutOut[i] < 0) pl.tail = std::max(0.0, double(end) - s1);
        if (pl.head < 1e-6) pl.head = 0;
        if (pl.tail < 1e-6) pl.tail = 0;
        end = std::max(end, start + 1);
        pl.start = start;
        pl.duration = end - start;
        // The file's position (sequence frames) at the clip's first frame.
        pl.sourceIn = d.source * F + (double(start) - s0) * pl.speed;
        pl.zero = s0 - double(start);
        plan.place.push_back(pl);
        // Fades of its own (not crossfades), each over the clip's edge frame and the part of it that sounds.
        if (cutIn[i] < 0 && d.fadeIn > 0)
            if (const FrameTime len = FrameTime(roundedNumber(d.fadeIn * F + pl.head)); len >= 1) plan.fades.push_back({-1, long(i), len});
        if (cutOut[i] < 0 && d.fadeOut > 0)
            if (const FrameTime len = FrameTime(roundedNumber(d.fadeOut * F + pl.tail)); len >= 1) plan.fades.push_back({long(i), -1, len});
    }
    return plan;
}

// The media item for a file: the project's own with that path, else probed, else offline with what the session says.
Id mediaFor(Project& p, const DawClip& d, const MediaProber& probe) {
    for (const MediaItem& m : p.media)
        if (m.path == d.path || uninterpretedPath(m.path) == d.path) return m.id;
    MediaItem m;
    m.id = p.newId();
    m.name = QFileInfo(qs(d.path)).fileName().toStdString();
    if (QFileInfo::exists(qs(d.path)) && probe) {
        MediaItem probed = m;
        if (probe(d.path, probed)) {
            probed.id = m.id;
            p.media.push_back(probed);
            return m.id;
        }
    }
    m.path = d.path;
    m.kind = MediaKind::Audio;
    m.hasAudio = true;
    m.channels = d.channels;
    m.sampleRate = d.sampleRate;
    m.duration = d.fileSeconds > 0 ? d.fileSeconds : d.source + d.duration * d.speed;
    p.media.push_back(m);
    return m.id;
}

void applyEnvelopes(Project& p, Clip& c, const DawClip& d, const Placement& pl, double F) {
    if (c.audio.empty()) c.audio = makeEffect(p, "volume");
    c.audio.params["gain_db"] = laneParam(d.gain, pl.zero, F, 0);
    c.audio.params["pan"] = laneParam(d.pan, pl.zero, F, 0);
}

}  // namespace

ImportResult importDawProject(Project& p, const std::string& path, Rational fps, const MediaProber& probe) {
    ImportResult bad;
    DawSession session;
    if (!readDawProject(path, session, &bad.error)) return bad;
    TimelineBuilder b(p, QFileInfo(qs(path)).completeBaseName().toStdString(), fps, probe);
    const double F = fps.valid() ? fps.toDouble() : 25.0;
    session.rate = F;
    splitContained(session);
    std::vector<std::string> warnings = session.warnings;  // (the reader's, and any of the splitting's)
    for (size_t ti = 0; ti < session.tracks.size(); ++ti) {
        const DawTrack& dt = session.tracks[ti];
        Track& t = b.track(TrackKind::Audio, int(ti));
        if (!dt.name.empty()) t.name = dt.name;
        if (!dt.color.empty()) t.color = dt.color;
        t.volumeDb = dt.volumeDb;
        t.pan = dt.pan;
        t.muted = dt.muted;
        t.solo = dt.solo;
        if (!dt.volume.empty()) t.volumeAuto = laneParam(dt.volume, 0, F, dt.volumeDb);
        if (!dt.panLane.empty()) t.panAuto = laneParam(dt.panLane, 0, F, dt.pan);
        if (dt.volume.size() > 1 || dt.panLane.size() > 1) t.automation = int(AutomationMode::Read);
        std::vector<size_t> idx;
        for (size_t i = 0; i < session.clips.size(); ++i)
            if (session.clips[i].track == int(ti)) idx.push_back(i);
        const TrackPlan plan = planTrack(session, idx, F, warnings);
        std::vector<Id> ids;
        for (const Placement& pl : plan.place) {
            const DawClip& d = session.clips[pl.clip];
            const Id mid = b.media(d.path, {}, false, true, d.fileSeconds > 0 ? d.fileSeconds : d.source + d.duration * d.speed);
            Clip* c = b.addClip(TrackKind::Audio, int(ti), mid, pl.start, pl.duration, pl.sourceIn, d.name);
            if (!c) {
                ids.push_back(0);
                continue;
            }
            c->head = pl.head, c->tail = pl.tail, c->speed = pl.speed, c->enabled = d.enabled;
            applyEnvelopes(p, *c, d, pl, F);
            ids.push_back(c->id);
        }
        for (const PlannedFade& f : plan.fades) {
            const Id a = f.a >= 0 ? ids[size_t(f.a)] : 0, bb = f.b >= 0 ? ids[size_t(f.b)] : 0;
            if (a || bb) b.addTransition(TrackKind::Audio, int(ti), a, bb, f.length, "crossfade");
        }
    }
    for (const DawMarker& m : session.markers) {
        Marker mk;
        const double at = m.time * F;
        mk.t = wholeNumber(std::floor(at + 1e-6));
        mk.sub = std::max(0.0, at - double(mk.t)) < 1e-6 ? 0 : at - double(mk.t);
        mk.name = m.name;
        mk.comment = m.comment;
        b.sequence().markers.push_back(mk);
    }
    for (const std::string& w : warnings) b.warn(w);
    return b.finish();
}

// ---------------------------------------------------------------------------------------------------------------------
// Taking a session's edits back

DawUpdateResult updateFromDawSession(Project& p, Sequence& s, const DawSession& sessionIn, const MediaProber& probe) {
    DawUpdateResult res;
    const double F = s.fpsValue();
    const DawSession written = dawSessionOf(p, s);
    DawSession session = sessionIn;
    session.sampleRate = written.sampleRate;
    res.warnings = session.warnings;

    // The session's tracks matched to the sequence's: by name, then where it was (a track renamed in place), else a new
    // track; a track added or moved in the session keeps its clips under its own name.
    std::vector<int> trackOf(session.tracks.size(), -1);
    {
        std::vector<char> usedT(written.tracks.size(), 0);
        auto unique = [](const std::vector<DawTrack>& tracks, const std::string& name) {
            return std::count_if(tracks.begin(), tracks.end(), [&](const DawTrack& t) { return t.name == name; }) == 1;
        };
        for (size_t ti = 0; ti < session.tracks.size(); ++ti) {
            const std::string& name = session.tracks[ti].name;
            if (name.empty() || !unique(session.tracks, name) || !unique(written.tracks, name)) continue;
            for (size_t wi = 0; wi < written.tracks.size(); ++wi)
                if (!usedT[wi] && written.tracks[wi].name == name) trackOf[ti] = int(wi), usedT[wi] = 1;
        }
        for (size_t ti = 0; ti < session.tracks.size(); ++ti)
            if (trackOf[ti] < 0 && ti < written.tracks.size() && !usedT[ti]) {
                // (where it was, unless the track there has a name the session still has elsewhere)
                const std::string& was = written.tracks[ti].name;
                if (std::none_of(session.tracks.begin(), session.tracks.end(), [&](const DawTrack& t) { return !was.empty() && t.name == was; }))
                    trackOf[ti] = int(ti), usedT[ti] = 1;
            }
        size_t next = std::max(s.audioTracks.size(), written.tracks.size());
        for (size_t ti = 0; ti < session.tracks.size(); ++ti)
            if (trackOf[ti] < 0) trackOf[ti] = int(next++);
        for (DawClip& d : session.clips)
            d.track = d.track >= 0 && size_t(d.track) < trackOf.size() ? trackOf[size_t(d.track)] : (trackOf.empty() ? 0 : trackOf[0]);
    }

    // Each clip read matched to a clip written: the same file, then the same track, then the least moved (where it
    // sits in the file is kept by a move, where it sits against the timeline by a trim).
    struct Pair {
        double score;
        size_t r, w;
    };
    std::vector<Pair> pairs;
    for (size_t r = 0; r < session.clips.size(); ++r)
        for (size_t w = 0; w < written.clips.size(); ++w) {
            const DawClip& a = session.clips[r];
            const DawClip& b = written.clips[w];
            if (a.path != b.path) continue;
            const double sync = std::fabs((a.time - a.source / a.speed) - (b.time - b.source / b.speed));
            const double place = std::fabs(a.source - b.source);
            const double score = (a.track == b.track ? 0 : 1e6) + std::min(sync, place) + 1e-3 * std::fabs(a.time - b.time);
            pairs.push_back({score, r, w});
        }
    std::stable_sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.score < b.score; });
    std::vector<long> matchOf(session.clips.size(), -1);
    std::vector<char> usedW(written.clips.size(), 0);
    for (const Pair& pr : pairs)
        if (matchOf[pr.r] < 0 && !usedW[pr.w]) matchOf[pr.r] = long(pr.w), usedW[pr.w] = 1;
    for (size_t r = 0; r < session.clips.size(); ++r) session.clips[r].clip = matchOf[r] >= 0 ? written.clips[size_t(matchOf[r])].clip : 0;
    // (a clip inside another: the outer one in two around it, both halves from the clip it was)
    splitContained(session);
    res.warnings.insert(res.warnings.end(), session.warnings.begin() + std::ptrdiff_t(std::min(res.warnings.size(), session.warnings.size())),
                        session.warnings.end());

    // Tracks: the session's, each's fader, pan, mute and automation where they differ from what was written; new ones
    // with the session's name and colour.
    int highest = -1;
    for (int m : trackOf) highest = std::max(highest, m);
    while (int(s.audioTracks.size()) <= highest) edit::addTrack(p, s, TrackKind::Audio);
    for (size_t si = 0; si < session.tracks.size(); ++si) {
        const size_t ti = size_t(trackOf[si]);
        const DawTrack& r = session.tracks[si];
        Track& t = s.audioTracks[ti];
        if (ti >= written.tracks.size()) {
            if (!r.name.empty()) t.name = r.name;
            if (!r.color.empty()) t.color = r.color;
            t.volumeDb = r.volumeDb, t.pan = r.pan, t.muted = r.muted, t.solo = r.solo;
            if (!r.volume.empty()) t.volumeAuto = laneParam(r.volume, 0, F, r.volumeDb);
            if (!r.panLane.empty()) t.panAuto = laneParam(r.panLane, 0, F, r.pan);
            if (r.volume.size() > 1 || r.panLane.size() > 1) t.automation = int(AutomationMode::Read);
            ++res.tracks;
            continue;
        }
        const DawTrack& w = written.tracks[ti];
        bool changed = false;
        if (std::fabs(r.volumeDb - w.volumeDb) > 1e-6) t.volumeDb = r.volumeDb, changed = true;
        if (std::fabs(r.pan - w.pan) > 1e-6) t.pan = r.pan, changed = true;
        if (r.muted != w.muted) t.muted = r.muted, changed = true;
        if (r.solo != w.solo) t.solo = r.solo, changed = true;
        if (!r.name.empty() && r.name != w.name) t.name = r.name, changed = true;  // (renamed in the session)
        if (!sameLane(r.volume, w.volume)) {
            t.volumeAuto = r.volume.empty() ? Param() : laneParam(r.volume, 0, F, t.volumeDb);
            changed = true;
        }
        if (!sameLane(r.panLane, w.panLane)) {
            t.panAuto = r.panLane.empty() ? Param() : laneParam(r.panLane, 0, F, t.pan);
            changed = true;
        }
        if (changed && (r.volume.size() > 1 || r.panLane.size() > 1) && !automationReads(trackAutomation(t))) t.automation = int(AutomationMode::Read);
        res.tracks += changed;
    }

    // Clips written that the session no longer has: removed (with their fades).
    std::set<Id> keep;
    for (const DawClip& d : session.clips)
        if (d.clip) keep.insert(d.clip);
    std::map<Id, Clip> taken;  // the clips matched, out of their tracks until placed again
    for (Track& t : s.audioTracks) {
        for (auto it = t.clips.begin(); it != t.clips.end();) {
            const bool writtenClip = std::any_of(written.clips.begin(), written.clips.end(), [&](const DawClip& w) { return w.clip == it->id; });
            if (!writtenClip) {
                ++it;
                continue;
            }
            if (!keep.count(it->id)) ++res.removed;
            else taken[it->id] = *it;
            it = t.clips.erase(it);
        }
    }
    // Where each written clip went when written (its track's plan), to tell an unchanged clip that its neighbours now
    // push about (cut short by one moved into it) from one left as it was.
    std::map<Id, Placement> wasPlaced;
    {
        std::vector<std::string> ignored;
        for (size_t ti = 0; ti < written.tracks.size(); ++ti) {
            std::vector<size_t> idx;
            for (size_t i = 0; i < written.clips.size(); ++i)
                if (written.clips[i].track == int(ti)) idx.push_back(i);
            for (const Placement& pl : planTrack(written, idx, F, ignored).place) wasPlaced[written.clips[pl.clip].clip] = pl;
        }
    }
    std::set<Id> placedOnce;  // (a clip split in two: its second half a copy of its own)
    // Each track's clips from the session placed (a matched clip keeps everything the session does not change).
    for (size_t ti = 0; ti < s.audioTracks.size(); ++ti) {
        Track& t = s.audioTracks[ti];
        std::vector<size_t> idx;
        for (size_t i = 0; i < session.clips.size(); ++i)
            if (session.clips[i].track == int(ti)) idx.push_back(i);
        const TrackPlan plan = planTrack(session, idx, F, res.warnings);
        std::vector<Id> ids;
        for (const Placement& pl : plan.place) {
            const DawClip& d = session.clips[pl.clip];
            Clip c;
            const DawClip* w = nullptr;
            if (d.clip && taken.count(d.clip)) {
                c = taken[d.clip];
                for (const DawClip& x : written.clips)
                    if (x.clip == d.clip) w = &x;
                if (!placedOnce.insert(d.clip).second) {
                    c.id = p.newId();
                    if (!c.audio.empty()) c.audio.id = p.newId();
                    if (!c.motion.empty()) c.motion.id = p.newId();
                    if (!c.timing.empty()) c.timing.id = p.newId();
                    for (Effect& e : c.effects) e.id = p.newId();
                }
            } else {
                const Id mid = mediaFor(p, d, probe);
                c = makeClip(p, *p.findMedia(mid), TrackKind::Audio, s);
                c.name = d.name.empty() ? c.name : d.name;
                ++res.added;
            }
            // Where it sits: changed only beyond half a sample (what was written comes back to the sample).
            const double half = 0.5 / double(std::max(1, written.sampleRate));
            const bool moved = w && (std::fabs(d.time - w->time) > half || w->track != d.track);
            bool trimmed = w && (std::fabs(d.duration - w->duration) > half || std::fabs(d.source - w->source) > half || std::fabs(d.speed - w->speed) > 1e-9);
            if (w && !moved && !trimmed) {
                // (as written, but placed otherwise now: a neighbour moved into it, or a crossfade's length changed)
                const auto was = wasPlaced.find(d.clip);
                trimmed = was == wasPlaced.end() || was->second.start != pl.start || was->second.duration != pl.duration ||
                          std::fabs(was->second.head - pl.head) > 1e-6 || std::fabs(was->second.tail - pl.tail) > 1e-6 ||
                          std::fabs(was->second.sourceIn - pl.sourceIn) > 1e-6;
            }
            if (!w || moved || trimmed) {
                c.start = pl.start, c.duration = pl.duration, c.head = pl.head, c.tail = pl.tail, c.sourceIn = pl.sourceIn;
                if (!w || std::fabs(d.speed - w->speed) > 1e-9) c.speed = pl.speed, c.reverse = false;
                if (w && moved && !trimmed) ++res.moved;
                else if (w) ++res.trimmed;
            }
            if (w && d.enabled != w->enabled) c.enabled = d.enabled, ++res.trimmed;
            if (!w) c.enabled = d.enabled;
            // Its envelopes: its own keys, easings and expressions kept where they are as written.
            if (c.audio.empty()) c.audio = makeEffect(p, "volume");
            if (!w || !sameLane(d.gain, w->gain)) {
                c.audio.params["gain_db"] = laneParam(d.gain, pl.zero, F, 0);
                res.gains += w != nullptr;
            }
            if (!w || !sameLane(d.pan, w->pan)) {
                c.audio.params["pan"] = laneParam(d.pan, pl.zero, F, 0);
                res.pans += w != nullptr;
            }
            ids.push_back(c.id);
            t.clips.push_back(c);
        }
        std::stable_sort(t.clips.begin(), t.clips.end(), [](const Clip& a, const Clip& b) { return a.start < b.start; });
        // Fades and crossfades: as the session has them, keeping a transition's kind where its clips keep it.
        std::vector<Transition> fades;
        for (const PlannedFade& f : plan.fades) {
            Transition tr;
            tr.clipA = f.a >= 0 ? ids[size_t(f.a)] : 0;
            tr.clipB = f.b >= 0 ? ids[size_t(f.b)] : 0;
            tr.duration = f.length;
            tr.type = "crossfade";
            const auto same = std::find_if(t.transitions.begin(), t.transitions.end(), [&](const Transition& x) { return x.clipA == tr.clipA && x.clipB == tr.clipB; });
            if (same != t.transitions.end()) {
                const FrameTime was = same->duration;
                tr = *same;
                tr.duration = f.length;
                res.fades += was != f.length;
            } else {
                tr.id = p.newId();
                ++res.fades;
            }
            fades.push_back(tr);
        }
        // Transitions of clips the session does not hold (on this track still) are kept as they were; the rest are the
        // session's.
        std::set<Id> onTrack, sessionClips(ids.begin(), ids.end());
        for (const Clip& c : t.clips) onTrack.insert(c.id);
        for (const Transition& x : t.transitions) {
            const bool valid = (!x.clipA || onTrack.count(x.clipA)) && (!x.clipB || onTrack.count(x.clipB));
            const bool ours = sessionClips.count(x.clipA) || sessionClips.count(x.clipB);
            if (valid && !ours) fades.push_back(x);
            else if (std::none_of(fades.begin(), fades.end(), [&](const Transition& f) { return f.id == x.id; })) ++res.fades;
        }
        // (in the order they were, new ones after)
        std::vector<Transition> ordered;
        for (const Transition& x : t.transitions)
            for (const Transition& f : fades)
                if (f.id == x.id) ordered.push_back(f);
        for (const Transition& f : fades)
            if (std::none_of(t.transitions.begin(), t.transitions.end(), [&](const Transition& x) { return x.id == f.id; })) ordered.push_back(f);
        t.transitions = std::move(ordered);
    }

    // Markers: by name, moved where the session has them; new ones added, ones it no longer has removed.
    {
        std::vector<Marker> markers;
        std::vector<char> usedM(s.markers.size(), 0);
        int changes = 0;
        const double half = 0.5 / double(std::max(1, written.sampleRate));
        for (const DawMarker& m : session.markers) {
            const double at = m.time * F;
            long best = -1;
            double bestD = 1e300;
            for (size_t i = 0; i < s.markers.size(); ++i)
                if (!usedM[i] && s.markers[i].name == m.name) {
                    const double dd = std::fabs(double(s.markers[i].t) + s.markers[i].sub - at);
                    if (dd < bestD) bestD = dd, best = long(i);
                }
            Marker mk;
            if (best >= 0) {
                usedM[size_t(best)] = 1;
                mk = s.markers[size_t(best)];
                if (bestD / F <= half && mk.comment == m.comment) {
                    markers.push_back(mk);
                    continue;
                }
            }
            ++changes;
            mk.t = wholeNumber(std::floor(at + 1e-6));
            mk.sub = at - double(mk.t) < 1e-6 ? 0 : at - double(mk.t);
            mk.name = m.name;
            mk.comment = m.comment;
            markers.push_back(mk);
        }
        for (char u : usedM) changes += !u;
        if (changes) {
            res.markers = changes;
            std::stable_sort(markers.begin(), markers.end(), [](const Marker& a, const Marker& b) { return double(a.t) + a.sub < double(b.t) + b.sub; });
            s.markers = std::move(markers);
        }
    }
    res.ok = true;
    return res;
}

DawUpdateResult updateFromDawProject(Project& p, Sequence& s, const std::string& path, const MediaProber& probe) {
    DawSession session;
    DawUpdateResult res;
    if (!readDawProject(path, session, &res.error)) return res;
    return updateFromDawSession(p, s, session, probe);
}

}  // namespace montage
