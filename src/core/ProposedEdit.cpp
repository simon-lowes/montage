#include "ProposedEdit.h"

#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <mutex>

#include "Captions.h"
#include "EditOps.h"
#include "History.h"
#include "ProjectIO.h"
#include "render/ClipAnalysis.h"

namespace montage::proposal {

namespace {

// A moment's media file as the fingerprint names it: its path (cleaned), or its name when it has none.
QString mediaKey(const Project& p, Id id) {
    const MediaItem* m = p.findMedia(id);
    if (!m) return QStringLiteral("#%1").arg(qulonglong(id));
    if (!m->path.empty()) return QDir::cleanPath(QString::fromStdString(m->path));
    return QString::fromStdString(m->name);
}

qint64 ms(double seconds) { return qint64(std::llround(seconds * 1000.0)); }
// How far into its media a moment may lie, in seconds: about 115 days.
constexpr double kFarthestMomentSeconds = 1e7;
// The most keys a moment's subject path may have (each becomes a framing key, placed one by one): ten a second for
// over three minutes.
constexpr size_t kMostSubjectKeys = 2000;
// The most fingerprints the dismissed store keeps (the newest; each is a line of about 150 bytes in the settings).
constexpr size_t kMostDismissed = 2000;

// The source range of a moment in frames of `s`, as placeMedia takes it.
FrameTime momentFrames(const Moment& m, const Sequence& s) { return FrameTime(proposal::momentFrames(m, s.fpsValue())); }

// The plan's shape for `s`: whether it asks for one, and the frame size it gives (the sequence's shorter side kept).
bool reshaped(const Sequence& s, const EditPlan& plan, int& width, int& height) {
    if (plan.shapeW <= 0 || plan.shapeH <= 0) return false;
    reframeSize(s, plan.shapeW, plan.shapeH, width, height);
    return true;
}

// The plan's cut placed into `s` (cleared first): each moment's picture and its own sound, linked, one after another
// on the first video and audio tracks; the title on the track above, the music on the audio track below; in the
// plan's shape, each picture filling the frame round its subject; captions from what is said.
std::string build(Project& p, Sequence& s, const EditPlan& plan) {
    // (its whole cut is replaced, so a locked track refuses it)
    for (auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list)
            if (t.locked) return "A track of " + s.name + " is locked";
    for (auto* list : {&s.videoTracks, &s.audioTracks})
        for (Track& t : *list) {
            t.clips.clear();
            t.transitions.clear();
        }
    if (s.videoTracks.empty()) edit::addTrack(p, s, TrackKind::Video);
    if (s.audioTracks.empty()) edit::addTrack(p, s, TrackKind::Audio);
    int width = 0, height = 0;
    const bool shaped = reshaped(s, plan, width, height);
    if (shaped) {
        s.width = width;
        s.height = height;
        for (MediaItem& m : p.media)
            if (m.kind == MediaKind::Sequence && m.sequenceId == s.id) m.width = width, m.height = height;
    }
    const TrackRef v{TrackKind::Video, 0}, a{TrackKind::Audio, 0};
    const double fps = s.fpsValue();
    FrameTime at = 0;
    for (const Moment& m : plan.moments) {
        const MediaItem* mi = p.findMedia(m.media);
        const double in = m.in * fps;
        const double out = m.out * fps;
        const edit::Result r = edit::placeMedia(p, s, m.media, at, in, out, v, a, false, mi->hasVideo || mi->kind == MediaKind::Image, mi->hasAudio);
        if (!r.ok || r.created.empty()) return r.error.empty() ? std::string("A moment could not be placed (its track is locked)") : r.error;
        if (shaped)
            for (Clip& c : s.videoTracks[0].clips)
                if (std::find(r.created.begin(), r.created.end(), c.id) != r.created.end()) {
                    std::vector<ReframeKey> path;
                    for (const Framing& f : m.subject)
                        path.push_back({std::max<FrameTime>(0, FrameTime(std::llround((f.t - m.in) * fps))), f.x, f.y});
                    if (path.empty()) path.push_back({});
                    applyReframe(p, s, c, path);
                }
        // The next moment starts where this one's clip ends, as placed (so it never overlaps it, nor leaves a gap).
        FrameTime placed = 0;
        for (const Track* t : {&s.videoTracks[0], &s.audioTracks[0]})
            for (const Clip& c : t->clips)
                if (c.id == r.created.front()) placed = c.duration;
        at += placed > 0 ? placed : momentFrames(m, s);
    }
    if (!plan.polish.title.empty()) {
        if (s.videoTracks.size() < 2) edit::addTrack(p, s, TrackKind::Video);
        Clip c = makeGeneratorClip(p, "title", std::clamp<FrameTime>(FrameTime(std::llround(plan.polish.titleSeconds * fps)), 1, at));
        c.generator.strings["text"] = plan.polish.title;
        c.start = 0;
        const edit::Result r = edit::overwrite(p, s, {TrackKind::Video, 1}, c);
        if (!r.ok) return r.error;
    }
    if (plan.polish.music) {
        if (s.audioTracks.size() < 2) edit::addTrack(p, s, TrackKind::Audio);
        const edit::Result r = edit::placeMedia(p, s, plan.polish.music, 0, 0, double(at), v, {TrackKind::Audio, 1}, false, false, true);
        if (!r.ok) return r.error;
    }
    if (const CaptionLook* look = plan.polish.captions.empty() ? nullptr : findCaptionLook(plan.polish.captions)) {
        const bool tall = s.height > s.width;
        CaptionRules rules;
        rules.lineChars = tall ? 22 : 32;
        rules.maxLines = 2;
        rules.maxSeconds = 3.5;
        CaptionTrack track;
        track.id = p.newId();
        track.name = "Captions";
        for (const Moment& m : plan.moments)
            if (const MediaItem* mi = p.findMedia(m.media); mi && mi->transcript && !mi->transcript->language.empty()) {
                track.language = mi->transcript->language;
                break;
            }
        track.style = look->style;
        if (tall) track.style.position = std::min(track.style.position, 0.75);  // clear of a phone app's buttons
        track.captions = captionsFromTranscripts(p, s, rules);
        if (!track.captions.empty()) s.captionTracks.push_back(std::move(track));
    }
    return {};
}

// The sequence `target` as a new version would start: its settings, tracks, buses and effects, nothing of its cut.
Sequence emptied(const Sequence& target) {
    Sequence s = target;
    for (auto* list : {&s.videoTracks, &s.audioTracks})
        for (Track& t : *list) {
            t.clips.clear();
            t.transitions.clear();
            t.lanes.clear();
            t.versions.clear();
            t.version = 0;
            t.sampler.passes.clear();
            t.locked = false;
            for (Param* lane : {&t.volumeAuto, &t.panAuto, &t.volumeTrim, &t.surroundXAuto, &t.surroundYAuto, &t.surroundZAuto, &t.muteAuto})
                lane->keys.clear();
        }
    for (CaptionTrack& c : s.captionTracks) c.captions.clear();
    s.markers.clear();
    s.adrCues.clear();
    s.vfxShots.clear();
    s.hdr10Plus.clear();
    s.adaptiveHdr.clear();
    s.hdrMaxCll = s.hdrMaxFall = 0;
    s.inPoint = s.outPoint = -1;
    s.playhead = 0;
    return s;
}

// "<name> v2", "v3"... the first not taken (an earlier version's own number left off its name first).
std::string versionName(const Project& p, const std::string& name) {
    std::string base = name;
    if (const size_t sp = base.rfind(" v"); sp != std::string::npos && sp + 2 < base.size() &&
                                             std::all_of(base.begin() + long(sp) + 2, base.end(), [](char c) { return c >= '0' && c <= '9'; }))
        base = base.substr(0, sp);
    for (int n = 2;; ++n) {
        const std::string candidate = base + " v" + std::to_string(n);
        if (std::none_of(p.sequences.begin(), p.sequences.end(), [&](const Sequence& s) { return s.name == candidate; })) return candidate;
    }
}

// A new version of `target` holding the plan's cut; its id, or 0 with `error`.
Id newVersion(Project& p, Id target, const EditPlan& plan, std::string* error) {
    Sequence s = plan.polished ? plan.polished->cut : emptied(*p.findSequence(target));
    const std::string name = versionName(p, s.name);
    // In under a temporary id, then copied with new ids for its tracks, buses and effects.
    s.id = p.newId();
    const Id temp = s.id;
    p.sequences.push_back(std::move(s));
    const Id made = edit::duplicateSequence(p, temp, name);
    std::erase_if(p.sequences, [&](const Sequence& q) { return q.id == temp; });
    Sequence* out = p.findSequence(made);
    if (!out) return 0;
    if (plan.polished) return made;  // (the cut as the plan holds it)
    if (const std::string why = build(p, *out, plan); !why.empty()) {
        if (error) *error = why;
        return 0;
    }
    return made;
}

// Sequence `target` replaced by the polished cut, given ids of its own as a copy would be, its id and name kept.
void replaceWithPolished(Project& p, Id target, const PolishedCut& pc) {
    Sequence s = pc.cut;
    s.id = p.newId();
    const Id temp = s.id;
    p.sequences.push_back(std::move(s));
    const Id made = edit::duplicateSequence(p, temp);
    std::erase_if(p.sequences, [&](const Sequence& q) { return q.id == temp; });
    Sequence fresh = *p.findSequence(made);
    std::erase_if(p.sequences, [&](const Sequence& q) { return q.id == made; });
    std::erase_if(p.media, [&](const MediaItem& m) { return m.kind == MediaKind::Sequence && m.sequenceId == made; });
    Sequence* t = p.findSequence(target);
    fresh.id = t->id;
    fresh.name = t->name;
    *t = std::move(fresh);
}

const char* const kStoreKey = "proposals/dismissed";

QSettings store() {
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope, QStringLiteral("Montage"), QStringLiteral("Montage"));
}

// The store as read: parsed again only when its text in the settings changed (the idea generator reads it for every
// new idea, from its own thread), and at most kMostDismissed entries.
std::vector<Dismissed> readStore() {
    const QStringList lines = store().value(QString::fromLatin1(kStoreKey)).toStringList();
    static std::mutex mutex;
    static auto* lastLines = new QStringList;            // (kept for the session)
    static auto* last = new std::vector<Dismissed>;
    std::lock_guard lock(mutex);
    if (lines == *lastLines) return *last;
    std::vector<Dismissed> out;
    for (const QString& line : lines) {
        if (out.size() >= kMostDismissed) break;
        const QJsonObject o = QJsonDocument::fromJson(line.toUtf8()).object();
        Dismissed d;
        d.fingerprint = o.value(QStringLiteral("fingerprint")).toString().toStdString();
        if (d.fingerprint.empty()) continue;
        d.title = o.value(QStringLiteral("title")).toString().toStdString();
        d.when = QDateTime::fromString(o.value(QStringLiteral("when")).toString(), Qt::ISODate);
        out.push_back(std::move(d));
    }
    *lastLines = lines;
    *last = out;
    return out;
}

// Newest first; past kMostDismissed the oldest are let go.
void writeStore(const std::vector<Dismissed>& list) {
    QStringList lines;
    for (const Dismissed& d : list) {
        if (size_t(lines.size()) >= kMostDismissed) break;
        lines << QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("fingerprint"), QString::fromStdString(d.fingerprint)},
                                                             {QStringLiteral("title"), QString::fromStdString(d.title)},
                                                             {QStringLiteral("when"), d.when.toUTC().toString(Qt::ISODate)}})
                                       .toJson(QJsonDocument::Compact));
    }
    QSettings s = store();
    if (lines.isEmpty()) s.remove(QString::fromLatin1(kStoreKey));
    else s.setValue(QString::fromLatin1(kStoreKey), lines);
}

// An id given as a JSON number: 0 unless it is whole and from 1 to 2^53 (a double past that, negative or not whole
// has no id's value, and turning it into one is undefined).
Id idOfNumber(double d) { return d >= 1 && d <= 9007199254740992.0 && d == std::floor(d) ? Id(d) : 0; }

// A media item named by a tool or script: its id, a file's path, or an item's name.
const MediaItem* mediaNamed(const Project& p, const QJsonValue& v) {
    if (v.isDouble()) return p.findMedia(idOfNumber(v.toDouble()));
    const QString text = v.toString();
    if (text.isEmpty()) return nullptr;
    const QString clean = QDir::cleanPath(text);
    for (const MediaItem& m : p.media)
        if (!m.path.empty() && QDir::cleanPath(QString::fromStdString(m.path)) == clean) return &m;
    for (const MediaItem& m : p.media)
        if (QString::fromStdString(m.name) == text) return &m;
    return nullptr;
}

// Seconds, or timecode at the sequence's rate; false when it is neither.
bool secondsFrom(const QJsonValue& v, const Sequence& s, double& out) {
    if (v.isDouble()) {
        out = v.toDouble();
        return std::isfinite(out);
    }
    FrameTime f = 0;
    if (v.isString() && parseTimecode(v.toString().toStdString(), s.fps, f)) {
        out = double(f) / s.fpsValue();
        return true;
    }
    return false;
}

}  // namespace

int64_t momentFrames(const Moment& m, double fps) {
    // Each product rounded to a double on its own, as placeMedia is given them: `m.out * fps - m.in * fps` may be fused
    // into a multiply-add (Apple clang does on Arm, within an expression; GCC's default contracts across statements
    // too), which rounds a length of half a frame (2.5 seconds at 25 fps) the other way. A volatile store cannot be
    // fused.
    const volatile double in = m.in * fps;
    const volatile double out = m.out * fps;
    return std::max<int64_t>(1, std::llround(out - in));
}

std::string fingerprint(const Project& p, const EditPlan& plan) {
    QByteArray text = "montage-plan 1\n";
    for (const Moment& m : plan.moments)
        text += (mediaKey(p, m.media) + QStringLiteral("\t%1\t%2\n").arg(ms(m.in)).arg(ms(m.out))).toUtf8();
    return "sha256:" + QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex().toStdString();
}

Id targetOf(const Project& p, const EditPlan& plan) {
    const Id id = plan.sequence ? plan.sequence : p.activeSequence;
    return p.findSequence(id) ? id : 0;
}

std::string check(const Project& p, const EditPlan& plan) {
    const Id target = targetOf(p, plan);
    if (!target) return "The plan's sequence is not in the project";
    if (plan.moments.empty()) return "The plan has no moments";
    const Sequence& s = *p.findSequence(target);
    if (plan.polished) {
        if (plan.polished->from != stateOf(s)) return "The cut has changed since this plan was made";
        if (momentsOf(p, plan.polished->cut) != plan.moments) return "The plan's moments are not the ones its cut plays";
    }
    for (size_t i = 0; i < plan.moments.size(); ++i) {
        const Moment& m = plan.moments[i];
        const std::string which = "Moment " + std::to_string(i + 1);
        const MediaItem* mi = p.findMedia(m.media);
        if (!mi) return which + ": the project has no such media";
        if (mi->kind == MediaKind::Sequence) return which + ": a sequence is not a source moment";
        if (!mi->hasVideo && !mi->hasAudio && mi->kind != MediaKind::Image) return which + ": the media has neither picture nor sound";
        if (!std::isfinite(m.in) || !std::isfinite(m.out) || m.in < 0 || m.out <= m.in) return which + ": its out is not after its in";
        if (mi->duration > 0 && m.out > mi->duration + 1.0 / std::max(1.0, s.fpsValue()) + 1e-6)
            return which + ": its out is past the end of the media";
        if (momentFrames(m, s) < 1) return which + ": it is shorter than a frame";
    }
    if (!plan.polish.title.empty() && !(plan.polish.titleSeconds > 0)) return "The title's length is not positive";
    if (plan.polish.music) {
        const MediaItem* mi = p.findMedia(plan.polish.music);
        if (!mi || !mi->hasAudio || mi->kind == MediaKind::Sequence) return "The music is not a sound in the project";
    }
    if (!plan.polish.captions.empty() && !findCaptionLook(plan.polish.captions)) return "No caption look called \"" + plan.polish.captions + "\"";
    if ((plan.shapeW != 0 || plan.shapeH != 0) && (plan.shapeW < 1 || plan.shapeH < 1 || plan.shapeW > 100 || plan.shapeH > 100))
        return "The shape is not a width and height from 1 to 100";
    // (the sequence keeps its shorter side, so "100:1" would make it a hundred times as long the other way)
    if (plan.shapeW > 4 * plan.shapeH || plan.shapeH > 4 * plan.shapeW)
        return "The shape is at most four times as wide as it is tall, or as tall as it is wide";
    for (size_t i = 0; i < plan.moments.size(); ++i) {
        if (plan.moments[i].subject.size() > kMostSubjectKeys)
            return "Moment " + std::to_string(i + 1) + ": its subject's path has more than " + std::to_string(kMostSubjectKeys) + " keys";
        for (const Framing& f : plan.moments[i].subject)
            if (!std::isfinite(f.t) || !std::isfinite(f.x) || !std::isfinite(f.y))
                return "Moment " + std::to_string(i + 1) + ": where its subject is is not a number";
    }
    return {};
}

bool preview(const Project& p, const EditPlan& plan, Project& out, Id* sequence, std::string* error) {
    if (const std::string why = check(p, plan); !why.empty()) {
        if (error) *error = why;
        return false;
    }
    out = p;
    const Id made = newVersion(out, targetOf(p, plan), plan, error);
    if (!made) return false;
    std::erase_if(out.media, [&](const MediaItem& m) { return m.kind == MediaKind::Sequence && m.sequenceId == made; });
    if (sequence) *sequence = made;
    return true;
}

Id apply(Project& p, const EditPlan& plan, std::string* error) {
    if (const std::string why = check(p, plan); !why.empty()) {
        if (error) *error = why;
        return 0;
    }
    Project work = p;  // (so a plan that fails part-way leaves the project as it was)
    const Id target = targetOf(work, plan);
    Id made = 0;
    if (plan.applyAs == ApplyAs::Current && plan.polished) {
        replaceWithPolished(work, target, *plan.polished);
        made = target;
    } else if (plan.applyAs == ApplyAs::Current) {
        if (const std::string why = build(work, *work.findSequence(target), plan); !why.empty()) {
            if (error) *error = why;
            return 0;
        }
        made = target;
    } else {
        made = newVersion(work, target, plan, error);
        if (!made) return 0;
        work.activeSequence = made;
    }
    p = std::move(work);
    return made;
}

bool planFromJson(const QJsonObject& o, const Project& p, EditPlan& out, QString* error) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    EditPlan plan;
    plan.title = o.value(QStringLiteral("title")).toString().toStdString();
    plan.proposer = o.value(QStringLiteral("proposer")).toString().toStdString();
    const QJsonValue seq = o.value(QStringLiteral("sequence"));
    if (seq.isDouble()) {
        plan.sequence = idOfNumber(seq.toDouble());
        if (!p.findSequence(plan.sequence)) return fail(QStringLiteral("No sequence %1").arg(qulonglong(plan.sequence)));
    } else if (seq.isString() && !seq.toString().isEmpty()) {
        for (const Sequence& s : p.sequences)
            if (QString::fromStdString(s.name) == seq.toString()) plan.sequence = s.id;
        if (!plan.sequence) return fail(QStringLiteral("No sequence named \"%1\"").arg(seq.toString()));
    }
    const QString as = o.value(QStringLiteral("apply_as")).toString(QStringLiteral("new_version"));
    if (as == QLatin1String("current")) plan.applyAs = ApplyAs::Current;
    else if (as != QLatin1String("new_version")) return fail(QStringLiteral("apply_as is \"new_version\" or \"current\""));
    const Sequence* target = p.findSequence(targetOf(p, plan));
    if (!target) return fail(QStringLiteral("The project has no sequence"));
    const QJsonArray moments = o.value(QStringLiteral("moments")).toArray();
    if (moments.isEmpty()) return fail(QStringLiteral("\"moments\" lists the source moments, each {media, in, out}"));
    if (moments.size() > 10000) return fail(QStringLiteral("A plan has at most 10000 moments"));
    for (int i = 0; i < moments.size(); ++i) {
        const QJsonObject m = moments[i].toObject();
        const MediaItem* mi = mediaNamed(p, m.value(QStringLiteral("media")));
        if (!mi) return fail(QStringLiteral("Moment %1: no such media in the project").arg(i + 1));
        Moment mo;
        mo.media = mi->id;
        if (!secondsFrom(m.value(QStringLiteral("in")), *target, mo.in) || !secondsFrom(m.value(QStringLiteral("out")), *target, mo.out))
            return fail(QStringLiteral("Moment %1: in and out are seconds or timecode").arg(i + 1));
        // (a still has no end of its own: in and out are kept to a span any length in frames can hold)
        if (std::fabs(mo.in) > kFarthestMomentSeconds || std::fabs(mo.out) > kFarthestMomentSeconds)
            return fail(QStringLiteral("Moment %1: in and out are at most %2 seconds").arg(i + 1).arg(qint64(kFarthestMomentSeconds)));
        // (an out up to a frame past the media's end, as rounding gives, is its end: placed, the clip ends there too)
        if (mi->duration > 0 && mo.out > mi->duration && mo.out <= mi->duration + 1.0 / std::max(1.0, target->fpsValue()) + 1e-6)
            mo.out = mi->duration;
        for (const QJsonValue& k : m.value(QStringLiteral("subject")).toArray()) {
            const QJsonArray f = k.toArray();
            if (f.size() != 3 || !f[0].isDouble() || !f[1].isDouble() || !f[2].isDouble())
                return fail(QStringLiteral("Moment %1: each subject key is [seconds, x, y]").arg(i + 1));
            mo.subject.push_back({f[0].toDouble(), f[1].toDouble(), f[2].toDouble()});
        }
        plan.moments.push_back(mo);
    }
    plan.polish.title = o.value(QStringLiteral("title_text")).toString().toStdString();
    plan.polish.titleSeconds = o.value(QStringLiteral("title_seconds")).toDouble(3);
    if (o.contains(QStringLiteral("music"))) {
        const MediaItem* mi = mediaNamed(p, o.value(QStringLiteral("music")));
        if (!mi) return fail(QStringLiteral("The music is not in the project"));
        plan.polish.music = mi->id;
    }
    plan.polish.captions = o.value(QStringLiteral("captions")).toString().toStdString();
    if (const QString shape = o.value(QStringLiteral("shape")).toString(); !shape.isEmpty()) {
        const QStringList wh = shape.split(QLatin1Char(':'));
        bool okW = false, okH = false;
        if (wh.size() == 2) plan.shapeW = wh[0].trimmed().toInt(&okW), plan.shapeH = wh[1].trimmed().toInt(&okH);
        if (!okW || !okH) return fail(QStringLiteral("\"shape\" is a width and height, as \"9:16\""));
    }
    if (const std::string why = check(p, plan); !why.empty()) return fail(QString::fromStdString(why));
    out = std::move(plan);
    return true;
}

QJsonObject planToJson(const Project& p, const EditPlan& plan) {
    QJsonArray moments;
    for (const Moment& m : plan.moments) {
        QJsonObject mo{{"media", double(m.media)}, {"in", m.in}, {"out", m.out}};
        if (!m.subject.empty()) {
            QJsonArray keys;
            for (const Framing& f : m.subject) keys.append(QJsonArray{f.t, f.x, f.y});
            mo["subject"] = keys;
        }
        moments.append(mo);
    }
    QJsonObject o{{"moments", moments}, {"apply_as", plan.applyAs == ApplyAs::Current ? "current" : "new_version"}};
    if (!plan.title.empty()) o["title"] = QString::fromStdString(plan.title);
    if (!plan.proposer.empty()) o["proposer"] = QString::fromStdString(plan.proposer);
    if (const Id t = targetOf(p, plan)) o["sequence"] = double(t);
    if (!plan.polish.title.empty()) {
        o["title_text"] = QString::fromStdString(plan.polish.title);
        o["title_seconds"] = plan.polish.titleSeconds;
    }
    if (plan.polish.music) o["music"] = double(plan.polish.music);
    if (!plan.polish.captions.empty()) o["captions"] = QString::fromStdString(plan.polish.captions);
    if (plan.shapeW > 0 && plan.shapeH > 0) o["shape"] = QStringLiteral("%1:%2").arg(plan.shapeW).arg(plan.shapeH);
    return o;
}

QJsonObject cutSummary(const Project& p, const EditPlan& plan) {
    const Sequence* s = p.findSequence(targetOf(p, plan));
    if (!s) return {};
    QJsonArray shots;
    FrameTime at = 0;
    for (const Moment& m : plan.moments) {
        const MediaItem* mi = p.findMedia(m.media);
        const FrameTime len = momentFrames(m, *s);
        shots.append(QJsonObject{{"media", mi ? QString::fromStdString(mi->name) : QString()},
                                 {"in", m.in},
                                 {"out", m.out},
                                 {"start_seconds", double(at) / s->fpsValue()},
                                 {"duration_seconds", double(len) / s->fpsValue()}});
        at += len;
    }
    return QJsonObject{{"shots", shots}, {"duration_seconds", double(at) / s->fpsValue()}, {"sequence", QString::fromStdString(s->name)}};
}

bool isDismissed(const std::string& fp) {
    const std::vector<Dismissed> list = readStore();
    return std::any_of(list.begin(), list.end(), [&](const Dismissed& d) { return d.fingerprint == fp; });
}

void dismiss(const std::string& fp, const std::string& title) {
    std::vector<Dismissed> list = readStore();
    std::erase_if(list, [&](const Dismissed& d) { return d.fingerprint == fp; });
    list.insert(list.begin(), Dismissed{fp, title, QDateTime::currentDateTimeUtc()});
    writeStore(list);
}

std::vector<Dismissed> dismissed() { return readStore(); }

void forget(const std::string& fp) {
    std::vector<Dismissed> list = readStore();
    std::erase_if(list, [&](const Dismissed& d) { return d.fingerprint == fp; });
    writeStore(list);
}

void clearDismissed() { writeStore({}); }

std::vector<Moment> momentsOf(const Project& p, const Sequence& s) {
    const double fps = s.fpsValue();
    auto of = [&](const Track& t) {
        std::vector<const Clip*> clips;
        for (const Clip& c : t.clips) {
            const MediaItem* mi = c.enabled && !c.isGenerator() ? p.findMedia(c.mediaId) : nullptr;
            if (mi && mi->kind != MediaKind::Sequence) clips.push_back(&c);
        }
        std::stable_sort(clips.begin(), clips.end(), [](const Clip* a, const Clip* b) { return a->start < b->start; });
        std::vector<Moment> out;
        for (const Clip* c : clips) {
            const double a = c->sourceIn, b = c->sourceIn + c->sourceExtent();
            out.push_back(Moment{c->mediaId, std::min(a, b) / fps, std::max(a, b) / fps});
        }
        return out;
    };
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list)
            if (std::vector<Moment> m = of(t); !m.empty()) return m;
    return {};
}

std::string stateOf(const Sequence& s) {
    QByteArray text = "montage-cut 1\n";
    for (const auto* list : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *list) {
            text += QByteArray("track ") + QByteArray::number(qulonglong(t.id)) + (t.locked ? " locked" : "") + (t.muted ? " muted" : "") + '\n';
            for (const Clip& c : t.clips) text += QByteArray::fromStdString(clipToJsonString(c)) + '\n';
            for (const Transition& x : t.transitions)
                text += QByteArray("transition ") + QByteArray::number(qulonglong(x.clipA)) + ' ' + QByteArray::number(qulonglong(x.clipB)) + ' ' +
                        QByteArray::number(qlonglong(x.duration)) + ' ' + QByteArray::fromStdString(x.type) + '\n';
        }
    return "sha256:" + QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex().toStdString();
}

}  // namespace montage::proposal
