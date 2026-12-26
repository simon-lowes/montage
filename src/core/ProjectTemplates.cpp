#include "ProjectTemplates.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>
#include <set>

#include "Effects.h"
#include "Preferences.h"
#include "Production.h"
#include "ProjectCompat.h"
#include "ProjectIO.h"

namespace montage::templates {

namespace {

const char* const kExtension = ".montage-template";

// A sequence's own item in the bin, as a new sequence gets one.
void addBinItem(Project& p, const Sequence& s, const std::string& bin = {}) {
    MediaItem m;
    m.id = p.newId();
    m.kind = MediaKind::Sequence;
    m.name = s.name;
    m.sequenceId = s.id;
    m.hasVideo = m.hasAudio = true;
    m.width = s.width;
    m.height = s.height;
    m.fps = s.fps;
    m.bin = bin;
    p.media.push_back(std::move(m));
}

Clip titleClip(Project& p, const Sequence& s, const std::string& text, double at, double seconds) {
    Clip c = makeGeneratorClip(p, "title", FrameTime(std::llround(seconds * s.fpsValue())));
    c.generator.strings["text"] = text;
    c.start = FrameTime(std::llround(at * s.fpsValue()));
    return c;
}

// A shipped template: one sequence of that shape with named tracks and titles, the bins most projects start with.
Template make(const char* name, const char* description, int w, int h, Rational fps, const std::vector<std::string>& video,
              const std::vector<std::string>& audio, const std::vector<std::pair<std::string, double>>& titles, const char* preset,
              const std::string& colorSpace = "rec709") {
    Template t;
    t.name = QString::fromUtf8(name);
    t.description = QString::fromUtf8(description);
    t.shipped = true;
    t.exportPreset = QString::fromLatin1(preset);
    Project& p = t.project;
    p.name = "Untitled";
    Sequence s = makeSequence(p, "Sequence 1", w, h, fps, int(video.size()), int(audio.size()));
    for (size_t i = 0; i < video.size(); ++i) s.videoTracks[i].name = video[i];
    for (size_t i = 0; i < audio.size(); ++i) s.audioTracks[i].name = audio[i];
    s.colorSpace = colorSpace;
    if (colorSpace == "rec2100pq") s.hdrPeakNits = 1000;
    // Titles on the track named for them (the top one).
    for (const auto& [text, at] : titles) {
        Clip c = titleClip(p, s, text, at, 4);
        s.videoTracks.back().clips.push_back(std::move(c));
    }
    std::sort(s.videoTracks.back().clips.begin(), s.videoTracks.back().clips.end(),
              [](const Clip& a, const Clip& b) { return a.start < b.start; });
    p.bins = {"Footage", "Sound", "Music", "Graphics"};
    p.activeSequence = s.id;
    addBinItem(p, s);
    p.sequences.push_back(std::move(s));
    return t;
}

// Every effect's file settings (StringKind::File: a LUT, a model, a camera's file, an impulse response, a picture...)
// let go, wherever the effect is in the project's JSON (a clip's generator or effects, a graph's node, a transition, a
// track's or the master's): a template is shared, and names no file to read.
void dropFileSettings(QJsonValue& v) {
    if (v.isArray()) {
        QJsonArray a = v.toArray();
        for (QJsonValueRef e : a) {
            QJsonValue x = e;
            dropFileSettings(x);
            e = x;
        }
        v = a;
        return;
    }
    if (!v.isObject()) return;
    QJsonObject o = v.toObject();
    if (o.value("type").isString() && o.value("strings").isObject())
        if (const EffectInfo* info = findEffectInfo(o.value("type").toString().toStdString())) {
            QJsonObject strings = o.value("strings").toObject();
            for (const StringParamInfo& sp : info->strings)
                if (sp.kind == StringKind::File) strings.remove(QString::fromStdString(sp.name));
            if (strings.isEmpty()) o.remove("strings");
            else o["strings"] = strings;
        }
    for (auto it = o.begin(); it != o.end(); ++it) {
        QJsonValue x = it.value();
        if (!x.isObject() && !x.isArray()) continue;
        dropFileSettings(x);
        it.value() = x;
    }
    v = o;
}

QString fileFor(const QString& folder, const QString& name) {
    QString safe = name;
    for (QChar& c : safe)
        if (QStringLiteral("/\\:*?\"<>|").contains(c) || c.unicode() < 32) c = QLatin1Char('_');
    safe = safe.trimmed();
    if (safe.isEmpty() || safe.startsWith(QLatin1Char('.'))) safe.prepend(QLatin1Char('_'));
    return QDir(folder).filePath(safe + QLatin1String(kExtension));
}

}  // namespace

Project stripped(const Project& from) {
    Project p = from;
    std::erase_if(p.media, [](const MediaItem& m) { return m.kind != MediaKind::Sequence; });
    // (a nested sequence's item whose sequence is gone goes too)
    std::erase_if(p.media, [&](const MediaItem& m) { return !p.findSequence(m.sequenceId); });
    std::set<Id> kept;
    for (const MediaItem& m : p.media) kept.insert(m.id);
    auto plays = [&](Id media) { return media && !kept.count(media); };
    for (Sequence& s : p.sequences) {
        std::set<Id> gone;
        for (auto* list : {&s.videoTracks, &s.audioTracks})
            for (Track& t : *list) {
                auto strip = [&](std::vector<Clip>& clips, std::vector<Transition>& trs) {
                    for (const Clip& c : clips)
                        if (plays(c.mediaId)) gone.insert(c.id);
                    std::erase_if(clips, [&](const Clip& c) { return gone.count(c.id) > 0; });
                    for (Clip& c : clips) std::erase_if(c.takes, [&](const Take& k) { return plays(k.mediaId); });
                    std::erase_if(trs, [&](const Transition& tr) { return gone.count(tr.clipA) || gone.count(tr.clipB); });
                };
                strip(t.clips, t.transitions);
                for (TrackVersion& v : t.versions) strip(v.clips, v.transitions);
                t.lanes.clear();
                t.sampler.passes.clear();
                for (SamplerSlot& pad : t.sampler.pads) pad.sounds.clear();  // (its sounds are files)
            }
        std::erase_if(s.adrCues, [&](const AdrCue& q) { return gone.count(q.clip) > 0; });
        s.vfxShots.clear();  // (each a plate written to a folder, and versions brought back as files)
        s.hdr10Plus.clear();
        s.adaptiveHdr.clear();
        s.hdrMaxCll = s.hdrMaxFall = 0;
        s.playhead = 0;
        s.inPoint = s.outPoint = -1;
    }
    p.people.clear();
    p.script = {};
    p.watchFolders.clear();
    p.mergeBase.reset();
    p.mergeIds.clear();
    QJsonValue whole = QJsonDocument::fromJson(QByteArray::fromStdString(projectToJson(p))).object();
    dropFileSettings(whole);
    Project bare;
    if (projectFromJson(QJsonDocument(whole.toObject()).toJson(QJsonDocument::Compact).toStdString(), bare)) return bare;
    return p;
}

Template fromProject(const Project& p, const QString& name, const QString& description) {
    Template t;
    t.name = name;
    t.description = description;
    t.kind = Kind::Project;
    t.project = stripped(p);
    t.project.name = "Untitled";
    return t;
}

Template fromSequence(const Project& p, Id sequence, const QString& name, const QString& description) {
    Template t;
    t.name = name;
    t.description = description;
    t.kind = Kind::Sequence;
    const Project bare = stripped(p);
    Project out;
    out.name = "Untitled";
    const std::vector<Id> made = importFromProject(out, bare, {sequence});
    if (!made.empty()) out.activeSequence = made.front();
    t.project = std::move(out);
    return t;
}

const std::vector<Template>& shipped() {
    static const std::vector<Template> list = [] {
        std::vector<Template> v;
        v.push_back(make(QT_TRANSLATE_NOOP("montage::Templates", "HD film, 24 fps"),
                         QT_TRANSLATE_NOOP("montage::Templates",
                                           "1920 × 1080 at 24 frames a second: tracks for picture and titles, dialogue, effects and "
                                           "music, an opening title and an end title."),
                         1920, 1080, Rational{24, 1}, {"Picture", "Cutaways", "Titles"}, {"Dialogue", "Effects", "Music"},
                         {{"Title", 0}, {"The end", 56}}, "H.264 - High Quality"));
        v.push_back(make(QT_TRANSLATE_NOOP("montage::Templates", "Interview, 25 fps"),
                         QT_TRANSLATE_NOOP("montage::Templates",
                                           "1920 × 1080 at 25 frames a second: tracks for the interview and cutaways, a sound "
                                           "track for each voice and the music, a name title to fill in."),
                         1920, 1080, Rational{25, 1}, {"Interview", "Cutaways", "Names"}, {"Interviewer", "Guest", "Music"},
                         {{"Name\nRole", 2}}, "H.264 - YouTube / Vimeo"));
        v.push_back(make(QT_TRANSLATE_NOOP("montage::Templates", "Vertical video, 30 fps"),
                         QT_TRANSLATE_NOOP("montage::Templates",
                                           "1080 × 1920 upright at 30 frames a second for phones, with a title at the start."),
                         1080, 1920, Rational{30, 1}, {"Picture", "Titles"}, {"Sound", "Music"}, {{"Title", 0}},
                         "H.264 - YouTube / Vimeo"));
        v.push_back(make(QT_TRANSLATE_NOOP("montage::Templates", "UHD HDR, 25 fps"),
                         QT_TRANSLATE_NOOP("montage::Templates",
                                           "3840 × 2160 at 25 frames a second in Rec. 2100 PQ, mastered at 1000 nits."),
                         3840, 2160, Rational{25, 1}, {"Picture", "Cutaways", "Titles"}, {"Dialogue", "Effects", "Music"}, {},
                         "H.265 / HEVC 10-bit", "rec2100pq"));
        return v;
    }();
    return list;
}

QString userFolder() {
    const QString set = prefs::text(QStringLiteral("libraries/projectTemplates"));
    if (!set.isEmpty()) return set;
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/Project Templates");
}

bool read(const QString& path, Template& out, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QCoreApplication::translate("montage::Templates", "%1 could not be read").arg(QDir::toNativeSeparators(path));
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    const QJsonObject o = doc.object();
    if (!doc.isObject() || o.value(QStringLiteral("montage-template")).toInt() != 1 || !o.value(QStringLiteral("project")).isObject()) {
        if (error) *error = QCoreApplication::translate("montage::Templates", "%1 is not a Montage template").arg(QDir::toNativeSeparators(path));
        return false;
    }
    Template t;
    t.name = o.value(QStringLiteral("name")).toString(QFileInfo(path).completeBaseName());
    t.description = o.value(QStringLiteral("description")).toString();
    t.kind = o.value(QStringLiteral("kind")).toString() == QLatin1String("sequence") ? Kind::Sequence : Kind::Project;
    t.exportPreset = o.value(QStringLiteral("exportPreset")).toString();
    t.file = path;
    std::string err;
    const QJsonObject project = o.value(QStringLiteral("project")).toObject();
    t.newer = projectLevelIsNewer(project.value(QStringLiteral("version")).toInt(), project.value(QStringLiteral("level")).toInt());
    if (t.newer) {
        out = std::move(t);
        if (error)
            *error = QCoreApplication::translate("montage::Templates", "%1 was saved by a newer version of Montage: update Montage to use it")
                         .arg(QDir::toNativeSeparators(path));
        return false;
    }
    if (!projectFromJson(QJsonDocument(o.value(QStringLiteral("project")).toObject()).toJson(QJsonDocument::Compact).toStdString(), t.project, &err)) {
        if (error) *error = QCoreApplication::translate("montage::Templates", "%1 could not be read: %2").arg(QDir::toNativeSeparators(path), QString::fromStdString(err));
        return false;
    }
    // A template file is someone's words (the templates folder may be a shared one): what a saved template never has
    // (media and the clips of it, watch folders, people, the script) is left out as it is read, as it is when saved.
    t.project = stripped(t.project);
    out = std::move(t);
    return true;
}

std::vector<Template> userTemplates(const QString& folder) {
    std::vector<Template> out;
    const QDir dir(folder);
    for (const QString& name : dir.entryList({QStringLiteral("*") + QLatin1String(kExtension)}, QDir::Files, QDir::Name)) {
        Template t;
        if (read(dir.filePath(name), t) || t.newer) out.push_back(std::move(t));
    }
    std::sort(out.begin(), out.end(), [](const Template& a, const Template& b) { return a.name.localeAwareCompare(b.name) < 0; });
    return out;
}

std::vector<Template> all(const QString& folder) {
    std::vector<Template> out = shipped();
    for (Template& t : userTemplates(folder)) out.push_back(std::move(t));
    return out;
}

bool save(const Template& t, const QString& folder, QString* path, QString* error) {
    if (t.name.trimmed().isEmpty()) {
        if (error) *error = QCoreApplication::translate("montage::Templates", "A template needs a name");
        return false;
    }
    if (!QDir().mkpath(folder)) {
        if (error) *error = QCoreApplication::translate("montage::Templates", "%1 could not be made").arg(QDir::toNativeSeparators(folder));
        return false;
    }
    const QString file = fileFor(folder, t.name.trimmed());
    const QJsonObject project = QJsonDocument::fromJson(QByteArray::fromStdString(projectToJson(t.project))).object();
    QJsonObject o{{QStringLiteral("montage-template"), 1},
                  {QStringLiteral("kind"), t.kind == Kind::Sequence ? QStringLiteral("sequence") : QStringLiteral("project")},
                  {QStringLiteral("name"), t.name.trimmed()},
                  {QStringLiteral("description"), t.description},
                  {QStringLiteral("project"), project}};
    if (!t.exportPreset.isEmpty()) o.insert(QStringLiteral("exportPreset"), t.exportPreset);
    QSaveFile f(file);
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(o).toJson()) < 0 || !f.commit()) {
        if (error) *error = QCoreApplication::translate("montage::Templates", "%1 could not be written").arg(QDir::toNativeSeparators(file));
        return false;
    }
    if (path) *path = file;
    return true;
}

bool remove(const Template& t, QString* error) {
    if (t.shipped || t.file.isEmpty()) {
        if (error) *error = QCoreApplication::translate("montage::Templates", "Montage's own templates cannot be deleted");
        return false;
    }
    if (!QFile::remove(t.file)) {
        if (error) *error = QCoreApplication::translate("montage::Templates", "%1 could not be deleted").arg(QDir::toNativeSeparators(t.file));
        return false;
    }
    return true;
}

Project newProject(const Template& t) {
    Project p = t.project;
    p.name = "Untitled";
    if (!p.findSequence(p.activeSequence) && !p.sequences.empty()) p.activeSequence = p.sequences.front().id;
    if (p.sequences.empty()) {
        Sequence s = makeSequence(p, "Sequence 1", 1920, 1080, Rational{30, 1});
        p.activeSequence = s.id;
        p.sequences.push_back(std::move(s));
    }
    return p;
}

Id addSequence(Project& into, const Template& t) {
    Id seq = t.project.activeSequence;
    if (!t.project.findSequence(seq)) seq = t.project.sequences.empty() ? 0 : t.project.sequences.front().id;
    if (!seq) return 0;
    const std::vector<Id> made = importFromProject(into, t.project, {seq});
    return made.empty() ? 0 : made.front();
}

}  // namespace montage::templates
