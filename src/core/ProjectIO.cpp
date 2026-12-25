#include "ProjectIO.h"
#include "ProjectCompat.h"
#include "TrackGroups.h"
#include "Automation.h"
#include "ColorGroups.h"
#include "WorkCount.h"
#include "AdaptiveHdrMetadata.h"
#include "Surround.h"
#include "StoredAnalysis.h"
#include "FilmCount.h"
#include "Interpretation.h"
#include "CompositeGraph.h"
#include "GradeGraph.h"
#include "Numbers.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <set>
#include <thread>
#include <utility>
#include <vector>

namespace montage {

namespace {

// From how many clips on a project's text is made on several threads.
constexpr size_t kClipsForThreads = 1000;

QString qs(const std::string& s) { return QString::fromStdString(s); }
std::string ss(const QJsonValue& v) { return v.toString().toStdString(); }
// 64-bit ids/frames are stored as doubles (exact up to 2^53).
qint64 i64(const QJsonValue& v, qint64 def = 0) { return v.isDouble() ? wholeNumber(v.toDouble()) : def; }

// Adaptive HDR scenes as [start, end, the message's payload in hex, key] (the message carries every value).
QJsonArray adaptiveHdrToJson(const std::vector<AdaptiveHdrScene>& scenes) {
    QJsonArray out;
    for (const AdaptiveHdrScene& sc : scenes) {
        const std::vector<uint8_t> payload = adaptiveHdrPayload(sc.md);
        QJsonArray a{double(sc.start), double(sc.end),
                     QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(payload.data()), qsizetype(payload.size())).toHex())};
        if (!sc.key.empty()) a.append(qs(sc.key));
        out.append(a);
    }
    return out;
}
std::vector<AdaptiveHdrScene> adaptiveHdrFromJson(const QJsonArray& in) {
    std::vector<AdaptiveHdrScene> out;
    for (const auto& v : in) {
        const QJsonArray a = v.toArray();
        if (a.size() < 3) continue;
        AdaptiveHdrScene sc;
        sc.start = wholeNumber(a.at(0).toDouble());
        sc.end = wholeNumber(a.at(1).toDouble());
        const QByteArray payload = QByteArray::fromHex(a.at(2).toString().toLatin1());
        if (sc.end <= sc.start || (!out.empty() && sc.start < out.back().end) ||
            !parseAdaptiveHdrPayload(reinterpret_cast<const uint8_t*>(payload.constData()), size_t(payload.size()), sc.md))
            continue;
        if (a.size() > 3) sc.key = ss(a.at(3));
        out.push_back(std::move(sc));
    }
    return out;
}

const char* kindName(MediaKind k) {
    switch (k) {
        case MediaKind::Video: return "video";
        case MediaKind::Audio: return "audio";
        case MediaKind::Image: return "image";
        case MediaKind::Sequence: return "sequence";
    }
    return "video";
}

MediaKind kindFrom(const QString& s) {
    if (s == "audio") return MediaKind::Audio;
    if (s == "image") return MediaKind::Image;
    if (s == "sequence") return MediaKind::Sequence;
    return MediaKind::Video;
}

// (Model.h's names; one Montage does not know reads as linear.)
Interp interpFrom(const QString& s) {
    Interp i = Interp::Linear;
    interpFromName(s.toStdString(), i);
    return i;
}

QJsonValue surroundToJson(const SurroundPan& p) {
    if (p == SurroundPan{}) return QJsonValue();
    QJsonObject o{{"x", p.x}, {"y", p.y}, {"width", p.width}, {"lfeDb", p.lfeDb}};
    if (p.z != 0) o["z"] = p.z;
    if (p.object) o["object"] = true;
    if (p.lfeOnly) o["lfeOnly"] = true;
    return o;
}

SurroundPan surroundFromJson(const QJsonValue& v) {
    SurroundPan p;
    const QJsonObject o = v.toObject();
    p.x = std::clamp(o.value("x").toDouble(0), -1.0, 1.0);
    p.y = std::clamp(o.value("y").toDouble(1), -1.0, 1.0);
    p.width = std::clamp(o.value("width").toDouble(1), 0.0, 1.0);
    p.lfeDb = std::clamp(o.value("lfeDb").toDouble(-100), -100.0, 12.0);
    p.z = std::clamp(o.value("z").toDouble(0), 0.0, 1.0);
    p.object = o.value("object").toBool();
    p.lfeOnly = o.value("lfeOnly").toBool();
    return p;
}

QJsonValue paramToJson(const Param& p) {
    if (p.keys.empty() && p.expr.empty()) return p.value;
    QJsonArray keys;
    for (const auto& k : p.keys) {
        QJsonArray a{double(k.t), k.v, interpName(k.interp)};
        if (k.inDt != 0 || k.inDv != 0 || k.outDt != 0 || k.outDv != 0 || k.sub != 0) a << k.inDt << k.inDv << k.outDt << k.outDv;  // Bezier handles
        if (k.sub != 0) a << k.sub;  // between frames
        keys.append(a);
    }
    QJsonObject o{{"value", p.value}, {"keys", keys}};
    if (p.repeat != Repeat::Hold) o["repeat"] = p.repeat == Repeat::Loop ? "loop" : p.repeat == Repeat::PingPong ? "pingpong" : "offset";
    if (!p.expr.empty()) {
        o["expr"] = QString::fromStdString(p.expr);
        if (p.exprFrom != 0) o["exprFrom"] = double(p.exprFrom);
        if (p.exprSeed != 0) o["seed"] = double(p.exprSeed);
    }
    return o;
}

Param paramFromJson(const QJsonValue& v) {
    Param p;
    if (v.isDouble()) {
        p.value = v.toDouble();
        return p;
    }
    QJsonObject o = v.toObject();
    p.value = o.value("value").toDouble();
    p.expr = o.value("expr").toString().toStdString();
    p.exprFrom = wholeNumber(o.value("exprFrom").toDouble());
    p.exprSeed = uint32_t(std::clamp<int64_t>(wholeNumber(o.value("seed").toDouble()), 0, std::numeric_limits<uint32_t>::max()));
    const QString repeat = o.value("repeat").toString();
    p.repeat = repeat == "loop" ? Repeat::Loop : repeat == "pingpong" ? Repeat::PingPong : repeat == "offset" ? Repeat::Offset : Repeat::Hold;
    for (const auto& kv : o.value("keys").toArray()) {
        QJsonArray a = kv.toArray();
        if (a.size() < 2) continue;
        Keyframe k{wholeNumber(a.at(0).toDouble()), a.at(1).toDouble(), a.size() > 2 ? interpFrom(a.at(2).toString()) : Interp::Linear};
        if (a.size() >= 7) k.inDt = a.at(3).toDouble(), k.inDv = a.at(4).toDouble(), k.outDt = a.at(5).toDouble(), k.outDv = a.at(6).toDouble();
        if (a.size() >= 8) k.sub = std::clamp(a.at(7).toDouble(), 0.0, 0.999999);
        p.keys.push_back(k);
    }
    std::stable_sort(p.keys.begin(), p.keys.end(), [](const Keyframe& a, const Keyframe& b) { return a.time() < b.time(); });
    return p;
}

// Object masks: prompts per frame, and each segmented frame as base64 of its packed logits.
QJsonObject objectMaskToJson(const ObjectMask& m) {
    QJsonObject prompts, frames;
    for (const auto& [f, pts] : m.prompts) {
        QJsonArray a;
        for (const ObjectPoint& pt : pts) a.append(QJsonArray{pt.x, pt.y, pt.label});
        prompts[QString::number(f)] = a;
    }
    for (const auto& [f, data] : m.frames)
        frames[QString::number(f)] = QString::fromLatin1(QByteArray::fromRawData(data.data(), qsizetype(data.size())).toBase64());
    QJsonObject o{{"fps", m.fps}, {"prompts", prompts}, {"frames", frames}};
    if (!m.name.empty()) o["name"] = QString::fromStdString(m.name);
    if (m.subtract) o["subtract"] = true;
    if (!m.more.empty()) {  // (the mask's further objects)
        QJsonArray more;
        for (const ObjectMask& x : m.more) more.append(objectMaskToJson(x));
        o["more"] = more;
    }
    return o;
}

std::shared_ptr<const ObjectMask> objectMaskFromJson(const QJsonObject& o) {
    auto m = std::make_shared<ObjectMask>();
    m->fps = o.value("fps").toDouble();
    const QJsonObject prompts = o.value("prompts").toObject(), frames = o.value("frames").toObject();
    for (auto it = prompts.begin(); it != prompts.end(); ++it) {
        std::vector<ObjectPoint> pts;
        for (const QJsonValue& v : it.value().toArray()) {
            const QJsonArray a = v.toArray();
            if (a.size() >= 3) pts.push_back({a[0].toDouble(), a[1].toDouble(), a[2].toInt()});
        }
        if (!pts.empty()) m->prompts[it.key().toLongLong()] = std::move(pts);
    }
    for (auto it = frames.begin(); it != frames.end(); ++it)
        m->frames[it.key().toLongLong()] = QByteArray::fromBase64(it.value().toString().toLatin1()).toStdString();
    m->name = o.value("name").toString().toStdString();
    m->subtract = o.value("subtract").toBool();
    for (const QJsonValue& v : o.value("more").toArray()) {
        ObjectMask x = *objectMaskFromJson(v.toObject());
        x.fps = m->fps;
        x.more.clear();  // (one level: the mask's objects)
        m->more.push_back(std::move(x));
    }
    return m;
}

QJsonObject effectToJson(const Effect& e) {
    QJsonObject o{{"id", double(e.id)}, {"type", qs(e.type)}};
    if (!e.enabled) o["enabled"] = false;
    QJsonObject params;
    for (const auto& [k, v] : e.params) params[qs(k)] = paramToJson(v);
    if (!params.isEmpty()) o["params"] = params;
    QJsonObject strings;
    for (const auto& [k, v] : e.strings) strings[qs(k)] = qs(v);
    if (!strings.isEmpty()) o["strings"] = strings;
    if (e.object) o["object"] = objectMaskToJson(*e.object);
    if (e.node) o["node"] = e.node;
    return o;
}

QJsonObject gradeGraphToJson(const GradeGraph& g) {
    QJsonArray nodes, links;
    for (const GradeNode& n : g.nodes) {
        QJsonObject o{{"key", n.key}, {"kind", qs(n.kind)}, {"x", n.x}, {"y", n.y}};
        if (!n.label.empty()) o["label"] = qs(n.label);
        if (!n.enabled) o["enabled"] = false;
        if (n.shared) o["shared"] = double(n.shared);
        if (!n.blend.empty()) {
            QJsonArray b;
            for (const std::string& m : n.blend) b.append(qs(m));
            o["blend"] = b;
        }
        if (!n.mode.empty()) o["mode"] = qs(n.mode);
        if (!n.inner.empty() || !n.inner.links.empty()) o["inner"] = gradeGraphToJson(n.inner);
        if (n.media) o["media"] = double(n.media);
        if (n.offset != 0) o["offset"] = n.offset;
        if (!n.channel.empty()) o["channel"] = qs(n.channel);
        nodes.append(o);
    }
    for (const GradeLink& l : g.links) {
        QJsonObject o{{"from", l.from}, {"to", l.to}, {"input", l.input}};
        if (l.key) o["key"] = true;
        if (l.output) o["output"] = l.output;
        links.append(o);
    }
    return QJsonObject{{"nodes", nodes}, {"links", links}};
}

GradeGraph gradeGraphFromJson(const QJsonObject& o, int depth = 0) {
    GradeGraph g;
    for (const auto& v : o.value("nodes").toArray()) {
        const QJsonObject n = v.toObject();
        GradeNode node;
        node.key = n.value("key").toInt();
        node.kind = n.value("kind").toString("corrector").toStdString();
        node.label = ss(n.value("label"));
        node.enabled = n.value("enabled").toBool(true);
        node.shared = Id(i64(n.value("shared")));
        for (const auto& b : n.value("blend").toArray()) node.blend.push_back(ss(b));
        node.x = n.value("x").toDouble();
        node.y = n.value("y").toDouble();
        node.mode = ss(n.value("mode"));
        // (a compound's inside; nested past any sensible depth, a file edited by hand, it is left empty and the
        // graph then does not hold together)
        if (n.contains("inner") && depth < 64) node.inner = gradeGraphFromJson(n.value("inner").toObject(), depth + 1);
        node.media = Id(i64(n.value("media")));
        node.offset = n.value("offset").toDouble();
        if (!std::isfinite(node.offset)) node.offset = 0;
        node.channel = ss(n.value("channel"));
        if (node.key > 0) g.nodes.push_back(std::move(node));
    }
    for (const auto& v : o.value("links").toArray()) {
        const QJsonObject l = v.toObject();
        g.links.push_back({l.value("from").toInt(), l.value("to").toInt(), l.value("input").toInt(), l.value("key").toBool(), l.value("output").toInt()});
    }
    return g;
}

Effect effectFromJson(const QJsonValue& v) {
    Effect e;
    QJsonObject o = v.toObject();
    if (o.isEmpty()) return e;
    e.id = Id(i64(o.value("id")));
    e.type = ss(o.value("type"));
    e.enabled = o.value("enabled").toBool(true);
    QJsonObject params = o.value("params").toObject();
    for (auto it = params.begin(); it != params.end(); ++it) e.params[it.key().toStdString()] = paramFromJson(it.value());
    QJsonObject strings = o.value("strings").toObject();
    for (auto it = strings.begin(); it != strings.end(); ++it) e.strings[it.key().toStdString()] = ss(it.value());
    if (o.contains("object")) e.object = objectMaskFromJson(o.value("object").toObject());
    e.node = std::max(0, o.value("node").toInt());
    return e;
}

QJsonObject compositeGraphToJson(const CompositeGraph& g) {
    QJsonArray nodes, links;
    for (const CompositeNode& n : g.nodes) {
        QJsonObject o{{"key", n.key}, {"id", double(n.id)}, {"kind", qs(n.kind)}, {"x", n.x}, {"y", n.y}};
        if (!n.label.empty()) o["label"] = qs(n.label);
        if (!n.enabled) o["enabled"] = false;
        if (n.kind == "input") {
            o["source"] = qs(n.source);
            if (n.media) o["media"] = double(n.media);
            if (n.track >= 0) o["track"] = n.track;
            if (n.offset != 0) o["offset"] = n.offset;
            if (!n.generator.empty()) o["generator"] = effectToJson(n.generator);
        }
        if (n.kind == "merge") o["blend"] = qs(n.blend);
        if (n.follow) o["follow"] = double(n.follow);
        QJsonArray fx;
        for (const Effect& e : n.effects) fx.append(effectToJson(e));
        if (!fx.isEmpty()) o["effects"] = fx;
        if (!n.grade.empty()) o["grade"] = gradeGraphToJson(n.grade);
        nodes.append(o);
    }
    for (const CompositeLink& l : g.links) links.append(QJsonObject{{"from", l.from}, {"to", l.to}, {"input", l.input}});
    return QJsonObject{{"nodes", nodes}, {"links", links}};
}

double finiteOr(double v, double otherwise) { return std::isfinite(v) ? v : otherwise; }

CompositeGraph compositeGraphFromJson(const QJsonObject& o) {
    CompositeGraph g;
    for (const auto& v : o.value("nodes").toArray()) {
        const QJsonObject n = v.toObject();
        CompositeNode node;
        node.key = n.value("key").toInt();
        node.id = Id(i64(n.value("id")));
        node.kind = n.value("kind").toString("input").toStdString();
        node.label = ss(n.value("label"));
        node.enabled = n.value("enabled").toBool(true);
        node.x = finiteOr(n.value("x").toDouble(), 0);
        node.y = finiteOr(n.value("y").toDouble(), 0);
        node.source = n.value("source").toString("clip").toStdString();
        node.media = Id(i64(n.value("media")));
        node.track = n.value("track").toInt(-1);
        node.offset = std::clamp(finiteOr(n.value("offset").toDouble(), 0), -1e9, 1e9);
        node.generator = effectFromJson(n.value("generator"));
        node.blend = n.value("blend").toString("normal").toStdString();
        node.follow = Id(i64(n.value("follow")));
        for (const auto& e : n.value("effects").toArray()) node.effects.push_back(effectFromJson(e));
        node.grade = gradeGraphFromJson(n.value("grade").toObject());
        if (node.key > 0) g.nodes.push_back(std::move(node));
    }
    for (const auto& v : o.value("links").toArray()) {
        const QJsonObject l = v.toObject();
        g.links.push_back({l.value("from").toInt(), l.value("to").toInt(), l.value("input").toInt()});
    }
    return g;
}

QJsonArray markersToJson(const std::vector<Marker>& markers) {
    QJsonArray m;
    for (const auto& mk : markers) {
        QJsonObject mo{{"t", double(mk.t)}, {"duration", double(mk.duration)}, {"name", qs(mk.name)}, {"comment", qs(mk.comment)}, {"color", mk.color}};
        if (mk.chapter) mo["chapter"] = true;
        if (mk.shotChange) mo["shot_change"] = true;
        if (mk.adBreak) mo["ad_break"] = true;
        if (mk.sub != 0) mo["sub"] = mk.sub;
        if (!mk.drawing.empty()) mo["drawing"] = qs(mk.drawing);
        if (mk.drawnAt >= 0) mo["drawn_at"] = double(mk.drawnAt);
        if (!mk.reviewId.empty()) mo["review_id"] = qs(mk.reviewId);
        if (!mk.reviewStatusAt.empty()) mo["review_status_at"] = qs(mk.reviewStatusAt);
        m.append(mo);
    }
    return m;
}

std::vector<Marker> markersFromJson(const QJsonValue& v) {
    std::vector<Marker> out;
    for (const auto& mv : v.toArray()) {
        QJsonObject mo = mv.toObject();
        Marker mk;
        mk.t = i64(mo.value("t"));
        mk.sub = std::clamp(mo.value("sub").toDouble(0), 0.0, 0.999999);
        mk.duration = i64(mo.value("duration"));
        mk.name = ss(mo.value("name"));
        mk.comment = ss(mo.value("comment"));
        mk.color = mo.value("color").toInt(0);
        mk.chapter = mo.value("chapter").toBool(false);
        mk.shotChange = mo.value("shot_change").toBool(false);
        mk.adBreak = mo.value("ad_break").toBool(false);
        mk.drawing = ss(mo.value("drawing"));
        mk.drawnAt = mo.contains("drawn_at") ? i64(mo.value("drawn_at")) : -1;
        mk.reviewId = ss(mo.value("review_id"));
        mk.reviewStatusAt = ss(mo.value("review_status_at"));
        out.push_back(mk);
    }
    return out;
}

QJsonObject clipToJson(const Clip& c) {
    QJsonObject o{{"id", double(c.id)},
                  {"media", double(c.mediaId)},
                  {"name", qs(c.name)},
                  {"start", double(c.start)},
                  {"duration", double(c.duration)},
                  {"sourceIn", c.sourceIn},
                  {"speed", c.speed}};
    if (c.head != 0) o["head"] = c.head;
    if (c.tail != 0) o["tail"] = c.tail;
    if (c.reverse) o["reverse"] = true;
    if (!c.enabled) o["enabled"] = false;
    if (c.linkGroup) o["link"] = double(c.linkGroup);
    if (c.colorLabel) o["label"] = c.colorLabel;
    if (!c.role.empty()) o["role"] = qs(c.role);
    if (!c.foreign.empty()) {
        QJsonObject f;
        for (const auto& [k, v] : c.foreign) f[qs(k)] = qs(v);
        o["foreign"] = f;
    }
    if (c.duck) {
        const DuckLink& d = *c.duck;
        QJsonArray tracks, keys;
        for (Id t : d.tracks) tracks.append(double(t));
        for (const auto& [t, v] : d.keys) keys.append(QJsonArray{double(t), v});
        o["duck"] = QJsonObject{{"tracks", tracks},       {"amount", d.amountDb},       {"fadeDown", d.fadeDown}, {"fadeUp", d.fadeUp},
                                {"minPause", d.minPause}, {"minSpeech", d.minSpeech},   {"threshold", d.thresholdDb},
                                {"transcripts", d.useTranscripts}, {"base", d.base},    {"keys", keys},           {"kept", d.kept}};
    }
    if (c.blendMode != "normal") o["blend"] = qs(c.blendMode);
    if (!c.generator.empty()) o["generator"] = effectToJson(c.generator);
    if (!c.motion.empty()) o["motion"] = effectToJson(c.motion);
    if (!c.audio.empty()) o["audio"] = effectToJson(c.audio);
    if (!c.timing.empty()) o["timing"] = effectToJson(c.timing);
    QJsonArray fx;
    for (const auto& e : c.effects) fx.append(effectToJson(e));
    if (!fx.isEmpty()) o["effects"] = fx;
    if (!c.unrendered.empty()) o["unrendered"] = qs(c.unrendered);
    if (c.angle != 0) o["angle"] = c.angle;
    if (!c.layer.empty()) o["layer"] = qs(c.layer);
    if (c.audioAngle != -1) o["audioAngle"] = c.audioAngle;
    if (!c.channels.empty()) {
        QJsonArray ch;
        for (int i : c.channels) ch.append(i);
        o["channels"] = ch;
    }
    if (!c.markers.empty()) o["markers"] = markersToJson(c.markers);
    if (!c.takes.empty()) {
        QJsonArray takes;
        for (const Take& t : c.takes) {
            QJsonArray ch;  // (always written: a project from before takes had their own plays the clip's channels in each)
            for (int i : t.channels) ch.append(i);
            takes.append(QJsonObject{{"media", qint64(t.mediaId)}, {"offset", t.offset}, {"name", qs(t.name)}, {"channels", ch}});
        }
        o["takes"] = takes;
        o["take"] = c.take;
    }
    // Animations: {"in": ["slide_left", 0.5], ...}.
    QJsonObject anim;
    if (!c.animIn.type.empty()) anim["in"] = QJsonArray{qs(c.animIn.type), c.animIn.seconds};
    if (!c.animOut.type.empty()) anim["out"] = QJsonArray{qs(c.animOut.type), c.animOut.seconds};
    if (!c.animLoop.type.empty()) anim["combo"] = QJsonArray{qs(c.animLoop.type), c.animLoop.seconds};
    if (!anim.isEmpty()) o["animation"] = anim;
    if (!c.gradeVersions.empty()) {
        QJsonArray versions;
        for (const GradeVersion& v : c.gradeVersions) {
            QJsonArray fx;
            for (const Effect& e : v.effects) fx.append(effectToJson(e));
            QJsonArray at;
            for (int a : v.anchors) at.append(a);
            QJsonObject vo{{"name", qs(v.name)}, {"effects", fx}, {"anchors", at}};
            if (!v.grade.empty()) vo["grade"] = gradeGraphToJson(v.grade);
            versions.append(vo);
        }
        o["gradeVersions"] = versions;
        o["gradeVersion"] = c.gradeVersion;
    }
    if (c.colorGroup) o["colorGroup"] = double(c.colorGroup);
    if (!c.grade.empty()) o["grade"] = gradeGraphToJson(c.grade);
    if (!c.composite.empty()) o["composite"] = compositeGraphToJson(c.composite);
    if (!c.trims.empty()) {
        QJsonObject trims;
        for (const auto& [target, e] : c.trims) trims[qs(target)] = effectToJson(e);
        o["trims"] = trims;
    }
    if (!c.fields.empty()) {
        QJsonObject values;
        for (const auto& [id, v] : c.fields) values[qs(id)] = qs(v);
        o["fields"] = values;
    }
    return o;
}

Clip clipFromJson(const QJsonObject& o) {
    Clip c;
    c.id = Id(i64(o.value("id")));
    c.mediaId = Id(i64(o.value("media")));
    c.name = ss(o.value("name"));
    c.start = i64(o.value("start"));
    c.duration = std::max<qint64>(1, i64(o.value("duration"), 1));
    c.sourceIn = o.value("sourceIn").toDouble();
    c.head = std::clamp(o.value("head").toDouble(0), 0.0, 0.999999);
    c.tail = std::clamp(o.value("tail").toDouble(0), 0.0, 0.999999);
    c.speed = o.value("speed").toDouble(1.0);
    if (!(c.speed > 0)) c.speed = 1.0;
    c.speed = std::clamp(c.speed, 1e-4, 1e4);  // (far past what the speed controls offer, 1 % to 10000 %)
    c.reverse = o.value("reverse").toBool(false);
    c.enabled = o.value("enabled").toBool(true);
    c.linkGroup = Id(i64(o.value("link")));
    c.colorLabel = o.value("label").toInt(0);
    c.role = ss(o.value("role"));
    const QJsonObject foreign = o.value("foreign").toObject();
    for (auto it = foreign.constBegin(); it != foreign.constEnd(); ++it) c.foreign[it.key().toStdString()] = ss(it.value());
    if (const QJsonObject d = o.value("duck").toObject(); !d.isEmpty()) {
        DuckLink link;
        for (const QJsonValue& t : d.value("tracks").toArray()) link.tracks.push_back(Id(i64(t)));
        link.amountDb = d.value("amount").toDouble(link.amountDb);
        link.fadeDown = d.value("fadeDown").toDouble(link.fadeDown);
        link.fadeUp = d.value("fadeUp").toDouble(link.fadeUp);
        link.minPause = d.value("minPause").toDouble(link.minPause);
        link.minSpeech = d.value("minSpeech").toDouble(link.minSpeech);
        link.thresholdDb = d.value("threshold").toDouble(link.thresholdDb);
        link.useTranscripts = d.value("transcripts").toBool(true);
        link.base = d.value("base").toDouble(0);
        for (const QJsonValue& k : d.value("keys").toArray())
            if (const QJsonArray pair = k.toArray(); pair.size() == 2) link.keys.emplace_back(FrameTime(i64(pair.at(0))), pair.at(1).toDouble());
        link.kept = d.value("kept").toInt(0);
        c.duck = std::move(link);
    }
    c.blendMode = o.contains("blend") ? ss(o.value("blend")) : "normal";
    c.generator = effectFromJson(o.value("generator"));
    c.motion = effectFromJson(o.value("motion"));
    c.audio = effectFromJson(o.value("audio"));
    c.timing = effectFromJson(o.value("timing"));
    for (const auto& e : o.value("effects").toArray()) c.effects.push_back(effectFromJson(e));
    c.unrendered = ss(o.value("unrendered"));
    c.angle = std::max(0, o.value("angle").toInt(0));
    c.layer = ss(o.value("layer"));
    c.audioAngle = std::max(-1, o.value("audioAngle").toInt(-1));
    for (const auto& v : o.value("channels").toArray())
        if (v.toInt(-1) >= 0) c.channels.push_back(v.toInt());
    c.markers = markersFromJson(o.value("markers"));
    for (const auto& tv : o.value("takes").toArray()) {
        const QJsonObject t = tv.toObject();
        Take take{Id(i64(t.value("media"))), t.value("offset").toDouble(), ss(t.value("name")), {}};
        for (const auto& v : t.value("channels").toArray())
            if (v.toInt(-1) >= 0) take.channels.push_back(v.toInt());
        if (!t.contains("channels")) take.channels = c.channels;  // as every take played before they had their own
        c.takes.push_back(take);
    }
    c.take = c.takes.empty() ? 0 : std::clamp(o.value("take").toInt(), 0, int(c.takes.size()) - 1);
    const QJsonObject anim = o.value("animation").toObject();
    auto readAnim = [&](const char* key, ClipAnimation& a) {
        const QJsonArray v = anim.value(key).toArray();
        if (v.size() >= 1) a = {ss(v.at(0)), std::clamp(v.at(1).toDouble(0.5), 0.1, 10.0)};
    };
    readAnim("in", c.animIn);
    readAnim("out", c.animOut);
    readAnim("combo", c.animLoop);
    for (const auto& vv : o.value("gradeVersions").toArray()) {
        const QJsonObject v = vv.toObject();
        GradeVersion g{ss(v.value("name")), {}, {}};
        for (const auto& e : v.value("effects").toArray()) g.effects.push_back(effectFromJson(e));
        for (const auto& a : v.value("anchors").toArray()) g.anchors.push_back(a.toInt());
        g.grade = gradeGraphFromJson(v.value("grade").toObject());
        c.gradeVersions.push_back(std::move(g));
    }
    c.gradeVersion = c.gradeVersions.empty() ? 0 : std::clamp(o.value("gradeVersion").toInt(), 0, int(c.gradeVersions.size()) - 1);
    c.colorGroup = Id(i64(o.value("colorGroup")));
    c.grade = gradeGraphFromJson(o.value("grade").toObject());
    c.composite = compositeGraphFromJson(o.value("composite").toObject());
    const QJsonObject trims = o.value("trims").toObject();
    for (auto it = trims.begin(); it != trims.end(); ++it) {
        Effect e = effectFromJson(it.value());
        if (e.type == "trim") c.trims[it.key().toStdString()] = std::move(e);
    }
    const QJsonObject values = o.value("fields").toObject();
    for (auto it = values.begin(); it != values.end(); ++it) c.fields[it.key().toStdString()] = ss(it.value());
    return c;
}

QJsonArray transitionsToJson(const std::vector<Transition>& list) {
    QJsonArray trs;
    for (const auto& tr : list) {
        trs.append(QJsonObject{{"id", double(tr.id)},
                               {"type", qs(tr.type)},
                               {"a", double(tr.clipA)},
                               {"b", double(tr.clipB)},
                               {"duration", double(tr.duration)},
                               {"params", effectToJson(tr.params)}});
    }
    return trs;
}

std::vector<Transition> transitionsFromJson(const QJsonValue& v) {
    std::vector<Transition> out;
    for (const auto& item : v.toArray()) {
        QJsonObject to = item.toObject();
        Transition tr;
        tr.id = Id(i64(to.value("id")));
        tr.type = ss(to.value("type"));
        tr.clipA = Id(i64(to.value("a")));
        tr.clipB = Id(i64(to.value("b")));
        tr.duration = std::max<qint64>(1, i64(to.value("duration"), 15));
        tr.params = effectFromJson(to.value("params"));
        out.push_back(tr);
    }
    return out;
}

// The project's folder while one is saved or read (sampler sounds are kept by relative path too, as media are).
thread_local const QDir* tSoundBase = nullptr;

QJsonObject trackToJson(const Track& t) {
    QJsonObject o{{"id", double(t.id)}, {"name", qs(t.name)}};
    QJsonArray clips;
    for (const auto& c : t.clips) clips.append(clipToJson(c));
    o["clips"] = clips;
    if (const QJsonArray trs = transitionsToJson(t.transitions); !trs.isEmpty()) o["transitions"] = trs;
    if (t.muted) o["muted"] = true;
    if (t.solo) o["solo"] = true;
    if (t.locked) o["locked"] = true;
    if (!t.syncLock) o["syncLock"] = false;
    if (t.volumeDb != 0) o["volumeDb"] = t.volumeDb;
    if (t.pan != 0) o["pan"] = t.pan;
    if (t.height) o["height"] = t.height;
    if (t.pinned) o["pinned"] = true;
    if (!t.effects.empty()) {
        QJsonArray fx;
        for (const auto& e : t.effects) fx.append(effectToJson(e));
        o["effects"] = fx;
    }
    if (t.output) o["output"] = double(t.output);
    if (const QJsonValue sp = surroundToJson(t.surround); !sp.isUndefined()) o["surround"] = sp;
    if (t.volumeAuto.animated()) o["volumeAuto"] = paramToJson(t.volumeAuto);
    if (t.panAuto.animated()) o["panAuto"] = paramToJson(t.panAuto);
    if (t.surroundXAuto.animated()) o["surroundXAuto"] = paramToJson(t.surroundXAuto);
    if (t.surroundYAuto.animated()) o["surroundYAuto"] = paramToJson(t.surroundYAuto);
    if (t.surroundZAuto.animated()) o["surroundZAuto"] = paramToJson(t.surroundZAuto);
    if (t.muteAuto.animated()) o["muteAuto"] = paramToJson(t.muteAuto);
    if (t.volumeTrim.animated() || t.volumeTrim.value != 0) o["volumeTrim"] = paramToJson(t.volumeTrim);
    if (t.automation != 1) o["automation"] = t.automation;
    if (!t.sends.empty()) {
        QJsonArray sends;
        for (const Send& sd : t.sends) {
            QJsonObject so{{"bus", double(sd.bus)}, {"levelDb", sd.levelDb}};
            if (sd.preFader) so["preFader"] = true;
            if (sd.muted) so["muted"] = true;
            if (sd.levelAuto.animated()) so["levelAuto"] = paramToJson(sd.levelAuto);
            if (sd.levelTrim.animated() || sd.levelTrim.value != 0) so["levelTrim"] = paramToJson(sd.levelTrim);
            sends.append(so);
        }
        o["sends"] = sends;
    }
    if (!t.folder.empty()) o["folder"] = qs(t.folder);
    if (!t.lanes.empty()) {
        QJsonArray lanes;
        for (const TakeLane& l : t.lanes) {
            QJsonObject lo{{"id", double(l.id)}, {"name", qs(l.name)}, {"media", double(l.mediaId)}, {"start", double(l.start)}};
            if (l.rating) lo["rating"] = l.rating;
            if (l.pass) lo["pass"] = double(l.pass);
            if (l.number) lo["number"] = l.number;
            lanes.append(lo);
        }
        o["lanes"] = lanes;
    }
    if (!t.lanesShown) o["lanesShown"] = false;
    if (t.group) o["group"] = double(t.group);
    if (t.outOfGroup) o["outOfGroup"] = true;
    if (!t.color.empty()) o["color"] = qs(t.color);
    if (t.colorClips) o["colorClips"] = true;
    if (!t.groupSwitches.empty()) {
        QJsonObject sw;
        for (const auto& [name, on] : t.groupSwitches) sw[qs(name)] = on;
        o["groupSwitches"] = sw;
    }
    if (!t.sampler.empty()) {
        QJsonArray pads, passes;
        for (const SamplerSlot& sl : t.sampler.pads) {
            QJsonObject so{{"key", sl.key}};
            if (!sl.name.empty()) so["name"] = qs(sl.name);
            QJsonArray sounds;
            for (const SamplerSound& sd : sl.sounds) {
                QJsonObject d{{"path", qs(sd.path)}};
                if (tSoundBase && !sd.path.empty()) d["relPath"] = tSoundBase->relativeFilePath(qs(sd.path));
                if (sd.start != 0) d["start"] = sd.start;
                if (sd.end != 0) d["end"] = sd.end;
                if (sd.velLow != 1) d["velLow"] = sd.velLow;
                if (sd.velHigh != 127) d["velHigh"] = sd.velHigh;
                sounds.append(d);
            }
            so["sounds"] = sounds;
            if (sl.gainDb != 0) so["gain"] = sl.gainDb;
            if (sl.attack != 0) so["attack"] = sl.attack;
            if (sl.release != 0.02) so["release"] = sl.release;
            if (!sl.oneShot) so["oneShot"] = false;
            if (sl.choke) so["choke"] = sl.choke;
            if (sl.pitchVariation != 0) so["pitchVariation"] = sl.pitchVariation;
            if (sl.levelVariation != 0) so["levelVariation"] = sl.levelVariation;
            if (sl.velocityCurve != 0) so["velocityCurve"] = sl.velocityCurve;
            if (!sl.velocityPoints.empty()) {
                QJsonArray points;
                for (const auto& [in, out] : sl.velocityPoints) points.append(QJsonArray{in, out});
                so["velocityPoints"] = points;
            }
            if (sl.output) so["output"] = double(sl.output);
            if (sl.deviceOutput) so["deviceOutput"] = sl.deviceOutput;
            if (sl.syncBeats > 0) so["syncBeats"] = sl.syncBeats;
            pads.append(so);
        }
        for (const SamplerPass& ps : t.sampler.passes) {
            QJsonArray notes;
            for (const SamplerNote& n : ps.notes) notes.append(QJsonArray{n.key, n.velocity, double(n.at), double(n.length)});
            QJsonObject po{{"lane", double(ps.lane)}, {"seed", double(ps.seed)}, {"notes", notes}};
            if (ps.track) po["track"] = double(ps.track);
            passes.append(po);
        }
        QJsonObject so;
        if (t.sampler.clipPerHit) so["clipPerHit"] = true;
        if (!t.sampler.clock.empty()) so["clock"] = QString::fromStdString(t.sampler.clock);
        if (t.sampler.bpm != 120) so["bpm"] = t.sampler.bpm;
        if (!pads.isEmpty()) so["slots"] = pads;
        if (!passes.isEmpty()) so["passes"] = passes;
        o["sampler"] = so;
    }
    if (!t.versions.empty()) {
        QJsonArray versions;
        for (const TrackVersion& v : t.versions) {
            QJsonObject vo{{"name", qs(v.name)}};
            QJsonArray clips;
            for (const auto& c : v.clips) clips.append(clipToJson(c));
            if (!clips.isEmpty()) vo["clips"] = clips;
            if (const QJsonArray trs = transitionsToJson(v.transitions); !trs.isEmpty()) vo["transitions"] = trs;
            versions.append(vo);
        }
        o["versions"] = versions;
        o["version"] = t.version;
    }
    return o;
}

Track trackFromJson(const QJsonObject& o, TrackKind kind) {
    Track t;
    t.kind = kind;
    t.id = Id(i64(o.value("id")));
    t.name = ss(o.value("name"));
    for (const auto& c : o.value("clips").toArray()) t.clips.push_back(clipFromJson(c.toObject()));
    t.transitions = transitionsFromJson(o.value("transitions"));
    t.muted = o.value("muted").toBool(false);
    t.solo = o.value("solo").toBool(false);
    t.locked = o.value("locked").toBool(false);
    t.syncLock = o.value("syncLock").toBool(true);
    t.volumeDb = o.value("volumeDb").toDouble(0);
    t.pan = o.value("pan").toDouble(0);
    t.height = o.value("height").toInt(0);
    t.pinned = o.value("pinned").toBool(false);
    for (const auto& e : o.value("effects").toArray()) t.effects.push_back(effectFromJson(e));
    t.output = Id(i64(o.value("output")));
    if (o.contains("surround")) t.surround = surroundFromJson(o.value("surround"));
    if (o.contains("volumeAuto")) t.volumeAuto = paramFromJson(o.value("volumeAuto"));
    if (o.contains("panAuto")) t.panAuto = paramFromJson(o.value("panAuto"));
    if (o.contains("surroundXAuto")) t.surroundXAuto = paramFromJson(o.value("surroundXAuto"));
    if (o.contains("surroundYAuto")) t.surroundYAuto = paramFromJson(o.value("surroundYAuto"));
    if (o.contains("surroundZAuto")) t.surroundZAuto = paramFromJson(o.value("surroundZAuto"));
    if (o.contains("muteAuto")) t.muteAuto = paramFromJson(o.value("muteAuto"));
    if (o.contains("volumeTrim")) t.volumeTrim = paramFromJson(o.value("volumeTrim"));
    t.automation = std::clamp(o.value("automation").toInt(1), 0, kAutomationModes - 1);
    for (const auto& v : o.value("sends").toArray()) {
        const QJsonObject so = v.toObject();
        Send sd;
        sd.bus = Id(i64(so.value("bus")));
        sd.levelDb = so.value("levelDb").toDouble(0);
        sd.preFader = so.value("preFader").toBool(false);
        sd.muted = so.value("muted").toBool(false);
        if (so.contains("levelAuto")) sd.levelAuto = paramFromJson(so.value("levelAuto"));
        if (so.contains("levelTrim")) sd.levelTrim = paramFromJson(so.value("levelTrim"));
        if (sd.bus) t.sends.push_back(std::move(sd));
    }
    t.folder = ss(o.value("folder"));
    for (const auto& v : o.value("lanes").toArray()) {
        const QJsonObject lo = v.toObject();
        TakeLane l;
        l.id = Id(i64(lo.value("id")));
        l.name = ss(lo.value("name"));
        l.mediaId = Id(i64(lo.value("media")));
        l.start = i64(lo.value("start"));
        l.rating = std::clamp(lo.value("rating").toInt(0), 0, 5);
        l.pass = Id(i64(lo.value("pass")));
        l.number = std::max(0, lo.value("number").toInt(0));
        if (l.mediaId) t.lanes.push_back(std::move(l));
    }
    t.lanesShown = o.value("lanesShown").toBool(true);
    t.group = Id(i64(o.value("group")));
    t.outOfGroup = !t.group && o.value("outOfGroup").toBool(false);
    t.color = normalizeTrackColor(ss(o.value("color")));
    t.colorClips = o.value("colorClips").toBool(false);
    {
        const QJsonObject sw = o.value("groupSwitches").toObject();
        for (auto it = sw.begin(); it != sw.end(); ++it)
            if (it.value().isBool() && isGroupSwitchName(it.key().toStdString())) t.groupSwitches[it.key().toStdString()] = it.value().toBool();
    }
    {
        const QJsonObject so = o.value("sampler").toObject();
        t.sampler.clipPerHit = so.value("clipPerHit").toBool(false);
        t.sampler.clock = so.value("clock").toString().toStdString();
        if (t.sampler.clock != "tempo" && t.sampler.clock != "midi") t.sampler.clock.clear();
        t.sampler.bpm = std::clamp(so.value("bpm").toDouble(120), 1.0, 999.0);
        for (const auto& v : so.value("slots").toArray()) {
            const QJsonObject x = v.toObject();
            SamplerSlot sl;
            sl.key = std::clamp(x.value("key").toInt(60), 0, 127);
            sl.name = ss(x.value("name"));
            for (const auto& d : x.value("sounds").toArray()) {
                const QJsonObject y = d.toObject();
                SamplerSound sd;
                sd.path = ss(y.value("path"));
                if (tSoundBase && y.contains("relPath") && !QFileInfo::exists(qs(sd.path))) {  // (a moved project)
                    const QString rel = tSoundBase->absoluteFilePath(y.value("relPath").toString());
                    if (QFileInfo::exists(rel)) sd.path = QDir::cleanPath(rel).toStdString();
                }
                sd.start = std::max(0.0, y.value("start").toDouble(0));
                sd.end = std::max(0.0, y.value("end").toDouble(0));
                sd.velLow = std::clamp(y.value("velLow").toInt(1), 1, 127);
                sd.velHigh = std::clamp(y.value("velHigh").toInt(127), sd.velLow, 127);
                if (!sd.path.empty()) sl.sounds.push_back(std::move(sd));
            }
            sl.gainDb = std::clamp(x.value("gain").toDouble(0), -96.0, 24.0);
            sl.attack = std::clamp(x.value("attack").toDouble(0), 0.0, 10.0);
            sl.release = std::clamp(x.value("release").toDouble(0.02), 0.0, 10.0);
            sl.oneShot = x.value("oneShot").toBool(true);
            sl.choke = std::clamp(x.value("choke").toInt(0), 0, 16);
            sl.pitchVariation = std::clamp(x.value("pitchVariation").toDouble(0), 0.0, 12.0);
            sl.levelVariation = std::clamp(x.value("levelVariation").toDouble(0), 0.0, 24.0);
            sl.velocityCurve = std::clamp(x.value("velocityCurve").toInt(0), 0, 3);
            for (const auto& pt : x.value("velocityPoints").toArray()) {
                const QJsonArray a = pt.toArray();
                if (a.size() >= 2) sl.velocityPoints.push_back({std::clamp(a[0].toInt(), 1, 127), std::clamp(a[1].toInt(), 1, 127)});
            }
            sl.output = Id(i64(x.value("output")));
            sl.deviceOutput = std::clamp(x.value("deviceOutput").toInt(0), 0, 255);
            sl.syncBeats = std::clamp(x.value("syncBeats").toDouble(0), 0.0, 64.0);
            if (std::none_of(t.sampler.pads.begin(), t.sampler.pads.end(), [&](const SamplerSlot& e) { return e.key == sl.key; }))
                t.sampler.pads.push_back(std::move(sl));
        }
        for (const auto& v : so.value("passes").toArray()) {
            const QJsonObject x = v.toObject();
            SamplerPass ps;
            ps.lane = Id(i64(x.value("lane")));
            ps.seed = uint32_t(i64(x.value("seed")));
            ps.track = Id(i64(x.value("track")));
            for (const auto& n : x.value("notes").toArray()) {
                const QJsonArray a = n.toArray();
                if (a.size() < 4) continue;
                SamplerNote sn;
                sn.key = std::clamp(a[0].toInt(), 0, 127);
                sn.velocity = std::clamp(a[1].toInt(), 1, 127);
                sn.at = i64(a[2]);
                sn.length = std::max<int64_t>(0, i64(a[3]));
                ps.notes.push_back(sn);
            }
            if (ps.lane) t.sampler.passes.push_back(std::move(ps));
        }
    }
    for (const auto& v : o.value("versions").toArray()) {
        const QJsonObject vo = v.toObject();
        TrackVersion tv;
        tv.name = ss(vo.value("name"));
        for (const auto& c : vo.value("clips").toArray()) tv.clips.push_back(clipFromJson(c.toObject()));
        std::sort(tv.clips.begin(), tv.clips.end(), [](const Clip& a, const Clip& b) { return a.start < b.start; });
        tv.transitions = transitionsFromJson(vo.value("transitions"));
        t.versions.push_back(std::move(tv));
    }
    t.version = t.versions.empty() ? 0 : std::clamp(o.value("version").toInt(0), 0, int(t.versions.size()) - 1);
    std::sort(t.clips.begin(), t.clips.end(), [](const Clip& a, const Clip& b) { return a.start < b.start; });
    return t;
}

QJsonObject captionTrackToJson(const CaptionTrack& t) {
    const CaptionStyle& st = t.style;
    QJsonObject style{{"font", qs(st.font)},
                      {"size", st.size},
                      {"bold", st.bold},
                      {"text", QJsonArray{st.textR, st.textG, st.textB}},
                      {"boxOpacity", st.boxOpacity},
                      {"box", QJsonArray{st.boxR, st.boxG, st.boxB}},
                      {"outline", st.outline},
                      {"position", st.position}};
    if (st.animation) style["animation"] = st.animation;
    const CaptionStyle def;
    if (st.hiR != def.hiR || st.hiG != def.hiG || st.hiB != def.hiB) style["highlight"] = QJsonArray{st.hiR, st.hiG, st.hiB};
    if (st.outlineR != 0 || st.outlineG != 0 || st.outlineB != 0) style["outlineColor"] = QJsonArray{st.outlineR, st.outlineG, st.outlineB};
    if (st.shadow != def.shadow) style["shadow"] = st.shadow;
    if (st.shadowOpacity != def.shadowOpacity) style["shadowOpacity"] = st.shadowOpacity;
    if (st.allCaps) style["allCaps"] = true;
    QJsonArray items;
    for (const Caption& c : t.captions) {
        QJsonArray item{double(c.start), double(c.end), qs(c.text)};
        const int keypad = captionKeypad(c);
        if (!c.wordTimes.empty() || keypad != 2 || c.italic || !c.colour.empty()) {
            QJsonArray w;
            for (double f : c.wordTimes) w.append(std::round(f * 10000) / 10000);
            item.append(w);
        }
        if (keypad != 2 || c.italic || !c.colour.empty()) item.append(keypad);  // out of its usual place: where, as a keypad digit
        if (c.italic || !c.colour.empty()) item.append(c.italic ? 1 : 0);
        if (!c.colour.empty()) item.append(qs(c.colour));
        items.append(item);
    }
    QJsonObject o{{"id", double(t.id)},   {"name", qs(t.name)},   {"language", qs(t.language)},
                  {"visible", t.visible}, {"style", style},       {"captions", items}};
    if (!t.format.empty()) o["format"] = qs(t.format);
    return o;
}

CaptionTrack captionTrackFromJson(const QJsonObject& o) {
    CaptionTrack t;
    t.id = Id(i64(o.value("id")));
    t.name = ss(o.value("name"));
    t.language = ss(o.value("language"));
    t.format = ss(o.value("format"));
    t.visible = o.value("visible").toBool(true);
    const QJsonObject so = o.value("style").toObject();
    CaptionStyle& st = t.style;
    const CaptionStyle def;
    st.font = so.contains("font") ? ss(so.value("font")) : def.font;
    st.size = so.value("size").toDouble(def.size);
    st.bold = so.value("bold").toBool(def.bold);
    const QJsonArray tc = so.value("text").toArray(), bc = so.value("box").toArray();
    if (tc.size() == 3) st.textR = tc.at(0).toDouble(), st.textG = tc.at(1).toDouble(), st.textB = tc.at(2).toDouble();
    if (bc.size() == 3) st.boxR = bc.at(0).toDouble(), st.boxG = bc.at(1).toDouble(), st.boxB = bc.at(2).toDouble();
    st.boxOpacity = so.value("boxOpacity").toDouble(def.boxOpacity);
    st.outline = so.value("outline").toDouble(def.outline);
    st.position = so.value("position").toDouble(def.position);
    st.animation = so.value("animation").toInt(def.animation);
    const QJsonArray hc = so.value("highlight").toArray();
    if (hc.size() == 3) st.hiR = hc.at(0).toDouble(), st.hiG = hc.at(1).toDouble(), st.hiB = hc.at(2).toDouble();
    const QJsonArray oc = so.value("outlineColor").toArray();
    if (oc.size() == 3) st.outlineR = oc.at(0).toDouble(), st.outlineG = oc.at(1).toDouble(), st.outlineB = oc.at(2).toDouble();
    st.shadow = so.value("shadow").toDouble(def.shadow);
    st.shadowOpacity = so.value("shadowOpacity").toDouble(def.shadowOpacity);
    st.allCaps = so.value("allCaps").toBool(false);
    for (const auto& v : o.value("captions").toArray()) {
        const QJsonArray a = v.toArray();
        if (a.size() < 3) continue;
        Caption c{i64(a.at(0)), i64(a.at(1)), ss(a.at(2)), {}};
        for (const auto& w : a.at(3).toArray()) c.wordTimes.push_back(w.toDouble());
        setCaptionKeypad(c, a.at(4).toInt(2));
        c.italic = a.at(5).toInt(0) == 1;
        c.colour = ss(a.at(6));
        t.captions.push_back(std::move(c));
    }
    normalizeCaptions(t.captions);
    return t;
}

// The mark standing for the n-th track of a project written with its tracks apart (textByTracks).
QString trackMark(size_t n) { return QChar(1) + QStringLiteral("track %1").arg(n) + QChar(1); }

QJsonObject sequenceToJson(const Sequence& s, std::vector<const Track*>* apart = nullptr) {
    QJsonObject o{{"id", double(s.id)},
                  {"name", qs(s.name)},
                  {"width", s.width},
                  {"height", s.height},
                  {"fps", QJsonArray{s.fps.num, s.fps.den}},
                  {"sampleRate", s.sampleRate},
                  {"in", double(s.inPoint)},
                  {"out", double(s.outPoint)},
                  {"playhead", double(s.playhead)}};
    QJsonArray v, a;
    auto put = [apart](QJsonArray& to, const Track& t) {
        if (!apart) return to.append(trackToJson(t));
        to.append(trackMark(apart->size()));
        apart->push_back(&t);
    };
    for (const auto& t : s.videoTracks) put(v, t);
    for (const auto& t : s.audioTracks) put(a, t);
    const QJsonArray m = markersToJson(s.markers);
    o["video"] = v;
    o["audio"] = a;
    o["markers"] = m;
    if (!s.captionTracks.empty()) {
        QJsonArray c;
        for (const auto& t : s.captionTracks) c.append(captionTrackToJson(t));
        o["captions"] = c;
    }
    if (!s.adrCues.empty()) {
        QJsonArray cues;
        for (const AdrCue& q : s.adrCues) {
            QJsonObject qo{{"id", double(q.id)}, {"name", qs(q.name)}, {"start", double(q.start)}, {"end", double(q.end)}};
            if (!q.character.empty()) qo["character"] = qs(q.character);
            if (!q.line.empty()) qo["line"] = qs(q.line);
            if (!q.note.empty()) qo["note"] = qs(q.note);
            if (q.status) qo["status"] = q.status;
            if (q.clip) qo["clip"] = double(q.clip);
            cues.append(qo);
        }
        o["adrCues"] = cues;
    }
    if (!s.vfxShots.empty()) {
        QJsonArray shots;
        for (const VfxShotRecord& v : s.vfxShots) {
            QJsonObject vo{{"name", qs(v.name)}, {"clip", double(v.clip)}, {"plateMedia", double(v.plateMedia)}, {"cutSource", v.cutSource},
                           {"folder", qs(v.folder)}, {"plate", qs(v.plate)}, {"firstFrame", v.firstFrame}, {"lastFrame", v.lastFrame},
                           {"cutIn", v.cutIn}, {"cutOut", v.cutOut}, {"width", v.width}, {"height", v.height},
                           {"fps", QJsonArray{double(v.fps.num), double(v.fps.den)}}};
            if (!v.colorSpace.empty()) vo["colorSpace"] = qs(v.colorSpace);
            if (!v.amf.empty()) vo["amf"] = qs(v.amf);
            if (!v.script.empty()) vo["script"] = qs(v.script);
            if (v.status) vo["status"] = v.status;
            if (!v.note.empty()) vo["note"] = qs(v.note);
            if (v.version) vo["version"] = v.version;
            QJsonArray versions;
            for (const VfxVersion& r : v.versions) {
                QJsonObject ro{{"number", r.number}, {"path", qs(r.path)}, {"media", double(r.media)}};
                QJsonArray problems;
                for (const std::string& pr : r.problems) problems.append(qs(pr));
                if (!problems.isEmpty()) ro["problems"] = problems;
                versions.append(ro);
            }
            if (!versions.isEmpty()) vo["versions"] = versions;
            shots.append(vo);
        }
        o["vfxShots"] = shots;
    }
    if (!s.vfxReturns.empty()) o["vfxReturns"] = qs(s.vfxReturns);
    if (!s.vfxPattern.empty()) o["vfxPattern"] = qs(s.vfxPattern);
    if (!s.buses.empty()) {
        QJsonArray buses;
        for (const auto& b : s.buses) {
            QJsonArray fx;
            for (const auto& e : b.effects) fx.append(effectToJson(e));
            QJsonObject bo{{"id", double(b.id)}, {"name", qs(b.name)}, {"effects", fx},
                           {"volumeDb", b.volumeDb}, {"pan", b.pan}, {"muted", b.muted}};
            if (const QJsonValue sp = surroundToJson(b.surround); !sp.isUndefined()) bo["surround"] = sp;
            if (b.volumeAuto.animated()) bo["volumeAuto"] = paramToJson(b.volumeAuto);
            if (b.panAuto.animated()) bo["panAuto"] = paramToJson(b.panAuto);
            if (b.muteAuto.animated()) bo["muteAuto"] = paramToJson(b.muteAuto);
            if (b.volumeTrim.animated() || b.volumeTrim.value != 0) bo["volumeTrim"] = paramToJson(b.volumeTrim);
            if (b.automation != 1) bo["automation"] = b.automation;
            buses.append(bo);
        }
        o["buses"] = buses;
    }
    if (!s.masterEffects.empty()) {
        QJsonArray fx;
        for (const auto& e : s.masterEffects) fx.append(effectToJson(e));
        o["masterEffects"] = fx;
    }
    if (!s.colorGroups.empty()) {
        QJsonArray groups;
        for (const ColorGroup& g : s.colorGroups) {
            QJsonArray pre, post;
            for (const auto& e : g.pre) pre.append(effectToJson(e));
            for (const auto& e : g.post) post.append(effectToJson(e));
            QJsonObject go{{"id", double(g.id)}, {"postId", double(g.postId)}, {"name", qs(g.name)}, {"pre", pre}, {"post", post}};
            if (!g.preGrade.empty()) go["preGrade"] = gradeGraphToJson(g.preGrade);
            if (!g.postGrade.empty()) go["postGrade"] = gradeGraphToJson(g.postGrade);
            if (g.parent) go["parent"] = double(g.parent);
            if (!g.kind.empty()) go["kind"] = qs(g.kind);
            if (g.locked) go["locked"] = true;
            groups.append(go);
        }
        o["colorGroups"] = groups;
    }
    if (!s.sharedNodes.empty()) {
        QJsonArray shared;
        for (const SharedNode& n : s.sharedNodes) {
            QJsonArray fx;
            for (const auto& e : n.effects) fx.append(effectToJson(e));
            shared.append(QJsonObject{{"id", double(n.id)}, {"name", qs(n.name)}, {"effects", fx}});
        }
        o["sharedNodes"] = shared;
    }
    if (s.masterVolumeDb != 0) o["masterVolumeDb"] = s.masterVolumeDb;
    if (s.multicam) o["multicam"] = true;
    if (!s.folderGains.empty()) {
        QJsonObject gains;
        for (const auto& [k, db] : s.folderGains) gains[qs(k)] = db;
        o["folderGains"] = gains;
    }
    if (!s.trackGroups.empty()) {
        QJsonArray groups;
        for (const TrackGroup& g : s.trackGroups) {
            QJsonObject go{{"id", double(g.id)}, {"name", qs(g.name)}};
            // The switches as they differ from a new group's (all on), and its suspension.
            const TrackGroup fresh;
            if (g.editing != fresh.editing) go["editing"] = g.editing;
            if (g.mute != fresh.mute) go["mute"] = g.mute;
            if (g.volume != fresh.volume) go["volume"] = g.volume;
            if (g.pan != fresh.pan) go["pan"] = g.pan;
            if (g.automation != fresh.automation) go["automation"] = g.automation;
            if (g.record != fresh.record) go["record"] = g.record;
            if (g.comp != fresh.comp) go["comp"] = g.comp;
            // (solo and show as they differ from mute, and lock when on: a group saved before they were its own reads so)
            if (g.solo != g.mute) go["solo"] = g.solo;
            if (g.show != g.mute) go["show"] = g.show;
            if (g.lock) go["lock"] = true;
            if (g.suspended) go["suspended"] = true;
            if (!g.folders.empty()) {
                QJsonArray folders;
                for (const std::string& f : g.folders) folders.append(qs(f));
                go["folders"] = folders;
            }
            groups.append(go);
        }
        o["trackGroups"] = groups;
    }
    if (s.groupsSuspended) o["groupsSuspended"] = true;
    if (!s.mutedRoles.empty()) {
        QJsonArray roles;
        for (const std::string& r : s.mutedRoles) roles.append(qs(r));
        o["mutedRoles"] = roles;
    }
    if (!s.collapsedFolders.empty()) {
        QJsonArray folders;
        for (const std::string& f : s.collapsedFolders) folders.append(qs(f));
        o["collapsedFolders"] = folders;
    }
    if (s.colorSpace != "rec709") o["colorSpace"] = qs(s.colorSpace);
    if (s.colorSpaceChosen) o["colorSpaceChosen"] = true;
    if (!s.workingSpace.empty()) o["workingSpace"] = qs(s.workingSpace);
    if (!s.outputTransform.empty()) o["outputTransform"] = qs(s.outputTransform);
    if (s.hdrPeakNits != 1000) o["hdrPeakNits"] = s.hdrPeakNits;
    if (s.shutterAngle != 180) o["shutterAngle"] = s.shutterAngle;
    if (!s.trimTargets.empty()) {
        QJsonArray targets;
        for (const TrimTarget& tt : s.trimTargets) {
            QJsonObject t{{"id", qs(tt.id)}, {"name", qs(tt.name)}, {"colorSpace", qs(tt.colorSpace)}, {"peakNits", tt.peakNits}};
            if (!tt.toneMapping.empty()) t["toneMapping"] = qs(tt.toneMapping);
            targets.append(t);
        }
        o["trimTargets"] = targets;
    }
    if (s.hdrMaxCll > 0) o["hdrMaxCll"] = s.hdrMaxCll;
    if (s.hdrMaxFall > 0) o["hdrMaxFall"] = s.hdrMaxFall;
    if (!s.hdr10Plus.empty()) {
        // Each scene as [start, end, maxR, maxG, maxB, average, seven percentiles, key].
        QJsonArray scenes;
        for (const Hdr10PlusScene& sc : s.hdr10Plus) {
            QJsonArray a{double(sc.start), double(sc.end), sc.maxScl[0], sc.maxScl[1], sc.maxScl[2], sc.average};
            for (double v : sc.percentiles) a.append(v);
            a.append(qs(sc.key));
            scenes.append(a);
        }
        o["hdr10Plus"] = scenes;
    }
    if (!s.adaptiveHdr.empty()) o["adaptiveHdr"] = adaptiveHdrToJson(s.adaptiveHdr);
    if (!s.fields.empty()) {
        QJsonArray fields;
        for (const TemplateField& f : s.fields)
            fields.append(QJsonObject{{"id", qs(f.id)}, {"label", qs(f.label)}, {"kind", qs(f.kind)}, {"clip", double(f.clip)},
                                      {"effect", double(f.effect)}, {"param", qs(f.param)}});
        o["fields"] = fields;
    }
    if (s.spherical) o["spherical"] = true;
    if (s.vr180) o["vr180"] = true;
    if (s.stereo3d) o["stereo3d"] = true;
    if (s.audioLayout != "stereo") o["audioLayout"] = qs(s.audioLayout);
    if (s.downmixCentreDb != -3) o["downmixCentreDb"] = s.downmixCentreDb;
    if (s.downmixSurroundDb != -3) o["downmixSurroundDb"] = s.downmixSurroundDb;
    if (!s.preferredDownmix.empty()) o["preferredDownmix"] = qs(s.preferredDownmix);
    if (s.mixingLevel) o["mixingLevel"] = s.mixingLevel;
    if (!s.roomType.empty()) o["roomType"] = qs(s.roomType);
    if (!s.filmGauge.empty()) o["filmGauge"] = qs(s.filmGauge);
    return o;
}

Sequence sequenceFromJson(const QJsonObject& o) {
    Sequence s;
    s.id = Id(i64(o.value("id")));
    s.name = ss(o.value("name"));
    s.width = std::max(16, o.value("width").toInt(1920));
    s.height = std::max(16, o.value("height").toInt(1080));
    QJsonArray fps = o.value("fps").toArray();
    if (fps.size() == 2) s.fps = Rational{fps.at(0).toInt(30), fps.at(1).toInt(1)};
    if (!s.fps.valid()) s.fps = Rational{30, 1};
    s.sampleRate = o.value("sampleRate").toInt(48000);
    s.inPoint = i64(o.value("in"), -1);
    s.outPoint = i64(o.value("out"), -1);
    s.playhead = i64(o.value("playhead"), 0);
    s.multicam = o.value("multicam").toBool(false);
    for (const auto& f : o.value("collapsedFolders").toArray()) s.collapsedFolders.push_back(f.toString().toStdString());
    for (const auto& r : o.value("mutedRoles").toArray()) s.mutedRoles.push_back(r.toString().toStdString());
    const QJsonObject gains = o.value("folderGains").toObject();
    for (auto it = gains.begin(); it != gains.end(); ++it) s.folderGains[it.key().toStdString()] = it.value().toDouble();
    for (const auto& v : o.value("trackGroups").toArray()) {
        const QJsonObject go = v.toObject();
        TrackGroup g;
        g.id = Id(i64(go.value("id")));
        g.name = ss(go.value("name"));
        g.editing = go.value("editing").toBool(true);
        g.mute = go.value("mute").toBool(true);
        g.volume = go.value("volume").toBool(true);
        g.pan = go.value("pan").toBool(true);
        g.automation = go.value("automation").toBool(true);
        g.record = go.value("record").toBool(true);
        g.comp = go.value("comp").toBool(true);
        g.solo = go.value("solo").toBool(g.mute);
        g.show = go.value("show").toBool(g.mute);
        g.lock = go.value("lock").toBool(false);
        g.suspended = go.value("suspended").toBool(false);
        for (const auto& f : go.value("folders").toArray()) {
            const std::string key = ss(f);
            if (key.size() > 2 && (key.rfind("V/", 0) == 0 || key.rfind("A/", 0) == 0) &&
                std::find(g.folders.begin(), g.folders.end(), key) == g.folders.end())
                g.folders.push_back(key);
        }
        if (g.id) s.trackGroups.push_back(std::move(g));
    }
    s.groupsSuspended = o.value("groupsSuspended").toBool(false);
    s.colorSpace = o.contains("colorSpace") ? ss(o.value("colorSpace")) : "rec709";
    s.colorSpaceChosen = o.value("colorSpaceChosen").toBool();
    s.workingSpace = ss(o.value("workingSpace"));
    s.outputTransform = ss(o.value("outputTransform"));
    s.hdrPeakNits = std::clamp(o.value("hdrPeakNits").toDouble(1000), 100.0, 10000.0);
    s.shutterAngle = std::clamp(o.value("shutterAngle").toDouble(180), 0.0, 720.0);
    for (const auto& v : o.value("trimTargets").toArray()) {
        const QJsonObject tt = v.toObject();
        TrimTarget target{ss(tt.value("id")), ss(tt.value("name")), ss(tt.value("colorSpace")), std::clamp(tt.value("peakNits").toDouble(100), 100.0, 10000.0),
                          ss(tt.value("toneMapping"))};
        if (!target.id.empty() && std::none_of(s.trimTargets.begin(), s.trimTargets.end(), [&](const TrimTarget& x) { return x.id == target.id; }))
            s.trimTargets.push_back(std::move(target));
    }
    s.hdrMaxCll = std::clamp(o.value("hdrMaxCll").toDouble(0), 0.0, 10000.0);
    s.hdrMaxFall = std::clamp(o.value("hdrMaxFall").toDouble(0), 0.0, s.hdrMaxCll);
    for (const auto& v : o.value("hdr10Plus").toArray()) {
        const QJsonArray a = v.toArray();
        if (a.size() != 14) continue;
        Hdr10PlusScene sc;
        sc.start = wholeNumber(a.at(0).toDouble());
        sc.end = wholeNumber(a.at(1).toDouble());
        if (sc.end <= sc.start || (!s.hdr10Plus.empty() && sc.start < s.hdr10Plus.back().end)) continue;
        auto nits = [&](int i) { return std::clamp(a.at(i).toDouble(), 0.0, 10000.0); };
        for (int c = 0; c < 3; ++c) sc.maxScl[c] = nits(2 + c);
        sc.average = nits(5);
        for (int i = 0; i < 7; ++i) sc.percentiles[i] = nits(6 + i);
        sc.key = ss(a.at(13));
        s.hdr10Plus.push_back(sc);
    }
    s.adaptiveHdr = adaptiveHdrFromJson(o.value("adaptiveHdr").toArray());
    for (const auto& v : o.value("fields").toArray()) {
        const QJsonObject f = v.toObject();
        TemplateField t;
        t.id = ss(f.value("id"));
        t.label = ss(f.value("label"));
        t.kind = ss(f.value("kind"));
        t.clip = Id(i64(f.value("clip")));
        t.effect = Id(i64(f.value("effect")));
        t.param = ss(f.value("param"));
        static const std::set<std::string> kinds = {"text", "color", "number", "toggle", "choice", "media"};
        if (!t.id.empty() && kinds.count(t.kind)) s.fields.push_back(std::move(t));
    }
    s.spherical = o.value("spherical").toBool(false);
    s.vr180 = o.value("vr180").toBool(false);
    s.stereo3d = o.value("stereo3d").toBool(false);
    s.audioLayout = o.contains("audioLayout") ? ss(o.value("audioLayout")) : "stereo";
    if (std::find(audioLayouts().begin(), audioLayouts().end(), s.audioLayout) == audioLayouts().end()) s.audioLayout = "stereo";
    s.downmixCentreDb = std::clamp(o.value("downmixCentreDb").toDouble(-3), -99.0, 3.0);
    s.downmixSurroundDb = std::clamp(o.value("downmixSurroundDb").toDouble(-3), -99.0, 0.0);
    s.preferredDownmix = ss(o.value("preferredDownmix"));
    if (s.preferredDownmix != "loro" && s.preferredDownmix != "ltrt") s.preferredDownmix.clear();
    s.mixingLevel = o.value("mixingLevel").toInt(0);
    if (s.mixingLevel < 80 || s.mixingLevel > 111) s.mixingLevel = 0;
    s.roomType = ss(o.value("roomType"));
    if (s.roomType != "large" && s.roomType != "small") s.roomType.clear();
    s.filmGauge = ss(o.value("filmGauge"));
    if (!s.filmGauge.empty()) s.filmGauge = filmGauge(s.filmGauge).id;
    for (const auto& t : o.value("video").toArray()) s.videoTracks.push_back(trackFromJson(t.toObject(), TrackKind::Video));
    for (const auto& t : o.value("audio").toArray()) s.audioTracks.push_back(trackFromJson(t.toObject(), TrackKind::Audio));
    s.markers = markersFromJson(o.value("markers"));
    for (const auto& c : o.value("captions").toArray()) s.captionTracks.push_back(captionTrackFromJson(c.toObject()));
    for (const auto& v : o.value("adrCues").toArray()) {
        const QJsonObject qo = v.toObject();
        AdrCue q;
        q.id = Id(i64(qo.value("id")));
        q.name = ss(qo.value("name"));
        q.character = ss(qo.value("character"));
        q.line = ss(qo.value("line"));
        q.note = ss(qo.value("note"));
        q.start = i64(qo.value("start"));
        q.end = i64(qo.value("end"));
        q.status = std::clamp(qo.value("status").toInt(0), 0, 3);
        q.clip = Id(i64(qo.value("clip")));
        if (q.id && q.end > q.start) s.adrCues.push_back(std::move(q));
    }
    for (const auto& v : o.value("vfxShots").toArray()) {
        const QJsonObject vo = v.toObject();
        VfxShotRecord r;
        r.name = ss(vo.value("name"));
        r.clip = Id(i64(vo.value("clip")));
        r.plateMedia = Id(i64(vo.value("plateMedia")));
        r.cutSource = vo.value("cutSource").toDouble();
        r.folder = ss(vo.value("folder"));
        r.plate = ss(vo.value("plate"));
        // (frame numbers kept where their differences cannot overflow; a rate of whole numbers)
        auto frame = [&](const char* key) { return std::clamp(vo.value(key).toInt(), -100000000, 100000000); };
        r.firstFrame = frame("firstFrame"), r.lastFrame = frame("lastFrame");
        r.cutIn = frame("cutIn"), r.cutOut = frame("cutOut");
        r.width = std::clamp(vo.value("width").toInt(), 0, 1 << 16), r.height = std::clamp(vo.value("height").toInt(), 0, 1 << 16);
        const QJsonArray fps = vo.value("fps").toArray();
        if (fps.size() == 2) {
            const int num = fps[0].toInt(0), den = fps[1].toInt(0);
            if (num >= 1 && num <= 1000000 && den >= 1 && den <= 1000000) r.fps = {num, den};
        }
        r.colorSpace = ss(vo.value("colorSpace"));
        r.amf = ss(vo.value("amf"));
        r.script = ss(vo.value("script"));
        r.status = std::clamp(vo.value("status").toInt(0), 0, 3);
        r.note = ss(vo.value("note"));
        for (const auto& rv : vo.value("versions").toArray()) {
            const QJsonObject ro = rv.toObject();
            VfxVersion ver;
            ver.number = ro.value("number").toInt();
            ver.path = ss(ro.value("path"));
            ver.media = Id(i64(ro.value("media")));
            for (const auto& pr : ro.value("problems").toArray()) ver.problems.push_back(ss(pr));
            if (ver.number > 0) r.versions.push_back(std::move(ver));
        }
        r.version = std::max(0, vo.value("version").toInt(0));
        if (!r.name.empty()) s.vfxShots.push_back(std::move(r));
    }
    s.vfxReturns = ss(o.value("vfxReturns"));
    s.vfxPattern = ss(o.value("vfxPattern"));
    for (const auto& v : o.value("buses").toArray()) {
        const QJsonObject bo = v.toObject();
        Bus b;
        b.id = Id(i64(bo.value("id")));
        b.name = ss(bo.value("name"));
        for (const auto& e : bo.value("effects").toArray()) b.effects.push_back(effectFromJson(e));
        b.volumeDb = bo.value("volumeDb").toDouble(0);
        b.pan = bo.value("pan").toDouble(0);
        b.muted = bo.value("muted").toBool(false);
        if (bo.contains("surround")) b.surround = surroundFromJson(bo.value("surround"));
        if (bo.contains("volumeAuto")) b.volumeAuto = paramFromJson(bo.value("volumeAuto"));
        if (bo.contains("panAuto")) b.panAuto = paramFromJson(bo.value("panAuto"));
        if (bo.contains("muteAuto")) b.muteAuto = paramFromJson(bo.value("muteAuto"));
        if (bo.contains("volumeTrim")) b.volumeTrim = paramFromJson(bo.value("volumeTrim"));
        b.automation = std::clamp(bo.value("automation").toInt(1), 0, kAutomationModes - 1);
        s.buses.push_back(std::move(b));
    }
    for (const auto& e : o.value("masterEffects").toArray()) s.masterEffects.push_back(effectFromJson(e));
    for (const auto& gv : o.value("colorGroups").toArray()) {
        const QJsonObject go = gv.toObject();
        ColorGroup g;
        g.id = Id(i64(go.value("id")));
        g.postId = Id(i64(go.value("postId")));
        g.name = go.value("name").toString().toStdString();
        for (const auto& e : go.value("pre").toArray()) g.pre.push_back(effectFromJson(e));
        for (const auto& e : go.value("post").toArray()) g.post.push_back(effectFromJson(e));
        g.preGrade = gradeGraphFromJson(go.value("preGrade").toObject());
        g.postGrade = gradeGraphFromJson(go.value("postGrade").toObject());
        g.parent = Id(i64(go.value("parent")));
        g.kind = go.value("kind").toString().toStdString();
        g.locked = go.value("locked").toBool(false);
        if (g.id && g.postId) s.colorGroups.push_back(std::move(g));
    }
    // A group inside itself (a file edited by hand, or two merged edits) is taken out of the loop.
    for (ColorGroup& g : s.colorGroups) {
        size_t steps = 0;
        for (const ColorGroup* q = findColorGroup(s, g.parent); q && steps <= s.colorGroups.size(); q = findColorGroup(s, q->parent), ++steps)
            if (q->id == g.id) {
                g.parent = 0;
                break;
            }
    }
    for (const auto& nv : o.value("sharedNodes").toArray()) {
        const QJsonObject no = nv.toObject();
        SharedNode n;
        n.id = Id(i64(no.value("id")));
        n.name = ss(no.value("name"));
        for (const auto& e : no.value("effects").toArray()) n.effects.push_back(effectFromJson(e));
        if (n.id) s.sharedNodes.push_back(std::move(n));
    }
    // A colour node graph that does not hold together (a file edited by hand, or damaged) is read as the stack it
    // amounts to, and effects naming nodes not there are outside the graph, rather than not rendering at all.
    auto settle = [](std::vector<Effect>& effects, GradeGraph& g) {
        if (!g.empty() && !validGrade(g)) g = {};
        std::erase_if(effects, [&](const Effect& e) { return e.type == "grade_node" && !findGradeNode(g, e.node); });
        for (Effect& e : effects)
            if (e.node && !findGradeNode(g, e.node)) e.node = 0;
    };
    // Effects the renderer always ran ahead of the grade wherever they sat (Video NR, Super Scale...), left in a node by
    // a project saved before they were kept out of nodes: on the clip, outside the graph, as they ran (the node's
    // window, key and mix never applied to them), and off where the node had them off. They no longer belong to a
    // grade version: a stored version's go onto the clip, switched off, when the clip has none of that kind.
    auto takeOut = [](Clip& c) {
        for (Effect& e : c.effects)
            if (e.node && alwaysRanBeforeGrade(e.type)) {
                e.enabled = e.enabled && (!findGradeNode(c.grade, e.node) || liveGradeNode(c.grade, e.node));
                e.node = 0;
            }
        for (GradeVersion& v : c.gradeVersions)
            for (size_t i = 0; i < v.effects.size();) {
                if (!v.effects[i].node || !alwaysRanBeforeGrade(v.effects[i].type)) {
                    ++i;
                    continue;
                }
                Effect e = std::move(v.effects[i]);
                v.effects.erase(v.effects.begin() + std::ptrdiff_t(i));
                if (i < v.anchors.size()) v.anchors.erase(v.anchors.begin() + std::ptrdiff_t(i));
                if (std::none_of(c.effects.begin(), c.effects.end(), [&](const Effect& x) { return x.type == e.type; })) {
                    e.node = 0;
                    e.enabled = false;
                    c.effects.push_back(std::move(e));
                }
            }
    };
    auto check = [&](Clip& c) {
        if (!c.grade.empty() && !validGrade(c.grade)) {
            c.effects = flattenedEffects(s, c);  // (repeated ids made fresh once the project's ids are known)
            c.grade = {};
        }
        takeOut(c);
        if (!c.composite.empty() && !validComposite(c.composite)) c.composite = {};  // (its picture as it comes)
        settle(c.effects, c.grade);
        for (GradeVersion& v : c.gradeVersions) settle(v.effects, v.grade);
    };
    // (The clips of a track's other versions too: they come into play when that version is switched in.)
    for (Track& t : s.videoTracks) {
        for (Clip& c : t.clips) check(c);
        for (TrackVersion& v : t.versions)
            for (Clip& c : v.clips) check(c);
    }
    // A colour group's pre- and post-clip graphs likewise.
    for (ColorGroup& g : s.colorGroups)
        for (const auto& [effects, graph] : {std::pair{&g.pre, &g.preGrade}, std::pair{&g.post, &g.postGrade}}) {
            if (!graph->empty() && !validGrade(*graph)) {
                *effects = flattenedEffects(s, *graph, *effects);
                *graph = {};
            }
            settle(*effects, *graph);
        }
    s.masterVolumeDb = o.value("masterVolumeDb").toDouble(0);
    return s;
}

}  // namespace

std::string captionStyleToJsonString(const CaptionStyle& st) {
    CaptionTrack t;
    t.style = st;
    return QJsonDocument(captionTrackToJson(t).value("style").toObject()).toJson(QJsonDocument::Compact).toStdString();
}

bool captionStyleFromJsonString(const std::string& json, CaptionStyle& out) {
    const QJsonDocument d = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    if (!d.isObject()) return false;
    out = captionTrackFromJson(QJsonObject{{"style", d.object()}}).style;
    return true;
}

std::string clipToJsonString(const Clip& c) {
    return QJsonDocument(clipToJson(c)).toJson(QJsonDocument::Compact).toStdString();
}

std::string captionTrackToJsonString(const CaptionTrack& t) {
    return QJsonDocument(captionTrackToJson(t)).toJson(QJsonDocument::Compact).toStdString();
}

bool captionTrackFromJsonString(const std::string& json, CaptionTrack& out) {
    const QJsonDocument d = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    if (!d.isObject()) return false;
    out = captionTrackFromJson(d.object());
    return true;
}

std::string objectMaskToJsonString(const ObjectMask& m) {
    return QJsonDocument(objectMaskToJson(m)).toJson(QJsonDocument::Compact).toStdString();
}

bool clipFromJsonString(const std::string& json, Clip& out) {
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    if (!doc.isObject()) return false;
    out = clipFromJson(doc.object());
    return true;
}

std::string effectToJsonString(const Effect& e) { return QJsonDocument(effectToJson(e)).toJson(QJsonDocument::Compact).toStdString(); }

std::string gradeGraphToJsonString(const GradeGraph& g) { return QJsonDocument(gradeGraphToJson(g)).toJson(QJsonDocument::Compact).toStdString(); }

bool gradeGraphFromJsonString(const std::string& json, GradeGraph& out) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject() || !doc.object().value("nodes").isArray()) return false;
    out = gradeGraphFromJson(doc.object());
    return true;
}

std::string compositeGraphToJsonString(const CompositeGraph& g) {
    return QJsonDocument(compositeGraphToJson(g)).toJson(QJsonDocument::Compact).toStdString();
}

bool compositeGraphFromJsonString(const std::string& json, CompositeGraph& out) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject() || !doc.object().value("nodes").isArray()) return false;
    out = compositeGraphFromJson(doc.object());
    return true;
}

bool effectFromJsonString(const std::string& json, Effect& out) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return false;
    out = effectFromJson(doc.object());
    return !out.type.empty();
}

// The project as JSON. With `apart`, each track is put there instead, a mark standing for it (trackMark()).
static QJsonObject projectToObject(const Project& p, const std::string& projectPath, const QDir& base, std::vector<const Track*>* apart) {
    QJsonObject root{{"format", "montage-project"},
                     {"version", kProjectFormatVersion},
                     {"level", kProjectLevel},  // (core/ProjectCompat.h: what it may hold)
                     {"name", qs(p.name)},
                     {"activeSequence", double(p.activeSequence)},
                     {"nextId", double(p.nextId)},
                     {"mediaStereo", 2},  // the media's stereo packing is recorded (2: MV-HEVC's too)
                     {"cameraLens", 1},     // depth of field through the scene's camera is the Camera clip's
                     {"chromaSiting", 1}};  // untagged 4:2:2 is read co-sited unless a media item says otherwise
    // Mirrored as the file asks, sound at its times, unless a media item says otherwise; not said of an older project whose
    // media have not been looked at yet (checkStereoMedia), so they are when it is opened.
    if (p.footageChecked) root["footageReading"] = 1;
    QJsonArray toLookAt;
    for (const Id id : p.footageToLookAt)
        if (p.findMedia(id)) toLookAt.append(double(id));
    if (!toLookAt.isEmpty()) root["footageToLookAt"] = toLookAt;
    QJsonArray media;
    for (const auto& m : p.media) {
        QJsonObject o{{"id", double(m.id)},
                      {"kind", kindName(m.kind)},
                      {"name", qs(m.name)},
                      {"path", qs(m.path)},
                      {"duration", m.duration},
                      {"width", m.width},
                      {"height", m.height},
                      {"fps", QJsonArray{m.fps.num, m.fps.den}},
                      {"hasVideo", m.hasVideo},
                      {"hasAudio", m.hasAudio},
                      {"sampleRate", m.sampleRate},
                      {"channels", m.channels},
                      {"videoCodec", qs(m.videoCodec)},
                      {"audioCodec", qs(m.audioCodec)}};
        if (!m.path.empty() && !projectPath.empty()) o["relPath"] = base.relativeFilePath(qs(m.path));
        if (!m.proxyPath.empty()) o["proxy"] = qs(m.proxyPath);
        if (m.fastestFps > 0) o["variableFps"] = QJsonArray{m.slowestFps, m.fastestFps};
        if (m.frameLead != 0) o["frameLead"] = m.frameLead;
        if (m.sequenceId) o["sequence"] = double(m.sequenceId);
        if (!m.bin.empty()) o["bin"] = qs(m.bin);
        if (!m.colorSpace.empty()) o["colorSpace"] = qs(m.colorSpace);
        if (!m.colorOverride.empty()) o["colorOverride"] = qs(m.colorOverride);
        if (!m.sdrExpand.empty()) o["sdrExpand"] = qs(m.sdrExpand);
        if (m.maxCll > 0) o["maxCll"] = m.maxCll;
        if (m.maxFall > 0) o["maxFall"] = m.maxFall;
        if (m.gainMap) o["gainMap"] = true;
        if (m.adaptiveHdr && !m.adaptiveHdr->empty()) o["adaptiveHdr"] = adaptiveHdrToJson(*m.adaptiveHdr);
        if (!m.projection.empty()) o["projection"] = qs(m.projection);
        if (m.ambisonic > 0) o["ambisonic"] = m.ambisonic;
        if (m.ambisonic > 0 && !m.ambisonicNorm.empty()) o["ambisonicNorm"] = qs(m.ambisonicNorm);
        if (!m.stereo.empty()) o["stereo"] = qs(m.stereo);
        if (m.timecode >= 0) o["timecode"] = m.timecode;
        if (m.ltcChannel >= 0) o["ltcChannel"] = m.ltcChannel;
        if (m.ltcTimecode >= 0) o["ltcTimecode"] = m.ltcTimecode;
        if (m.fileTimecode >= 0) o["fileTimecode"] = m.fileTimecode;
        if (!m.audioChannelMode.empty()) o["audioChannelMode"] = qs(m.audioChannelMode);
        if (m.audioStreams.size() > 1) {
            QJsonArray st;
            for (int n : m.audioStreams) st.append(n);
            o["audioStreams"] = st;
        }
        if (m.rating) o["rating"] = m.rating;
        if (m.label) o["label"] = m.label;
        if (!m.keywords.empty()) {
            QJsonArray k;
            for (const auto& w : m.keywords) k.append(qs(w));
            o["keywords"] = k;
        }
        if (!m.metadata.empty()) {
            QJsonObject md;
            for (const auto& [key, v] : m.metadata) md[qs(key)] = qs(v);
            o["metadata"] = md;
        }
        if (!m.shots.empty()) {
            QJsonArray sh;
            for (const ShotDescription& d : m.shots) sh.append(QJsonObject{{"start", d.start}, {"end", d.end}, {"text", qs(d.text)}});
            o["shots"] = sh;
        }
        if (!m.created.empty()) o["created"] = qs(m.created);
        if (!m.fdl.empty()) o["fdl"] = qs(m.fdl);
        if (!m.fdlFraming.empty()) o["fdlFraming"] = qs(m.fdlFraming);
        if (m.subclipOf) {
            o["subclipOf"] = double(m.subclipOf);
            o["subclipIn"] = m.subclipIn;
            o["subclipOut"] = m.subclipOut;
        }
        if (m.board.placed) o["board"] = QJsonArray{m.board.x, m.board.y};
        if (m.transcript && !m.transcript->empty())
            o["transcript"] = QJsonDocument::fromJson(QByteArray::fromStdString(transcriptToJson(*m.transcript))).object();
        if (m.visual && !m.visual->samples.empty())
            o["visual"] = QJsonDocument::fromJson(QByteArray::fromStdString(visualIndexToJson(*m.visual))).object();
        if (m.faces && !m.faces->model.empty())
            o["faces"] = QJsonDocument::fromJson(QByteArray::fromStdString(faceIndexToJson(*m.faces))).object();
        if (m.sounds && !m.sounds->samples.empty())
            o["sounds"] = QJsonDocument::fromJson(QByteArray::fromStdString(visualIndexToJson(*m.sounds))).object();
        if (m.analysis)
            o["analysis"] = QJsonDocument::fromJson(QByteArray::fromStdString(storedAnalysisToJson(*m.analysis))).object();
        media.append(o);
    }
    root["media"] = media;
    if (!p.bins.empty()) {
        QJsonArray bins;
        for (const auto& b : p.bins) bins.append(qs(b));
        root["bins"] = bins;
    }
    if (!p.vocabulary.empty()) {
        QJsonArray words;
        for (const auto& w : p.vocabulary) words.append(qs(w));
        root["vocabulary"] = words;
    }
    if (!p.soundCaptions.empty()) {
        QJsonArray words;
        for (const auto& w : p.soundCaptions) words.append(qs(w));
        root["soundCaptions"] = words;
    }
    if (!p.watchFolders.empty()) {
        QJsonArray folders;
        for (const auto& f : p.watchFolders) folders.append(qs(f));
        root["watchFolders"] = folders;
    }
    if (!p.grainProfiles.empty()) {
        QJsonObject profiles;
        for (const auto& [name, text] : p.grainProfiles) profiles.insert(qs(name), qs(text));
        root["grainProfiles"] = profiles;
    }
    if (!p.consolidatePresets.empty()) {
        QJsonObject presets;
        for (const auto& [name, json] : p.consolidatePresets)
            presets.insert(qs(name), QJsonDocument::fromJson(QByteArray::fromStdString(json)).object());
        root["consolidatePresets"] = presets;
    }
    if (!p.script.text.empty()) {
        QJsonArray lines;
        for (const auto& line : p.script.readings) {
            QJsonArray takes;
            for (const ScriptReading& r : line)
                takes.append(QJsonObject{{"media", double(r.media)}, {"start", r.start}, {"end", r.end}, {"coverage", r.coverage},
                                         {"extra", r.extraWords}, {"score", r.score}});
            lines.append(takes);
        }
        QJsonObject so{{"name", qs(p.script.name)}, {"format", qs(p.script.format)}, {"text", qs(p.script.text)}, {"readings", lines}};
        if (!p.script.revisions.empty()) {
            QJsonArray revisions;
            for (const ScriptRevision& r : p.script.revisions)
                revisions.append(QJsonObject{{"name", qs(r.name)}, {"color", qs(r.color)}, {"date", qs(r.date)}});
            so["revisions"] = revisions;
        }
        if (!p.script.blockRevisions.empty()) {
            QJsonArray blocks;
            for (int r : p.script.blockRevisions) blocks.append(r);
            so["blockRevisions"] = blocks;
        }
        if (!p.script.notes.empty()) {
            QJsonArray notes;
            for (const auto& [line, note] : p.script.notes) notes.append(QJsonObject{{"line", line}, {"text", qs(note)}});
            so["notes"] = notes;
        }
        root["script"] = so;
    }
    if (!p.fillerWords.empty()) {
        QJsonArray words;
        for (const auto& w : p.fillerWords) words.append(qs(w));
        root["fillerWords"] = words;
    }
    if (!p.people.empty()) {
        QJsonArray people;
        for (const Person& person : p.people) people.append(QJsonObject{{"id", person.id}, {"name", qs(person.name)}});
        root["people"] = people;
    }
    if (!p.smartBins.empty()) {
        QJsonArray smart;
        for (const SmartBin& b : p.smartBins) {
            QJsonArray rules;
            for (const SmartRule& r : b.rules) rules.append(QJsonObject{{"field", qs(r.field)}, {"op", qs(r.op)}, {"value", qs(r.value)}});
            smart.append(QJsonObject{{"id", double(b.id)}, {"name", qs(b.name)}, {"all", b.matchAll}, {"rules", rules}});
        }
        root["smartBins"] = smart;
    }
    QJsonArray seqs;
    tSoundBase = projectPath.empty() ? nullptr : &base;
    for (const auto& s : p.sequences) seqs.append(sequenceToJson(s, apart));
    tSoundBase = nullptr;
    root["sequences"] = seqs;
    if (p.mergeBase && !p.mergeBase->empty())
        if (const QJsonDocument d = QJsonDocument::fromJson(QByteArray::fromStdString(*p.mergeBase)); d.isObject()) root["mergeBase"] = d.object();
    if (!p.mergeIds.empty()) {
        QJsonObject ids;
        for (const auto& [from, to] : p.mergeIds) ids[QString::number(from)] = double(to);
        root["mergeIds"] = ids;
    }
    return root;
}

// A large project's tracks made ready on several threads, each as its own text, and put where their marks stand: the
// same text as the whole made at once, a track's lines pushed in to where it stands. Empty when it cannot be done so
// (something in the project reads as a mark).
static QByteArray textByTracks(const Project& p, const std::string& projectPath, const QDir& base, unsigned threads) {
    std::vector<const Track*> tracks;
    const QByteArray whole = QJsonDocument(projectToObject(p, projectPath, base, &tracks)).toJson(QJsonDocument::Indented);
    // Where each stands: in the root's list of sequences, the sequence's list of tracks.
    const QByteArray start = QByteArrayLiteral("\"\\u0001track ");
    const QByteArray pushed = '\n' + QByteArray(16, ' ');
    if (whole.count(start) != qsizetype(tracks.size())) return {};
    std::vector<QByteArray> texts(tracks.size());
    std::atomic<size_t> next{0};
    auto work = [&](const QString& folder) {
        const QDir own(folder);  // (one QDir is not for several threads)
        tSoundBase = projectPath.empty() ? nullptr : &own;
        for (size_t i; (i = next.fetch_add(1)) < tracks.size();) {
            const QByteArray text = QJsonDocument(trackToJson(*tracks[i])).toJson(QJsonDocument::Indented);
            QByteArray& out = texts[i];
            out.reserve(text.size() + text.size() / 2);
            for (qsizetype at = 0; at < text.size();) {
                const qsizetype end = text.indexOf('\n', at);  // (every line ends with one; no text holds one)
                if (at) out += pushed;
                out.append(text.constData() + at, end - at);
                at = end + 1;
            }
        }
        tSoundBase = nullptr;
    };
    const QString folder = base.absolutePath();
    std::vector<std::thread> helpers;
    for (unsigned i = 1; i < threads; ++i) helpers.emplace_back(work, folder);
    work(folder);
    for (std::thread& t : helpers) t.join();
    qsizetype size = whole.size();
    for (const QByteArray& t : texts) size += t.size();
    QByteArray out;
    out.reserve(size);
    qsizetype at = 0;
    for (size_t k = 0; k < tracks.size(); ++k) {
        const qsizetype mark = whole.indexOf(start, at);
        const qsizetype end = whole.indexOf('"', mark + 1);
        size_t n = 0;
        for (qsizetype i = mark + start.size(); i < end && whole[i] >= '0' && whole[i] <= '9'; ++i) n = n * 10 + size_t(whole[i] - '0');
        if (n >= texts.size()) return {};
        out.append(whole.constData() + at, mark - at);
        out += texts[n];
        at = end + 1;
    }
    out.append(whole.constData() + at, whole.size() - at);
    return out;
}

static QByteArray projectText(const Project& p, const std::string& projectPath) {
    const QDir base = projectPath.empty() ? QDir() : QFileInfo(qs(projectPath)).absoluteDir();
    size_t clips = 0;
    for (const Sequence& s : p.sequences)
        for (const auto* list : {&s.videoTracks, &s.audioTracks})
            for (const Track& t : *list) clips += t.clips.size();
    if (clips >= kClipsForThreads)
        if (QByteArray text = textByTracks(p, projectPath, base, std::clamp(std::thread::hardware_concurrency(), 2u, 5u) - 1); !text.isEmpty())
            return text;
    return QJsonDocument(projectToObject(p, projectPath, base, nullptr)).toJson(QJsonDocument::Indented);
}

std::string projectToJson(const Project& p, const std::string& projectPath) { return projectText(p, projectPath).toStdString(); }

// Untagged 4:2:2 was read co-sited for some days before projects began to say so (their chromaSiting mark). A project
// saved in those days showed it co-sited, and must not be taken for an older one whose footage was centred. Nothing
// in a project says when it was saved, so it is known only by what no earlier build wrote: a track's group, colour,
// pin or sampler, a sequence's track groups or downmix levels, an ad-break marker.
static bool savedReadingCoSited(const QJsonObject& root) {
    for (const auto& sv : root.value("sequences").toArray()) {
        const QJsonObject s = sv.toObject();
        for (const char* key : {"trackGroups", "groupsSuspended", "downmixCentreDb", "downmixSurroundDb", "preferredDownmix", "mixingLevel", "roomType"})
            if (s.contains(QLatin1String(key))) return true;
        for (const auto& m : s.value("markers").toArray())
            if (m.toObject().contains(QLatin1String("ad_break"))) return true;
        for (const char* kind : {"video", "audio"})
            for (const auto& tv : s.value(QLatin1String(kind)).toArray()) {
                const QJsonObject t = tv.toObject();
                for (const char* key : {"pinned", "group", "color", "colorClips", "sampler"})
                    if (t.contains(QLatin1String(key))) return true;
            }
    }
    return false;
}

bool projectFromJson(const std::string& json, Project& out, std::string* error, const std::string& projectPath, NewerProject newer) {
    QJsonParseError perr;
    QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json), &perr);
    if (doc.isNull() || !doc.isObject()) {
        if (error) *error = "Invalid project file: " + perr.errorString().toStdString();
        return false;
    }
    QJsonObject root = doc.object();
    if (root.value("format").toString() != "montage-project") {
        if (error) *error = "Not a Montage project";
        return false;
    }
    // (A newer Montage's project is read only for a caller that tells the person what is left out: core/ProjectCompat.h.
    // saveProject will not write over it.)
    if (newer == NewerProject::Refuse && projectLevelIsNewer(root.value("version").toInt(), root.value("level").toInt())) {
        if (error) *error = kNewerProjectError;
        return false;
    }
    QDir base = projectPath.empty() ? QDir() : QFileInfo(qs(projectPath)).absoluteDir();
    Project p;
    p.name = ss(root.value("name"));
    p.activeSequence = Id(i64(root.value("activeSequence")));
    p.nextId = Id(i64(root.value("nextId"), 1));
    p.stereoChecked = root.value("mediaStereo").toInt() >= 2;
    // (saved before untagged 4:2:2 was read co-sited: before the camera-lens marker, which came after that, and
    // holding nothing that only a build reading it co-sited wrote)
    p.chromaChecked = root.value("chromaSiting").toInt() >= 1 || root.value("cameraLens").toInt() >= 1 || savedReadingCoSited(root);
    const bool footageRead = root.value("footageReading").toInt() >= 1;
    if (root.value("mergeBase").isObject())
        p.mergeBase = std::make_shared<const std::string>(QJsonDocument(root.value("mergeBase").toObject()).toJson(QJsonDocument::Compact).toStdString());
    const QJsonObject mergeIds = root.value("mergeIds").toObject();
    for (auto it = mergeIds.begin(); it != mergeIds.end(); ++it)
        if (const Id from = it.key().toULongLong(), to = Id(i64(it.value())); from && to) p.mergeIds[from] = to;
    for (const auto& mv : root.value("media").toArray()) {
        QJsonObject o = mv.toObject();
        MediaItem m;
        m.id = Id(i64(o.value("id")));
        m.kind = kindFrom(o.value("kind").toString());
        m.name = ss(o.value("name"));
        m.path = ss(o.value("path"));
        // Relink: prefer the relative path if the absolute one is gone.
        // (An interpretation, core/Interpretation.h, rides after the file name.)
        if (!m.path.empty() && !QFileInfo::exists(qs(uninterpretedPath(m.path))) && o.contains("relPath") && !projectPath.empty()) {
            const std::string rel = base.absoluteFilePath(o.value("relPath").toString()).toStdString();
            if (QFileInfo::exists(qs(uninterpretedPath(rel))))
                m.path = interpretedPath(QDir::cleanPath(qs(uninterpretedPath(rel))).toStdString(), interpretationOf(m));
        }
        m.proxyPath = ss(o.value("proxy"));
        if (o.contains("transcript")) {
            Transcript t;
            if (transcriptFromJson(QJsonDocument(o.value("transcript").toObject()).toJson(QJsonDocument::Compact).toStdString(), t))
                m.transcript = std::make_shared<const Transcript>(std::move(t));
        }
        if (o.contains("visual")) {
            VisualIndex v;
            if (visualIndexFromJson(QJsonDocument(o.value("visual").toObject()).toJson(QJsonDocument::Compact).toStdString(), v))
                m.visual = std::make_shared<const VisualIndex>(std::move(v));
        }
        if (o.contains("sounds")) {
            VisualIndex v;
            if (visualIndexFromJson(QJsonDocument(o.value("sounds").toObject()).toJson(QJsonDocument::Compact).toStdString(), v))
                m.sounds = std::make_shared<const VisualIndex>(std::move(v));
        }
        if (o.contains("faces")) {
            FaceIndex f;
            if (faceIndexFromJson(QJsonDocument(o.value("faces").toObject()).toJson(QJsonDocument::Compact).toStdString(), f))
                m.faces = std::make_shared<const FaceIndex>(std::move(f));
        }
        if (o.contains("analysis")) {
            StoredAnalysis a;
            if (storedAnalysisFromJson(QJsonDocument(o.value("analysis").toObject()).toJson(QJsonDocument::Compact).toStdString(), a))
                m.analysis = std::make_shared<const StoredAnalysis>(std::move(a));
        }
        m.duration = o.value("duration").toDouble();
        m.width = o.value("width").toInt();
        m.height = o.value("height").toInt();
        QJsonArray fps = o.value("fps").toArray();
        if (fps.size() == 2) m.fps = Rational{fps.at(0).toInt(), fps.at(1).toInt(1)};
        if (const QJsonArray v = o.value("variableFps").toArray(); v.size() == 2) {
            m.slowestFps = std::max(0.0, v.at(0).toDouble());
            m.fastestFps = std::max(m.slowestFps, v.at(1).toDouble());
        }
        m.frameLead = std::clamp(o.value("frameLead").toDouble(), -1.0, 1.0);
        m.hasVideo = o.value("hasVideo").toBool();
        m.hasAudio = o.value("hasAudio").toBool();
        m.sampleRate = o.value("sampleRate").toInt();
        m.channels = o.value("channels").toInt();
        m.videoCodec = ss(o.value("videoCodec"));
        m.audioCodec = ss(o.value("audioCodec"));
        m.sequenceId = Id(i64(o.value("sequence")));
        m.bin = ss(o.value("bin"));
        m.colorSpace = ss(o.value("colorSpace"));
        m.colorOverride = ss(o.value("colorOverride"));
        m.sdrExpand = ss(o.value("sdrExpand"));
        m.maxCll = std::max(0.0, o.value("maxCll").toDouble());
        m.maxFall = std::max(0.0, o.value("maxFall").toDouble());
        m.gainMap = o.value("gainMap").toBool();
        if (auto scenes = adaptiveHdrFromJson(o.value("adaptiveHdr").toArray()); !scenes.empty())
            m.adaptiveHdr = std::make_shared<const std::vector<AdaptiveHdrScene>>(std::move(scenes));
        m.projection = ss(o.value("projection"));
        m.ambisonic = std::clamp(o.value("ambisonic").toInt(0), 0, 7);
        if (const std::string norm = ss(o.value("ambisonicNorm")); m.ambisonic > 0 && (norm == "fuma" || norm == "n3d")) {
            m.ambisonicNorm = norm;
            if (norm == "fuma") m.ambisonic = std::min(m.ambisonic, 3);  // (Furse-Malham goes to third order)
        }
        m.stereo = ss(o.value("stereo"));
        m.timecode = o.value("timecode").toDouble(-1);
        m.ltcChannel = o.value("ltcChannel").toInt(-1);
        m.ltcTimecode = o.value("ltcTimecode").toDouble(-1);
        m.fileTimecode = o.value("fileTimecode").toDouble(-1);
        for (const auto& v : o.value("audioStreams").toArray()) m.audioStreams.push_back(std::max(1, v.toInt(1)));
        m.audioChannelMode = ss(o.value("audioChannelMode"));
        m.rating = std::clamp(o.value("rating").toInt(0), -1, 5);
        m.label = o.value("label").toInt(0);
        for (const auto& k : o.value("keywords").toArray()) m.keywords.push_back(ss(k));
        const QJsonObject md = o.value("metadata").toObject();
        for (auto it = md.begin(); it != md.end(); ++it) m.metadata[it.key().toStdString()] = ss(it.value());
        for (const auto& v : o.value("shots").toArray()) {
            const QJsonObject d = v.toObject();
            m.shots.push_back({d.value("start").toDouble(), d.value("end").toDouble(), ss(d.value("text"))});
        }
        m.created = ss(o.value("created"));
        m.fdl = ss(o.value("fdl"));
        m.fdlFraming = ss(o.value("fdlFraming"));
        m.subclipOf = Id(i64(o.value("subclipOf")));
        m.subclipIn = o.value("subclipIn").toDouble();
        m.subclipOut = o.value("subclipOut").toDouble();
        if (const QJsonArray b = o.value("board").toArray(); b.size() == 2) m.board = {b[0].toDouble(), b[1].toDouble(), true};
        p.media.push_back(m);
    }
    for (const auto& b : root.value("bins").toArray()) p.bins.push_back(ss(b));
    for (const auto& pv : root.value("people").toArray()) p.people.push_back({pv.toObject().value("id").toInt(), ss(pv.toObject().value("name"))});
    for (const auto& w : root.value("vocabulary").toArray())
        if (!w.toString().trimmed().isEmpty()) p.vocabulary.push_back(ss(w));
    for (const auto& w : root.value("soundCaptions").toArray())
        if (!w.toString().trimmed().isEmpty()) p.soundCaptions.push_back(ss(w));
    for (const auto& f : root.value("watchFolders").toArray())
        if (!f.toString().isEmpty()) p.watchFolders.push_back(ss(f));
    {
        const QJsonObject profiles = root.value("grainProfiles").toObject();
        for (auto it = profiles.begin(); it != profiles.end(); ++it)
            if (!it.key().trimmed().isEmpty() && !it.value().toString().isEmpty()) p.grainProfiles[it.key().toStdString()] = ss(it.value());
    }
    {
        // (projects before Phase 18 have none)
        const QJsonObject presets = root.value("consolidatePresets").toObject();
        for (auto it = presets.begin(); it != presets.end(); ++it)
            if (!it.key().trimmed().isEmpty() && it.value().isObject())
                p.consolidatePresets[it.key().toStdString()] = QJsonDocument(it.value().toObject()).toJson(QJsonDocument::Compact).toStdString();
    }
    for (const auto& w : root.value("fillerWords").toArray())
        if (!w.toString().trimmed().isEmpty()) p.fillerWords.push_back(ss(w));
    if (const QJsonObject so = root.value("script").toObject(); !so.isEmpty()) {
        p.script.name = ss(so.value("name"));
        p.script.format = ss(so.value("format"));
        p.script.text = ss(so.value("text"));
        for (const auto& lv : so.value("readings").toArray()) {
            std::vector<ScriptReading> line;
            for (const auto& tv : lv.toArray()) {
                const QJsonObject t = tv.toObject();
                ScriptReading r;
                r.media = Id(i64(t.value("media")));
                r.start = t.value("start").toDouble(), r.end = t.value("end").toDouble();
                r.coverage = t.value("coverage").toDouble(), r.extraWords = t.value("extra").toInt();
                r.score = t.value("score").toDouble();
                if (r.media) line.push_back(r);
            }
            p.script.readings.push_back(std::move(line));
        }
        for (const auto& rv : so.value("revisions").toArray()) {
            const QJsonObject r = rv.toObject();
            p.script.revisions.push_back({ss(r.value("name")), ss(r.value("color")), ss(r.value("date"))});
        }
        for (const auto& bv : so.value("blockRevisions").toArray())
            p.script.blockRevisions.push_back(std::clamp(bv.toInt(-1), -1, int(p.script.revisions.size()) - 1));
        for (const auto& nv : so.value("notes").toArray()) {
            const QJsonObject n = nv.toObject();
            if (n.value("line").toInt(-1) >= 0 && !ss(n.value("text")).empty()) p.script.notes[n.value("line").toInt()] = ss(n.value("text"));
        }
    }
    for (const auto& bv : root.value("smartBins").toArray()) {
        const QJsonObject o = bv.toObject();
        SmartBin b;
        b.id = Id(i64(o.value("id")));
        b.name = ss(o.value("name"));
        b.matchAll = o.value("all").toBool(true);
        for (const auto& rv : o.value("rules").toArray()) {
            const QJsonObject r = rv.toObject();
            b.rules.push_back({ss(r.value("field")), ss(r.value("op")), ss(r.value("value"))});
        }
        p.smartBins.push_back(std::move(b));
    }
    tSoundBase = projectPath.empty() ? nullptr : &base;
    for (const auto& sv : root.value("sequences").toArray()) p.sequences.push_back(sequenceFromJson(sv.toObject()));
    tSoundBase = nullptr;
    for (const QJsonValue& v : root.value("footageToLookAt").toArray())
        if (const Id id = Id(i64(v)); p.findMedia(id)) p.footageToLookAt.insert(id);
    // (with no media there is nothing to look at)
    p.footageChecked = footageRead || std::none_of(p.media.begin(), p.media.end(), [](const MediaItem& m) { return m.kind != MediaKind::Sequence && !m.path.empty(); });
    // (saved before a sequence took its first clip's colour space, or said whether its own had been chosen)
    if (!footageRead)
        for (Sequence& s : p.sequences) s.colorSpaceChosen = true;
    if (p.sequences.empty()) {
        if (error) *error = "Project has no sequences";
        return false;
    }
    if (!p.findSequence(p.activeSequence)) p.activeSequence = p.sequences.front().id;
    // Guarantee nextId is above every id in the file.
    Id maxId = 0;
    auto bump = [&](Id id) { maxId = std::max(maxId, id); };
    auto bumpClip = [&](const Clip& c) {
        bump(c.id);
        bump(c.linkGroup);
        bump(c.motion.id);
        bump(c.audio.id);
        bump(c.generator.id);
        bump(c.timing.id);
        for (const auto& e : c.effects) bump(e.id);
        for (const GradeVersion& v : c.gradeVersions)
            for (const auto& e : v.effects) bump(e.id);
        for (const auto& [target, e] : c.trims) bump(e.id);
        for (const CompositeNode& n : c.composite.nodes) {
            bump(n.id);
            bump(n.generator.id);
            for (const auto& e : n.effects) bump(e.id);
        }
    };
    for (const auto& m : p.media) bump(m.id);
    for (const auto& b : p.smartBins) bump(b.id);
    for (const auto& s : p.sequences) {
        bump(s.id);
        for (const auto* list : {&s.videoTracks, &s.audioTracks})
            for (const auto& t : *list) {
                bump(t.id);
                for (const auto& c : t.clips) bumpClip(c);
                for (const auto& tr : t.transitions) {
                    bump(tr.id);
                    bump(tr.params.id);
                }
                for (const auto& e : t.effects) bump(e.id);
                for (const auto& l : t.lanes) bump(l.id);
                for (const auto& v : t.versions) {
                    for (const auto& c : v.clips) bumpClip(c);  // (hidden in a version not shown: their ids count too)
                    for (const auto& tr : v.transitions) {
                        bump(tr.id);
                        bump(tr.params.id);
                    }
                }
            }
        for (const auto& b : s.buses) {
            bump(b.id);
            for (const auto& e : b.effects) bump(e.id);
        }
        for (const auto& e : s.masterEffects) bump(e.id);
        for (const auto& ct : s.captionTracks) bump(ct.id);
        for (const auto& q : s.adrCues) bump(q.id);
        for (const auto& g : s.colorGroups) {
            bump(g.id);
            bump(g.postId);
            for (const auto& e : g.pre) bump(e.id);
            for (const auto& e : g.post) bump(e.id);
        }
        for (const auto& n : s.sharedNodes) {
            bump(n.id);
            for (const auto& e : n.effects) bump(e.id);
        }
    }
    p.nextId = std::max(p.nextId, maxId + 1);
    // The same left in a shared node: onto each clip showing it, on where one of its nodes showing it takes part (off
    // when only a stored grade version shows it, and then only if the clip has none of that kind).
    for (Sequence& s : p.sequences)
        for (SharedNode& n : s.sharedNodes) {
            std::vector<Effect> before;
            for (auto it = n.effects.begin(); it != n.effects.end();)
                if (alwaysRanBeforeGrade(it->type)) before.push_back(std::move(*it)), it = n.effects.erase(it);
                else ++it;
            if (before.empty()) continue;
            auto shows = [&](const GradeGraph& g) {
                return std::any_of(g.nodes.begin(), g.nodes.end(), [&](const GradeNode& x) { return x.shared == n.id; });
            };
            for (Track& t : s.videoTracks)
                for (Clip& c : t.clips) {
                    const bool now = shows(c.grade);
                    if (!now && std::none_of(c.gradeVersions.begin(), c.gradeVersions.end(), [&](const GradeVersion& v) { return shows(v.grade); }))
                        continue;
                    bool live = false;
                    for (const GradeNode& g : c.grade.nodes) live = live || (g.shared == n.id && liveGradeNode(c.grade, g.key));
                    for (const Effect& e : before) {
                        if (!now && std::any_of(c.effects.begin(), c.effects.end(), [&](const Effect& x) { return x.type == e.type; })) continue;
                        Effect x = e;
                        x.id = p.newId();
                        x.node = 0;
                        x.enabled = x.enabled && live;
                        c.effects.push_back(std::move(x));
                    }
                }
        }
    // An effect id repeated in a clip (a graph flattened above, or saved so) given a fresh one.
    for (Sequence& s : p.sequences)
        for (Track& t : s.videoTracks) {
            for (Clip& c : t.clips) separateEffectIds(p, s, c);
            for (TrackVersion& v : t.versions)
                for (Clip& c : v.clips) separateEffectIds(p, s, c);
        }
    for (Sequence& s : p.sequences)
        for (ColorGroup& g : s.colorGroups) {
            separateEffectIds(p, s, g.pre);
            separateEffectIds(p, s, g.post);
        }
    // A compositing node shared between clips (saved so) given a fresh owner id.
    for (Sequence& s : p.sequences) separateCompositeIds(p, s);
    // (A card's own depth of field in a project saved before the Camera clip had a lens stays the card's: it is
    // still drawn by the card's lens while the camera's is off, its keyframes and all, so the project looks as it
    // did. Read into the camera, it blurred every card and model seen through that camera.)
    out = std::move(p);
    return true;
}

bool saveProject(const Project& p, const std::string& path, std::string* error, const std::function<bool()>& replace) {
    // A newer Montage's project is not replaced: what this build does not know of it would be lost.
    if (projectFileIsNewer(path)) {
        if (error) *error = "This project was saved by a newer version of Montage: save it under another name";
        return false;
    }
    QSaveFile f(qs(path));
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = f.errorString().toStdString();
        return false;
    }
    const QByteArray json = projectText(p, path);
    work::add(work::Kind::BytesWritten, int64_t(json.size()));
    // (the last of it is still held back: written before the file's place is taken, so a disk that fills there tells)
    if (f.write(json) != json.size() || !f.flush()) {
        if (error) *error = f.errorString().toStdString();
        f.cancelWriting();
        return false;
    }
    if (replace && !replace()) {
        f.cancelWriting();
        return false;
    }
    if (!f.commit()) {
        if (error) *error = f.errorString().toStdString();
        return false;
    }
    return true;
}

bool loadProject(const std::string& path, Project& out, std::string* error, NewerProject newer) {
    QFile f(qs(path));
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = f.errorString().toStdString();
        return false;
    }
    QByteArray data = f.readAll();
    return projectFromJson(data.toStdString(), out, error, path, newer);
}

}  // namespace montage
