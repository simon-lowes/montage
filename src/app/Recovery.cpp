#include "Recovery.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>

#include "EditorState.h"
#include "ProjectWriter.h"
#include "audio/Plugins.h"
#include "core/ProjectCompat.h"
#include "core/ProjectIO.h"
#include "core/WorkCount.h"
#include "media/Decoder.h"

#include <QJsonArray>
#include <map>
#include <set>

namespace montage {

namespace {
const char* kRecoveryName = "recovery.montage";
const char* kInfoName = "session.json";
const char* kIndexName = "versions.json";  // in a project's snapshot folder: what each version is
// What the writer calls these writes by (ProjectWriter::add).
const QString kRecovery = QStringLiteral("recovery"), kVersion = QStringLiteral("version");
// How long a save of the project as it is now may take before a recovery copy of it is written all the same.
constexpr qint64 kSaveOverdueMs = 2000;

void writeInfo(const QString& file, const QJsonObject& info) {
    QSaveFile f(file);
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(info).toJson());
    f.commit();
}

// The index, by file name.
std::map<QString, QJsonObject> readIndex(const QString& dir) {
    std::map<QString, QJsonObject> out;
    QFile f(dir + "/" + kIndexName);
    if (!f.open(QIODevice::ReadOnly)) return out;
    for (const QJsonValue& v : QJsonDocument::fromJson(f.readAll()).object().value("versions").toArray()) {
        const QJsonObject o = v.toObject();
        if (!o.value("file").toString().isEmpty()) out[o.value("file").toString()] = o;
    }
    return out;
}

void writeIndex(const QString& dir, const std::map<QString, QJsonObject>& index) {
    QJsonArray list;
    for (const auto& [file, o] : index)
        if (QFileInfo::exists(dir + "/" + file)) list.append(o);
    QSaveFile f(dir + "/" + kIndexName);
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(QJsonObject{{"versions", list}}).toJson());
    f.commit();
}

bool samePath(const QString& a, const QString& b) {
    if (a.isEmpty() || b.isEmpty()) return false;
    const QFileInfo fa(a), fb(b);
    if (fa.exists() && fb.exists()) return fa.canonicalFilePath() == fb.canonicalFilePath();
    return QDir::cleanPath(fa.absoluteFilePath()) == QDir::cleanPath(fb.absoluteFilePath());
}

// The "-N" a version written in the same second as another has after the time in its name ("<project> 2026-12-01
// 10-05-00-2.montage"), 0 for none.
int sameSecondNumber(const QFileInfo& fi) {
    static const QRegularExpression suffix(QStringLiteral(" \\d{4}-\\d{2}-\\d{2} \\d{2}-\\d{2}-\\d{2}-(\\d{1,9})$"));
    const QRegularExpressionMatch m = suffix.match(fi.completeBaseName());
    return m.hasMatch() ? m.captured(1).toInt() : 0;
}

// When a version was kept: as its index says, else (an auto-save from before the index) the time in its name, else
// the file's own.
QDateTime versionTime(const QFileInfo& fi, const QJsonObject* entry) {
    QDateTime t;
    if (entry) t = QDateTime::fromString(entry->value("time").toString(), Qt::ISODateWithMs);
    if (!t.isValid()) {
        QString base = fi.completeBaseName();
        if (const int n = sameSecondNumber(fi)) base.chop(QString::number(n).size() + 1);
        t = QDateTime::fromString(base.right(19), QStringLiteral("yyyy-MM-dd HH-mm-ss"));
    }
    return t.isValid() ? t : fi.lastModified();
}

// Newest first: by time, then (two kept in the same second) the higher "-N" as the later.
bool newerVersion(const QDateTime& ta, const QFileInfo& a, const QDateTime& tb, const QFileInfo& b) {
    if (ta != tb) return ta > tb;
    const int na = sameSecondNumber(a), nb = sameSecondNumber(b);
    if (na != nb) return na > nb;
    return a.absoluteFilePath() > b.absoluteFilePath();
}

QString projectNameFor(const EditorState* state) {
    if (!state->filePath().isEmpty()) return QFileInfo(state->filePath()).completeBaseName();
    const std::string& name = state->project().name;
    return name.empty() ? QStringLiteral("Untitled") : QString::fromStdString(name);
}
}  // namespace

RecoveryManager::RecoveryManager(EditorState* state, const QString& baseDir, QObject* parent)
    : QObject(parent), state_(state), writer_(state->writer()), copies_(std::make_shared<ProjectWriter>()), base_(baseDir) {
    if (base_.isEmpty()) base_ = qEnvironmentVariable("MONTAGE_RECOVERY_DIR");
    if (base_.isEmpty()) base_ = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/recovery";
    QDir().mkpath(base_ + "/sessions");
    // Live save shortly after editing stops, so a crash loses at most a second or so.
    live_.setSingleShot(true);
    live_.setInterval(1000);
    connect(&live_, &QTimer::timeout, this, &RecoveryManager::saveSoon);
    connect(state_, &EditorState::historyChanged, this, [this] {
        if (!lock_) return;
        dirtySinceSnapshot_ = true;
        live_.start();
    });
    connect(state_, &EditorState::fileStateChanged, this, [this] {
        if (lock_) live_.start();
    });
    // Saved: kept as a version, as it was saved (one the same as the newest is not written again).
    connect(state_, &EditorState::projectSaved, this, [this](const std::shared_ptr<const Project>& saved, const QDateTime& asked) {
        if (lock_ && versionOnSave_) keepSoon(keepOf(QStringLiteral("saved"), {}, saved, asked), {});
    });
}

RecoveryManager::~RecoveryManager() {
    // Destructors only run on a normal shutdown.
    endSession();
}

std::vector<RecoveryManager::Session> RecoveryManager::crashedSessions() {
    std::vector<Session> out;
    const QFileInfoList dirs = QDir(base_ + "/sessions").entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo& d : dirs) {
        const QString dir = d.absoluteFilePath();
        if (dir == sessionDir_) continue;
        QLockFile lock(dir + "/lock");
        // Only a dead owner makes a lock stale; a long-running session never does.
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0)) continue;  // another editor is using it
        Session s;
        s.dir = dir;
        QFile f(dir + "/" + kInfoName);
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
            s.projectPath = o.value("project").toString();
            s.projectName = o.value("name").toString();
            s.lastSave = QDateTime::fromString(o.value("saved").toString(), Qt::ISODate);
            s.pluginsUsed = o.value("pluginsUsed").toBool();
            if (o.value("modified").toBool() && QFileInfo::exists(dir + "/" + kRecoveryName)) s.recoveryFile = dir + "/" + kRecoveryName;
        }
        lock.unlock();
        if (s.lastSave.isNull()) s.lastSave = d.lastModified();
        s.newer = !s.recoveryFile.isEmpty() && projectFileIsNewer(s.recoveryFile.toStdString());
        if (s.recoveryFile.isEmpty() && !s.pluginsUsed) {
            QDir(dir).removeRecursively();  // crashed with nothing to recover or report
            continue;
        }
        out.push_back(s);
    }
    std::sort(out.begin(), out.end(), [](const Session& a, const Session& b) { return a.lastSave > b.lastSave; });
    return out;
}

bool RecoveryManager::recover(const Session& s, QString* error) {
    if (s.recoveryFile.isEmpty()) {
        if (error) *error = tr("There are no unsaved changes to recover.");
        return false;
    }
    if (!state_->recover(s.recoveryFile, s.projectPath, error)) return false;
    if (!state_->fromNewerMontage()) discard(s);
    return true;
}

void RecoveryManager::discard(const Session& s) { QDir(s.dir).removeRecursively(); }

void RecoveryManager::beginSession() {
    if (lock_) return;
    sessionDir_ = base_ + "/sessions/" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QDir().mkpath(sessionDir_);
    lock_ = std::make_unique<QLockFile>(sessionDir_ + "/lock");
    lock_->setStaleLockTime(0);
    lock_->tryLock(0);
    lastSnapshot_ = QDateTime::currentDateTimeUtc();
    writeInfo(sessionDir_ + "/" + kInfoName, sessionInfo());
}

void RecoveryManager::endSession() {
    live_.stop();
    if (!lock_) return;
    writer_->finish();
    copies_->drop(kRecovery);  // (no longer of use)
    copies_->finish();
    lock_->unlock();
    lock_.reset();
    QDir(sessionDir_).removeRecursively();
    sessionDir_.clear();
}

void RecoveryManager::abandonSession() {
    live_.stop();
    if (!lock_) return;
    writer_->finish();  // (a crash after what was being written)
    copies_->finish();
    lock_->unlock();
    lock_.reset();
    sessionDir_.clear();
}

void RecoveryManager::saveNow() {
    writer_->finish();  // (a save being written may make the copy unneeded)
    saveSoon();
    writer_->finish();
    copies_->finish();
}

void RecoveryManager::copyNow() {
    if (!lock_) return;
    copySoon();
    copies_->finish();
}

void RecoveryManager::saveSoon() {
    live_.stop();
    if (!lock_) return;
    // The project as it is now is being saved: no copy of it is needed once that is done. Looked at again shortly, should
    // it fail; one that is taking long may never be done, and the copy is written meanwhile.
    if (state_->savingAsItIs() && state_->savingFor() < kSaveOverdueMs) {
        live_.start();
        return;
    }
    const bool snapshot = dirtySinceSnapshot_ && lastSnapshot_.msecsTo(QDateTime::currentDateTimeUtc()) >= snapshotInterval_;
    // (one copy of the project for both)
    std::shared_ptr<const Project> project;
    if (state_->isModified() || snapshot) {
        project = std::make_shared<const Project>(state_->project());
        work::add(work::Kind::RecoveryCopies);
    }
    copySoon(project);
    if (!snapshot) return;
    lastSnapshot_ = QDateTime::currentDateTimeUtc();
    dirtySinceSnapshot_ = false;
    keepSoon(keepOf(QStringLiteral("auto"), {}, project), {});
}

void RecoveryManager::copySoon(std::shared_ptr<const Project> project) {
    if (!state_->isModified()) {
        project = nullptr;
    } else if (!project) {
        project = std::make_shared<const Project>(state_->project());
        work::add(work::Kind::RecoveryCopies);
    }
    copies_->add(
        kRecovery,
        [file = sessionDir_ + "/" + kRecoveryName, info = sessionInfo(), infoFile = sessionDir_ + "/" + kInfoName, copy = std::move(project)] {
            if (copy) saveProject(*copy, file.toStdString());
            else QFile::remove(file);
            writeInfo(infoFile, info);
        },
        {}, ProjectWriter::Queue::InPlace);
}

QJsonObject RecoveryManager::sessionInfo() const {
    return QJsonObject{{"project", state_->filePath()},
                       {"name", projectNameFor(state_)},
                       {"modified", state_->isModified()},
                       {"saved", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                       {"pluginsUsed", plugins::instancesCreated() > 0},
                       {"pid", QCoreApplication::applicationPid()}};
}

QString RecoveryManager::snapshotDir(const QString& projectName) const {
    QString safe = projectName;
    safe.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
    return base_ + "/snapshots/" + (safe.isEmpty() ? QStringLiteral("Untitled") : safe);
}

QStringList RecoveryManager::snapshots(const QString& projectName) const {
    writer_->finish();
    QDir dir(snapshotDir(projectName));
    QStringList files = dir.entryList({"*.montage"}, QDir::Files, QDir::Name | QDir::Reversed);
    for (QString& f : files) f = dir.filePath(f);
    return files;
}

// ---- Project history ----------------------------------------------------------------------------------------------

QString RecoveryManager::kindText(const QString& kind) {
    if (kind == QLatin1String("saved")) return tr("Saved");
    if (kind == QLatin1String("named")) return tr("Named");
    if (kind == QLatin1String("restore")) return tr("Before restoring");
    return tr("Auto-save");
}

QList<RecoveryManager::Version> RecoveryManager::versions() const {
    return versions(projectNameFor(state_), state_->filePath());
}

QList<RecoveryManager::Version> RecoveryManager::versions(const QString& projectName, const QString& projectPath) const {
    writer_->finish();
    return list(projectPath.isEmpty() ? QString() : besideDir(projectPath), snapshotDir(projectName), {projectPath, untitledKey()});
}

QList<RecoveryManager::Version> RecoveryManager::list(const QString& besideDir, const QString& recoveryDir, const Owner& owner) {
    QList<Version> out;
    // `own`: the folder beside the project, every version in it the project's own (it may have been moved here with
    // the project from another folder or computer, so the path each version names is not checked).
    auto readDir = [&](const QString& dir, bool own) {
        const std::map<QString, QJsonObject> index = readIndex(dir);
        for (const QFileInfo& fi : QDir(dir).entryInfoList({"*.montage"}, QDir::Files)) {
            Version v;
            v.file = fi.absoluteFilePath();
            v.kind = QStringLiteral("auto");
            const auto it = index.find(fi.fileName());
            const QJsonObject* entry = it != index.end() ? &it->second : nullptr;
            if (entry) {
                v.kind = entry->value("kind").toString(v.kind);
                v.name = entry->value("name").toString();
                v.projectPath = entry->value("project").toString();
                v.fallback = entry->value("fallback").toString();
            }
            v.time = versionTime(fi, entry);
            // Other projects of the same name keep their versions in the same recovery folder (another project file,
            // or another untitled project): not this one's.
            if (!own && !owner.owns(entry)) continue;
            out.push_back(v);
        }
    };
    if (!besideDir.isEmpty()) readDir(besideDir, true);
    readDir(recoveryDir, false);
    std::sort(out.begin(), out.end(), [](const Version& a, const Version& b) { return newerVersion(a.time, QFileInfo(a.file), b.time, QFileInfo(b.file)); });
    return out;
}

QString RecoveryManager::untitledKey() const {
    // (one for each project opened or made: kept while it stays open, saved or not)
    if (untitledKey_.isEmpty() || untitledGeneration_ != state_->projectGeneration()) {
        untitledKey_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
        untitledGeneration_ = state_->projectGeneration();
    }
    return untitledKey_;
}

bool RecoveryManager::Owner::owns(const QJsonObject* entry) const {
    // An auto-save from before the index names no project: a saved project's of that name, as it always was.
    if (!entry) return !path.isEmpty();
    // A project file's: that file's only. One kept while a project was untitled: that project's only, while it is open.
    const QString its = entry->value("project").toString();
    if (!its.isEmpty()) return samePath(path, its);
    const QString key = entry->value("untitled").toString();
    return !key.isEmpty() && key == untitled;
}

QString RecoveryManager::besideDir(const QString& projectPath) {
    const QFileInfo fi(projectPath);
    return fi.absolutePath() + "/" + fi.completeBaseName() + QStringLiteral(" History");
}

QString RecoveryManager::historyDir() const {
    const QString fallback = historyFallback(), path = state_->filePath();
    if (path.isEmpty() || !fallback.isEmpty()) return snapshotDir(projectNameFor(state_));
    return besideDir(path);
}

QString RecoveryManager::historyFallback() const {
    writer_->finish();  // (a version being written may find so)
    const QString path = state_->filePath();
    if (path.isEmpty()) return {};
    if (fallbackPath_.isEmpty() || !samePath(fallbackPath_, path)) {
        // None kept since it was opened: as its last version's entry says, whenever that was kept. (Auto-saves belong in
        // the recovery folder and say nothing of it.)
        const QList<Version> all = versions();
        const auto last = std::find_if(all.begin(), all.end(), [](const Version& v) { return v.kind != QLatin1String("auto") || !v.fallback.isEmpty(); });
        fallback_ = last != all.end() ? last->fallback : QString();
        fallbackPath_ = path;
    }
    return fallback_;
}

struct RecoveryManager::Keep {
    std::shared_ptr<const Project> project;
    QString kind, name;
    QDateTime time;  // when it was the project: its place among the versions, whenever it is written
    QString projectName;
    Owner owner;
    QString beside, recovery;  // the folders (beside: "" where none is for it)
    int max = 0;
    // What became of it: its file, or why not; and why it is not beside the project where it belongs there.
    QString file, error;
    bool placed = false;
    QString fallback;
};

std::shared_ptr<RecoveryManager::Keep> RecoveryManager::keepOf(const QString& kind, const QString& name, std::shared_ptr<const Project> project, const QDateTime& time) const {
    auto keep = std::make_shared<Keep>();
    keep->project = std::move(project);
    keep->kind = kind;
    keep->name = name;
    keep->time = time.isValid() ? time : QDateTime::currentDateTime();
    keep->projectName = projectNameFor(state_);
    keep->owner = {state_->filePath(), untitledKey()};
    if (!keep->owner.path.isEmpty()) keep->beside = besideDir(keep->owner.path);
    keep->recovery = snapshotDir(keep->projectName);
    keep->max = maxSnapshots_;
    return keep;
}

void RecoveryManager::keepSoon(const std::shared_ptr<Keep>& keep, VersionKept kept) {
    writer_->add(
        kVersion, [keep] { write(*keep); },
        [self = QPointer<RecoveryManager>(this), keep, kept = std::move(kept)] {
            if (!self) return;
            if (keep->placed) {
                // Kept beside it (the reason forgotten), or here in its place (the reason kept, for the history to say).
                self->fallbackPath_ = keep->owner.path;
                self->fallback_ = keep->fallback;
            }
            if (kept) kept(keep->file, keep->error);
        });
}

QString RecoveryManager::saveVersion(const QString& kind, const QString& name, QString* error) {
    work::add(work::Kind::ProjectCopies);
    const auto keep = keepOf(kind, name, std::make_shared<const Project>(state_->project()));
    keepSoon(keep, {});
    writer_->finish();
    if (error && !keep->error.isEmpty()) *error = keep->error;
    return keep->file;
}

void RecoveryManager::saveVersionSoon(const QString& kind, const QString& name, VersionKept kept) {
    work::add(work::Kind::ProjectCopies);
    keepSoon(keepOf(kind, name, std::make_shared<const Project>(state_->project())), std::move(kept));
}

QJsonObject& RecoveryManager::entryOf(std::map<QString, QJsonObject>& index, const QFileInfo& version, const Owner& owner) {
    QJsonObject& o = index[version.fileName()];
    if (o.isEmpty()) {
        // (a file the index does not name, listed as the open project's: so it stays)
        o = QJsonObject{{"file", version.fileName()}, {"kind", "auto"}, {"time", versionTime(version, nullptr).toString(Qt::ISODateWithMs)},
                        {"project", owner.path}};
        if (owner.path.isEmpty()) o["untitled"] = owner.untitled;
    }
    return o;
}

void RecoveryManager::write(Keep& keep) {
    // Nothing new since the version before it: not kept again (a name given to that one instead, when one is asked for).
    // (Each is compared as it would be written where that one is, its media named from there. A save that took long may
    // be kept after an auto-save of what was changed meanwhile: that one is newer, not the one before.)
    // A save or a named version of a saved project belongs beside it, so one the same as an auto-save (kept on this
    // computer only) is still written there.
    const bool beside = keep.kind != QLatin1String("auto") && !keep.beside.isEmpty();
    const QList<Version> all = list(keep.beside, keep.recovery, keep.owner);
    const auto before = std::find_if(all.begin(), all.end(), [&](const Version& v) { return v.time <= keep.time; });
    bool sameHere = false;  // the version before it, in the recovery folder, is the same as this one
    auto keptAsIs = [&] {
        if (keep.kind != QLatin1String("named") || keep.name.isEmpty()) return;
        rename(before->file, keep.name, keep.owner);
        keep.file = before->file;
    };
    // (its text made once for each folder: the media are named from there)
    QString madeIn;
    std::string json;
    auto textIn = [&](const QString& dir) -> const std::string& {
        if (json.empty() || madeIn != dir) json = projectToJson(*keep.project, (dir + "/version.montage").toStdString()), madeIn = dir;
        return json;
    };
    if (before != all.end()) {
        QFile last(before->file);
        const QString dir = QFileInfo(before->file).absolutePath();
        if (last.open(QIODevice::ReadOnly)) {
            const QByteArray was = last.readAll();
            const std::string& now = textIn(dir);
            if (was.size() == qsizetype(now.size()) && std::equal(was.begin(), was.end(), now.begin())) {
                sameHere = beside && dir != QFileInfo(keep.beside).absoluteFilePath();
                if (!sameHere) return keptAsIs();
            }
        }
    }
    // A saved project's saves, named versions and the project before a restore go beside it, so its history moves with
    // it; where that folder cannot be written, and for auto-saves of unsaved work, this computer's recovery folder.
    QStringList dirs;
    if (beside) dirs << keep.beside;
    dirs << keep.recovery;
    QString why;
    for (const QString& dir : dirs) {
        if (sameHere && dir != dirs.first()) {  // (it cannot be written beside the project: the auto-save stands for it)
            keep.placed = true;
            keep.fallback = why;
            keptAsIs();
            // (kept in its entry too, for the history to say after Montage is started again)
            std::map<QString, QJsonObject> index = readIndex(dir);
            entryOf(index, QFileInfo(before->file), keep.owner)["fallback"] = why;
            writeIndex(dir, index);
            return;
        }
        if (!QDir().mkpath(dir) || !QFileInfo(dir).isDir()) {
            why = tr("Could not make the folder %1").arg(QDir::toNativeSeparators(dir));
            continue;
        }
        const QString stem = dir + "/" + keep.projectName + " " + keep.time.toString("yyyy-MM-dd HH-mm-ss");
        QString file = stem + ".montage";
        for (int n = 2; QFileInfo::exists(file); ++n) file = stem + QStringLiteral("-%1.montage").arg(n);
        const std::string& text = textIn(QFileInfo(dir).absoluteFilePath());
        QSaveFile f(file);
        work::add(work::Kind::BytesWritten, int64_t(text.size()));
        if (!f.open(QIODevice::WriteOnly) || f.write(text.data(), qint64(text.size())) != qint64(text.size()) || !f.flush() || !f.commit()) {
            why = tr("Could not write %1: %2").arg(QDir::toNativeSeparators(file), f.errorString());
            continue;
        }
        std::map<QString, QJsonObject> index = readIndex(dir);
        QJsonObject entry{{"file", QFileInfo(file).fileName()},
                          {"kind", keep.kind},
                          {"name", keep.name},
                          {"time", keep.time.toString(Qt::ISODateWithMs)},
                          {"project", keep.owner.path}};
        // (an untitled project's, told apart from other untitled projects' of the same name)
        if (keep.owner.path.isEmpty()) entry["untitled"] = keep.owner.untitled;
        // (one that belongs beside its project: why it is not, for the history to say after Montage is started again too)
        if (beside && dir != dirs.first()) entry["fallback"] = why;
        index[QFileInfo(file).fileName()] = entry;
        writeIndex(dir, index);
        prune(dir, beside && dir == dirs.first(), keep.owner, keep.max);
        if (beside) {
            keep.placed = true;
            keep.fallback = dir == dirs.first() ? QString() : why;
        }
        keep.file = file;
        return;
    }
    keep.error = why;
}

void RecoveryManager::prune(const QString& dir, bool own, const Owner& owner, int max) {
    // The newest N of each kind the app makes by itself, of the open project's own versions; named versions are kept
    // until the editor removes them. In the recovery folder, other projects of the same name keep theirs: another
    // project file's are pruned when it keeps one, and those of untitled projects no longer open (no project's to list)
    // the newest N of each kind of them all.
    const std::map<QString, QJsonObject> index = readIndex(dir);
    struct Kept {
        QFileInfo fi;
        QDateTime time;
    };
    std::map<std::pair<bool, QString>, std::vector<Kept>> groups;  // (the open project's, kind)
    for (const QFileInfo& fi : QDir(dir).entryInfoList({"*.montage"}, QDir::Files)) {
        const auto it = index.find(fi.fileName());
        const QJsonObject* entry = it != index.end() ? &it->second : nullptr;
        const QString kind = entry ? entry->value("kind").toString(QStringLiteral("auto")) : QStringLiteral("auto");
        const bool ours = own || owner.owns(entry);
        if (!ours && entry && !entry->value("project").toString().isEmpty()) continue;  // (another project file's)
        groups[{ours, kind}].push_back({fi, versionTime(fi, entry)});
    }
    for (auto& [group, files] : groups) {
        if (group.second == QLatin1String("named")) continue;
        std::sort(files.begin(), files.end(), [](const Kept& a, const Kept& b) { return newerVersion(a.time, a.fi, b.time, b.fi); });
        for (size_t i = size_t(std::max(0, max)); i < files.size(); ++i) QFile::remove(files[i].fi.absoluteFilePath());
    }
    writeIndex(dir, index);
}

bool RecoveryManager::renameVersion(const QString& file, const QString& name) {
    writer_->finish();  // (the index is one of the files it writes)
    return rename(file, name, {state_->filePath(), untitledKey()});
}

bool RecoveryManager::rename(const QString& file, const QString& name, const Owner& owner) {
    const QFileInfo fi(file);
    std::map<QString, QJsonObject> index = readIndex(fi.absolutePath());
    QJsonObject& o = entryOf(index, fi, owner);
    if (!name.trimmed().isEmpty()) {
        o["name"] = name.trimmed();
        o["kind"] = QStringLiteral("named");  // a version with a name of its own is kept
    }
    writeIndex(fi.absolutePath(), index);
    return true;
}

bool RecoveryManager::restoreVersion(const QString& file, QString* error) {
    if (state_->readOnly()) {
        if (error) *error = tr("The project is open read-only");
        return false;
    }
    Project restored;
    std::string err;
    if (!loadProject(file.toStdString(), restored, &err)) {
        if (error) *error = QString::fromStdString(err);
        return false;
    }
    checkStereoMedia(restored);
    QDateTime when;
    for (const Version& v : versions())
        if (samePath(v.file, file)) when = v.time;
    if (!when.isValid()) when = QFileInfo(file).lastModified();
    const QString whenText = QLocale().toString(when, QLocale::ShortFormat);
    // The project as it is now is kept first, so restoring can itself be taken back from the history.
    saveVersionSoon(QStringLiteral("restore"), whenText);
    const Project& now = state_->project();
    // The playhead, marks and the sequence in view stay as they are; ids made since are not given out again.
    for (Sequence& s : restored.sequences)
        if (const Sequence* cur = now.findSequence(s.id)) s.playhead = cur->playhead, s.inPoint = cur->inPoint, s.outPoint = cur->outPoint;
    if (restored.findSequence(now.activeSequence)) restored.activeSequence = now.activeSequence;
    restored.nextId = std::max(restored.nextId, now.nextId);
    std::set<Id> had;
    for (const MediaItem& m : now.media) had.insert(m.id);
    if (!state_->edit(tr("Restore Version of %1").arg(whenText), [&restored](Project& p, Sequence&) {
            p = std::move(restored);
            return true;
        })) {
        if (error) *error = tr("The version could not be restored");
        return false;
    }
    for (const MediaItem& m : state_->project().media)
        if (!had.count(m.id) && m.hasAudio) state_->startAudioDecode(m);
    return true;
}

}  // namespace montage
