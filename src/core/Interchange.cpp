#include "Interchange.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <sstream>

#include "Cdl.h"
#include "EditOps.h"
#include "Effects.h"
#include "InterchangeCurves.h"
#include "Interpretation.h"
#include "Multicam.h"
#include "History.h"
#include "Numbers.h"
#include "ProjectIO.h"
#include "core/Expression.h"
#include "TrackGroups.h"
#include "render/ColorSpace.h"

namespace montage {

// ---------------------------------------------------------------------------
// EDL

namespace {

std::string reelFor(const Clip& c) { return c.isGenerator() ? "BL" : "AX"; }

const Clip* findClip(const Track& t, Id id) {
    for (const auto& c : t.clips)
        if (c.id == id) return &c;
    return nullptr;
}

struct EdlWriter {
    const Project& p;
    const Sequence& s;
    std::ostringstream out;
    int event = 0;

    std::string tc(FrameTime f) const { return formatTimecode(std::max<FrameTime>(0, f), s.fps); }
    // Source timecode of timeline frame t inside clip c (from the media's own start timecode).
    FrameTime src(const Clip& c, FrameTime t) const {
        double origin = 0;
        if (const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr; m && m->timecode > 0) origin = m->timecode * s.fpsValue();
        return FrameTime(roundedNumber(c.sourceFrameAt(t) + origin));
    }

    void comment(const Clip& c) {
        out << "* FROM CLIP NAME: " << c.name << "\n";
        if (const MediaItem* m = p.findMedia(c.mediaId); m && !m->path.empty()) out << "* SOURCE FILE: " << uninterpretedPath(m->path) << "\n";
        // A speed ramp is described by its average speed (EDL has no curves).
        const double speed = c.ramped() ? c.sourceExtent() / double(c.duration) : c.speed;
        if (speed != 1.0 || c.reverse)
            out << "M2   " << reelFor(c) << "       " << std::fixed << std::setprecision(1)
                << (c.reverse ? -1 : 1) * speed * s.fpsValue() << "    " << tc(src(c, c.start)) << "\n";
        cdl(c);
    }
    // The clip's ASC CDL, as grading applications write and read it.
    void cdl(const Clip& c) {
        Cdl g;
        if (!clipCdl(c, 0, g)) return;
        out << "*ASC_SOP " << cdlSopText(g) << "\n";
        out << "*ASC_SAT " << cdlNumber(g.saturation) << "\n";
    }

    void line(const std::string& reel, const std::string& channel, const std::string& type, FrameTime srcIn,
              FrameTime srcOut, FrameTime recIn, FrameTime recOut) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "%03d  %-8s %-5s %-8s %s %s %s %s\n", event, reel.c_str(), channel.c_str(), type.c_str(),
                      tc(srcIn).c_str(), tc(srcOut).c_str(), tc(recIn).c_str(), tc(recOut).c_str());
        out << buf;
    }

    void writeTrack(const Track& t, const std::string& channel) {
        for (size_t i = 0; i < t.clips.size(); ++i) {
            const Clip& c = t.clips[i];
            if (!c.enabled) continue;
            FrameTime recIn = c.start, recOut = c.end();
            // A dissolve into this clip starts the event early; the outgoing clip ends at the dissolve start.
            const Transition* in = nullptr;
            const Transition* outTr = nullptr;
            for (const auto& tr : t.transitions) {
                if (tr.clipB == c.id && tr.clipA) in = &tr;
                if (tr.clipA == c.id && tr.clipB) outTr = &tr;
            }
            FrameTime from = 0, to = 0;
            if (outTr && edit::transitionRange(t, *outTr, from, to)) recOut = from;
            if (in && edit::transitionRange(t, *in, from, to)) {
                const Clip* a = findClip(t, in->clipA);
                ++event;
                // Zero-length cut to the outgoing source, then the dissolve.
                if (a) line(reelFor(*a), channel, "C", src(*a, from), src(*a, from), from, from);
                char type[16];
                std::snprintf(type, sizeof type, "D    %03lld", (long long)(to - from));
                line(reelFor(c), channel, type, src(c, from), src(c, recOut), from, recOut);
                if (a) out << "* FROM CLIP NAME: " << a->name << "\n";
                out << "* TO CLIP NAME: " << c.name << "\n";
                cdl(c);
                continue;
            }
            ++event;
            line(reelFor(c), channel, "C", src(c, recIn), src(c, recIn) + (recOut - recIn), recIn, recOut);
            comment(c);
        }
    }
};

}  // namespace

Sequence interchangeSequence(const Sequence& in) {
    Sequence s = in;
    for (Track& t : s.videoTracks) {
        std::vector<Id> gone;
        for (const Clip& c : t.clips)
            if (c.isGenerator() && c.generator.type == "adjustment") gone.push_back(c.id);
        if (gone.empty()) continue;
        auto removed = [&](Id id) { return std::find(gone.begin(), gone.end(), id) != gone.end(); };
        std::erase_if(t.clips, [&](const Clip& c) { return removed(c.id); });
        std::erase_if(t.transitions, [&](const Transition& tr) { return removed(tr.clipA) || removed(tr.clipB); });
    }
    return s;
}

std::string exportEdl(const Project& p, const Sequence& sequence, int videoTrack) {
    const Sequence s = interchangeSequence(flattenedMulticam(p, sequence));
    EdlWriter w{p, s, {}, 0};
    w.out << "TITLE: " << s.name << "\n";
    w.out << "FCM: " << (isDropFrameRate(s.fps) ? "DROP FRAME" : "NON-DROP FRAME") << "\n\n";
    if (const Track* v = trackAt(s, {TrackKind::Video, videoTrack})) w.writeTrack(*v, "V");
    for (size_t i = 0; i < s.audioTracks.size() && i < 4; ++i) {
        std::string ch = i == 0 ? "A" : "A" + std::to_string(i + 1);
        w.writeTrack(s.audioTracks[i], ch);
    }
    return w.out.str();
}

// ---------------------------------------------------------------------------
// OpenTimelineIO

namespace {

QJsonObject rt(double value, double rate) {
    return QJsonObject{{"OTIO_SCHEMA", "RationalTime.1"}, {"rate", rate}, {"value", value}};
}

QJsonObject range(double start, double duration, double rate) {
    return QJsonObject{{"OTIO_SCHEMA", "TimeRange.1"}, {"start_time", rt(start, rate)}, {"duration", rt(duration, rate)}};
}

QJsonObject item(const char* schema, const QString& name) {
    return QJsonObject{{"OTIO_SCHEMA", schema}, {"name", name},       {"effects", QJsonArray()},
                       {"markers", QJsonArray()}, {"metadata", QJsonObject()}, {"enabled", true}};
}

QString otioColor(int label) {
    static const char* colors[] = {"RED", "PURPLE", "BLUE", "CYAN", "PINK", "BLUE", "GREEN", "PINK", "ORANGE", "YELLOW", "ORANGE", "RED"};
    return colors[std::clamp(label, 0, 11)];
}

QJsonObject otioMarker(const Marker& m, double rate) {
    // OTIO's colour names are coarser than Montage's labels: the label rides along in Montage's metadata.
    QJsonObject own;
    if (m.chapter) own["chapter"] = true;
    if (m.adBreak) own["ad_break"] = true;
    if (m.color) own["color"] = m.color;
    QJsonObject meta;
    if (!own.isEmpty()) meta["montage"] = own;
    return QJsonObject{{"OTIO_SCHEMA", "Marker.2"}, {"name", QString::fromStdString(m.name)},
                       {"comment", QString::fromStdString(m.comment)}, {"color", otioColor(m.color)},
                       {"marked_range", range(double(m.t), double(m.duration), rate)}, {"metadata", meta}};
}

QJsonObject trackJson(const Project& p, const Sequence& s, const Track& t, int depth);

// What a clip does, as OpenTimelineIO effects after its time warp: its transform, volume and time (where they are not
// as a new clip has them) and each effect of its stack, an Effect.1 each named for it. Montage's metadata holds the
// effect whole (its keys with their easing curves and handles, its expressions), which Montage reads back as it was;
// and, for readers with neither Montage's easings nor its expressions, each setting that changes over the clip as the
// values it plays: "keyframes", [clip frame, value] pairs (a third item "hold" where it holds to the next), linear
// between them and within kInterchangeCurveError of the value's span at every frame.
void appendMontageEffects(QJsonArray& fx, const Project& p, const Sequence& s, const Clip& c) {
    ExpressionScope expressions(&p, &s, &c);
    auto one = [&](const Effect& e, const char* slot) {
        if (e.empty()) return;
        if (std::string(slot) != "effect" && e == makeEffect(e.type, e.id)) return;
        const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(effectToJsonString(e)));
        QJsonObject keyframes;
        for (const auto& [name, param] : e.params) {
            if (!param.varies()) continue;
            const Param* q = &param;
            const std::vector<CurvePoint> points = interchangeCurve(
                [q](double t) { return std::vector<double>{q->atTime(t)}; }, curveKeys({q}), double(c.duration),
                [](Interp i) { return i == Interp::Linear || i == Interp::Hold ? std::optional<Interp>(i) : std::nullopt; });
            QJsonArray lane;
            for (const CurvePoint& k : points) {
                QJsonArray point{k.t, k.v.front()};
                if (k.interp == Interp::Hold) point.append("hold");
                lane.append(point);
            }
            keyframes[QString::fromStdString(name)] = lane;
        }
        QJsonObject own{{"slot", slot}, {"effect", doc.object()}};
        if (!keyframes.isEmpty()) own["keyframes"] = keyframes;
        fx.append(QJsonObject{{"OTIO_SCHEMA", "Effect.1"}, {"name", QString::fromStdString(findEffectInfo(e.type) ? findEffectInfo(e.type)->displayName : e.type)},
                              {"effect_name", QString::fromStdString(e.type)}, {"enabled", e.enabled},
                              {"metadata", QJsonObject{{"montage", own}}}});
    };
    one(c.motion, "transform");
    one(c.audio, "volume");
    one(c.timing, "time");
    for (const Effect& e : c.effects) one(e, "effect");
}

// A compound clip (a nested sequence) as OTIO nests one: a Stack of the sequence's tracks of this kind (picture in a
// video track, sound in an audio track; Montage's metadata names the sequence so both halves come back as one).
QJsonObject stackJson(const Project& p, const Sequence& s, const Clip& c, const Sequence& nested, TrackKind kind, int depth) {
    const double rate = s.fpsValue();
    // A multicam clip left as one (at another speed): only what it shows, as a plain nested sequence.
    const bool part = nested.multicam;
    const Sequence inner = part ? multicamPart(nested, kind == TrackKind::Video, c.angle, c.audioAngle)
                                : interchangeSequence(flattenedMulticam(p, nested));
    QJsonObject o = item("Stack.1", QString::fromStdString(c.name));
    o["enabled"] = c.enabled;
    o["source_range"] = range(c.reverse ? c.sourceIn + c.sourceExtent() : c.sourceIn, double(c.duration), rate);
    QJsonArray tracks;
    for (const Track& t : kind == TrackKind::Video ? inner.videoTracks : inner.audioTracks) tracks.append(trackJson(p, inner, t, depth + 1));
    o["children"] = tracks;
    if (kind == TrackKind::Video) {
        QJsonArray markers;
        for (const Marker& m : inner.markers) markers.append(otioMarker(m, inner.fpsValue()));
        o["markers"] = markers;
    }
    const double speed = c.ramped() ? c.sourceExtent() / double(c.duration) : c.speed;
    QJsonArray fx;
    if (speed != 1.0 || c.reverse)
        fx.append(QJsonObject{{"OTIO_SCHEMA", "LinearTimeWarp.1"}, {"name", ""}, {"effect_name", "LinearTimeWarp"},
                              {"time_scalar", (c.reverse ? -1.0 : 1.0) * speed}, {"metadata", QJsonObject()}});
    appendMontageEffects(fx, p, s, c);
    o["effects"] = fx;
    if (part) {
        o["metadata"] = QJsonObject{{"montage", QJsonObject{{"clip_id", double(c.id)}, {"sequence_name", QString::fromStdString(nested.name)}}}};
        return o;
    }
    o["metadata"] = QJsonObject{{"montage", QJsonObject{{"clip_id", double(c.id)},
                                                        {"sequence_id", double(nested.id)},
                                                        {"sequence_name", QString::fromStdString(nested.name)},
                                                        {"width", nested.width},
                                                        {"height", nested.height},
                                                        {"fps_num", nested.fps.num},
                                                        {"fps_den", nested.fps.den},
                                                        {"multicam", nested.multicam},
                                                        {"angle", c.angle},
                                                        {"audio_angle", c.audioAngle},
                                                        {"speed", c.speed}}}};
    return o;
}

QJsonObject clipJson(const Project& p, const Sequence& s, const Clip& c, TrackKind kind, int depth) {
    const double rate = s.fpsValue();
    if (!c.isGenerator() && depth < 8)
        if (const MediaItem* m = p.findMedia(c.mediaId); m && m->kind == MediaKind::Sequence)
            if (const Sequence* nested = p.findSequence(m->sequenceId)) return stackJson(p, s, c, *nested, kind, depth);
    QJsonObject o = item("Clip.2", QString::fromStdString(c.name));
    o["enabled"] = c.enabled;
    double srcStart = c.reverse ? c.sourceIn + c.sourceExtent() : c.sourceIn;
    o["source_range"] = range(srcStart, double(c.duration), rate);
    QJsonObject ref;
    if (c.isGenerator()) {
        QString kind = c.generator.type == "color" ? "SolidColor" : (c.generator.type == "title" ? "Title" : QString::fromStdString(c.generator.type));
        QJsonObject params;
        for (const auto& [k, v] : c.generator.params) params[QString::fromStdString(k)] = v.at(0);
        for (const auto& [k, v] : c.generator.strings) params[QString::fromStdString(k)] = QString::fromStdString(v);
        ref = QJsonObject{{"OTIO_SCHEMA", "GeneratorReference.1"}, {"name", kind}, {"generator_kind", kind},
                          {"parameters", params}, {"metadata", QJsonObject()}, {"available_range", QJsonValue()}};
    } else if (const MediaItem* m = p.findMedia(c.mediaId)) {
        // The colour space it is read as, by its colour interop ID (as OpenEXR's colorInteropID attribute names it),
        // when its tags or Interpret Colour say one.
        QJsonObject refMeta;
        if (!m->colorOverride.empty() || !m->colorSpace.empty())
            if (const std::string id = colorInteropId(mediaColorSpace(*m)); !id.empty()) refMeta["colorInteropID"] = QString::fromStdString(id);
        ref = QJsonObject{{"OTIO_SCHEMA", "ExternalReference.1"}, {"name", QString::fromStdString(m->name)},
                          {"target_url", QUrl::fromLocalFile(QString::fromStdString(uninterpretedPath(m->path))).toString()},
                          {"metadata", refMeta}};
        if (m->duration > 0) ref["available_range"] = range(0, std::floor(m->duration * rate), rate);
        else ref["available_range"] = QJsonValue();
    } else {
        ref = QJsonObject{{"OTIO_SCHEMA", "MissingReference.1"}, {"name", ""}, {"metadata", QJsonObject()}, {"available_range", QJsonValue()}};
    }
    // Clip markers are in the clip's source time, as OTIO keeps them.
    if (!c.markers.empty()) {
        QJsonArray mk;
        for (const Marker& m : c.markers) mk.append(otioMarker(m, rate));
        o["markers"] = mk;
    }
    o["media_references"] = QJsonObject{{"DEFAULT_MEDIA", ref}};
    o["active_media_reference_key"] = "DEFAULT_MEDIA";
    const double speed = c.ramped() ? c.sourceExtent() / double(c.duration) : c.speed;  // ramps: their average
    QJsonArray fx;
    if (speed != 1.0 || c.reverse)
        fx.append(QJsonObject{{"OTIO_SCHEMA", "LinearTimeWarp.1"}, {"name", ""}, {"effect_name", "LinearTimeWarp"},
                              {"time_scalar", (c.reverse ? -1.0 : 1.0) * speed}, {"metadata", QJsonObject()}});
    appendMontageEffects(fx, p, s, c);
    o["effects"] = fx;
    QJsonObject meta;
    QJsonArray effects;
    for (const auto& e : c.effects) effects.append(QString::fromStdString(e.type));
    meta["montage"] = QJsonObject{{"clip_id", double(c.id)}, {"effects", effects}, {"blend_mode", QString::fromStdString(c.blendMode)},
                                  {"speed", c.speed}};
    o["metadata"] = meta;
    return o;
}

// A label colour as OpenTimelineIO 0.18 writes one (its Color: red, green, blue and alpha, 0 to 1, and a name).
QJsonObject otioTrackColor(const std::string& color) {
    double r = 0, g = 0, b = 0;
    trackColorRgb(color, r, g, b);
    return QJsonObject{{"OTIO_SCHEMA", "Color.1"}, {"name", QString::fromStdString(color)}, {"r", r}, {"g", g}, {"b", b}, {"a", 1.0}};
}

QJsonObject trackJson(const Project& p, const Sequence& s, const Track& t, int depth) {
    const double rate = s.fpsValue();
    QJsonObject o = item("Track.1", QString::fromStdString(t.name));
    o.remove("enabled");
    o["enabled"] = !t.muted;
    o["kind"] = t.kind == TrackKind::Video ? "Video" : "Audio";
    o["source_range"] = QJsonValue();
    // Its colour (on the clips too when they take it), and its group in Montage's metadata.
    if (depth == 0 && !t.color.empty()) o["color"] = otioTrackColor(t.color);
    if (depth == 0) {
        QJsonObject own;
        // (a group holding the track's folder named on the track: OpenTimelineIO carries no folders)
        if (const TrackGroup* g = findTrackGroup(s, trackGroupOf(s, t))) {
            own["group"] = QString::fromStdString(g->name);
            QJsonObject sw;
            for (const auto& [name, on] : t.groupSwitches) sw[QString::fromStdString(name)] = on;
            if (!sw.isEmpty()) own["group_switches"] = sw;
        }
        if (t.colorClips) own["color_clips"] = true;
        if (!own.isEmpty()) o["metadata"] = QJsonObject{{"montage", own}};
    }
    QJsonArray children;
    double cursor = 0;
    for (const Clip& c : t.clips) {
        // Sound placed to the sample: the silent parts of its first and last frames (head, tail) left to the gaps
        // round it, in fractions of a frame (OTIO's times need not be whole). (A nested sequence keeps whole frames.)
        QJsonObject clip = clipJson(p, s, c, t.kind, depth);
        const bool placed = t.kind == TrackKind::Audio && !c.isGenerator() && (c.head > 0 || c.tail > 0) && clip.contains("media_references");
        const double head = placed ? c.head : 0, tail = placed ? c.tail : 0;
        if (double(c.start) + head > cursor + 1e-9) {
            QJsonObject gap = item("Gap.1", "");
            gap["source_range"] = range(0, double(c.start) + head - cursor, rate);
            children.append(gap);
        }
        // A transition into this clip sits between it and the previous item.
        for (const auto& tr : t.transitions) {
            if (tr.clipB != c.id) continue;
            FrameTime from, to;
            if (!edit::transitionRange(t, tr, from, to)) continue;
            QString type = (tr.type == "cross_dissolve" || tr.type.rfind("crossfade", 0) == 0) ? "SMPTE_Dissolve" : "Custom_Transition";
            children.append(QJsonObject{{"OTIO_SCHEMA", "Transition.1"}, {"name", QString::fromStdString(tr.type)},
                                        {"transition_type", type}, {"in_offset", rt(double(c.start - from), rate)},
                                        {"out_offset", rt(double(to - c.start), rate)}, {"metadata", QJsonObject()}});
        }
        if (depth == 0 && t.colorClips && !t.color.empty() && c.colorLabel == 0) clip["color"] = otioTrackColor(t.color);
        if (placed) {
            const double from = c.reverse ? c.sourceIn + c.sourceExtent() - head * c.speed : c.sourceIn + head * c.speed;
            clip["source_range"] = range(from, double(c.duration) - head - tail, rate);
        }
        children.append(clip);
        cursor = double(c.end()) - tail;
    }
    o["children"] = children;
    return o;
}

}  // namespace

std::string exportOtio(const Project& p, const Sequence& sequence) {
    const Sequence s = interchangeSequence(flattenedMulticam(p, sequence));
    const double rate = s.fpsValue();
    QJsonArray tracks;
    for (const auto& t : s.videoTracks) tracks.append(trackJson(p, s, t, 0));
    for (const auto& t : s.audioTracks) tracks.append(trackJson(p, s, t, 0));
    QJsonArray markers;
    for (const auto& m : s.markers) markers.append(otioMarker(m, rate));
    QJsonObject stack = item("Stack.1", "tracks");
    stack["children"] = tracks;
    stack["markers"] = markers;
    stack["source_range"] = QJsonValue();
    QJsonObject own{{"width", s.width}, {"height", s.height}, {"sample_rate", s.sampleRate}};
    // The sequence's colour: what it delivers and, graded scene-referred, the space it is graded in.
    if (s.colorSpace != "rec709") own["color_space"] = QString::fromStdString(s.colorSpace);
    if (s.hdrPeakNits != 1000) own["hdr_peak_nits"] = s.hdrPeakNits;
    if (!s.workingSpace.empty()) own["working_space"] = QString::fromStdString(s.workingSpace);
    if (!s.outputTransform.empty()) own["output_transform"] = QString::fromStdString(s.outputTransform);
    // Track groups: their switches (the tracks name their group).
    if (!s.trackGroups.empty()) {
        QJsonArray groups;
        for (const TrackGroup& g : s.trackGroups)
            groups.append(QJsonObject{{"name", QString::fromStdString(g.name)}, {"editing", g.editing}, {"mute", g.mute}, {"volume", g.volume},
                                      {"pan", g.pan}, {"automation", g.automation}, {"record", g.record}, {"comp", g.comp},
                                      {"solo", g.solo}, {"lock", g.lock}, {"show", g.show}, {"suspended", g.suspended}});
        own["track_groups"] = groups;
    }
    QJsonObject root{{"OTIO_SCHEMA", "Timeline.1"},
                     {"name", QString::fromStdString(s.name)},
                     {"global_start_time", rt(0, rate)},
                     {"tracks", stack},
                     {"metadata", QJsonObject{{"montage", own}}}};
    return QJsonDocument(root).toJson(QJsonDocument::Indented).toStdString();
}

}  // namespace montage
