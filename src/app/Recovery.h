// Montage — crash safety: live recovery saves, rolling snapshots and
// detection of sessions that did not exit cleanly.
//
// Each running editor owns a session folder under the recovery directory:
//   lock            QLockFile held for the whole session
//   session.json    project path, whether it has unsaved changes, plugin use
//   recovery.montage  the project as of the last edit (debounced live save)
// A clean exit deletes the folder. A folder whose lock can be taken at startup
// belongs to a session that crashed (or was killed).
//
// Snapshots: every few minutes of editing, a timestamped copy goes to
// snapshots/<project>/, keeping the newest N.
//
// Project history (File › Project History, app/ProjectHistoryDialog.h) is built on those snapshots: each save keeps
// a version too, the editor can keep one under a name of their own, and restoring one first keeps the project as it
// was. A saved project's saves, named versions and versions kept before a restore go in a folder beside its file
// ("<project> History"), so they move with the project to another folder or computer; where that folder cannot be
// made or written (a read-only volume, a name taken by a file), and for an untitled project, they go to the recovery
// folder's snapshots/<project>/ instead, as the auto-saves of unsaved work always do. Each folder's versions.json says
// what each file is (a file it does not name is an auto-save); the history lists both folders together.
//
// The auto-saves and the versions are written on another thread, the one that writes the project (EditorState::writer),
// each from a copy of the project taken when it was asked for, in the order asked. What asks for the versions waits for
// those being written. The recovery copy has a thread of its own, so that it is written while a save is held up (a
// network drive that stopped answering); of copies still waiting only the newest is written.
#pragma once

#include <QDateTime>
#include <QFileInfo>
#include <QJsonObject>
#include <QLockFile>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace montage {

class EditorState;
class ProjectWriter;
struct Project;

class RecoveryManager : public QObject {
    Q_OBJECT
public:
    struct Session {
        QString dir;           // session folder
        QString projectPath;   // empty for an untitled project
        QString projectName;
        QString recoveryFile;  // empty if nothing unsaved
        QDateTime lastSave;
        bool pluginsUsed = false;
        bool newer = false;    // its unsaved work is a newer Montage's (core/ProjectCompat.h)
    };

    // `baseDir` empty = the user's app data folder (or $MONTAGE_RECOVERY_DIR).
    explicit RecoveryManager(EditorState* state, const QString& baseDir = QString(), QObject* parent = nullptr);
    ~RecoveryManager() override;

    QString baseDir() const { return base_; }
    // Sessions that ended without a clean exit, newest first. Call before
    // beginSession() at startup; their locks are taken over (and released).
    std::vector<Session> crashedSessions();
    // Loads a crashed session's unsaved work into the editor, keeping the
    // original project path and marking it modified. Removes the session, unless a newer Montage's: this build opens
    // that without what it does not know, so the whole of it is left for the newer one.
    bool recover(const Session& s, QString* error = nullptr);
    void discard(const Session& s);

    void beginSession();
    // Clean exit: the session folder (and its recovery copy) is removed.
    void endSession();
    // Simulates a crash for tests: releases the lock and leaves the folder.
    void abandonSession();

    void setLiveSaveDelay(int ms) { live_.setInterval(ms); }
    void setSnapshotInterval(int ms) { snapshotInterval_ = ms; }
    void setMaxSnapshots(int n) { maxSnapshots_ = n; }
    QString snapshotDir(const QString& projectName) const;
    QStringList snapshots(const QString& projectName) const;  // newest first
    // Writes the live recovery copy now (and a snapshot if one is due), and waits for it.
    void saveNow();
    // The same in the background, as the session does by itself a second after an edit.
    void saveSoon();
    // The live recovery copy alone, now, whatever is being saved; waits for the copy, not for the save. (For a save
    // that takes long while the window waits for it: what it was to keep is kept here.)
    void copyNow();
    // Writes the live recovery copies.
    const std::shared_ptr<ProjectWriter>& copies() const { return copies_; }

    // ---- Project history ----
    struct Version {
        QString file;         // the saved copy (.montage)
        QString kind;         // "auto" (every few minutes), "saved" (on each save), "named", "restore" (before a restore)
        QString name;         // a named version's name; for "restore", the version restored over it
        QDateTime time;
        QString projectPath;  // the project file it was a version of ("" when untitled or not known)
        QString fallback;     // why it is in the recovery folder instead of beside its project ("" when it belongs where it is)
    };
    // The kind as the editor reads it ("Auto-save", "Saved", "Named", "Before restoring").
    static QString kindText(const QString& kind);
    // The open project's versions, newest first (versions of another project file of the same name are left out).
    QList<Version> versions() const;
    QList<Version> versions(const QString& projectName, const QString& projectPath) const;
    // The folder beside a project file where its history is kept ("<folder>/<project> History").
    static QString besideDir(const QString& projectPath);
    // Where the open project's next saved or named version goes: beside it, or the recovery folder's (untitled, or
    // the folder beside it could not be written the last time).
    QString historyDir() const;
    // Why the open project's last version went to the recovery folder instead of beside it ("" when it did not); also
    // one kept before Montage was last started.
    QString historyFallback() const;
    // Keeps the open project as it is now as a version; its file, or "" when it is the same as the newest version
    // (nothing is written) or writing failed (`error`).
    QString saveVersion(const QString& kind, const QString& name = QString(), QString* error = nullptr);
    // The same in the background, its file (or "") and why not told when it is kept.
    using VersionKept = std::function<void(const QString& file, const QString& error)>;
    void saveVersionSoon(const QString& kind, const QString& name = QString(), VersionKept kept = {});
    // Brings `file` back as the open project in one undo step ("Restore Version of …"), the project as it was kept as
    // a version first, the playhead, marks and the sequence in view as they are.
    bool restoreVersion(const QString& file, QString* error = nullptr);
    bool renameVersion(const QString& file, const QString& name);
    void setVersionOnSave(bool on) { versionOnSave_ = on; }

private:
    QJsonObject sessionInfo() const;
    // The live recovery copy (or none, with nothing unsaved): `project` is written, or a copy taken here.
    void copySoon(std::shared_ptr<const Project> project = {});
    // Whose versions are meant: a project's file, or while it has none its own key.
    struct Owner {
        QString path, untitled;
        // Whether a version (its index entry, null when the index names none) is this project's.
        bool owns(const QJsonObject* entry) const;
    };
    // A version to be kept: what it is, of which project, and where; all the writer needs of this session.
    struct Keep;
    // (`time`: when it was the project, now when not given)
    std::shared_ptr<Keep> keepOf(const QString& kind, const QString& name, std::shared_ptr<const Project> project, const QDateTime& time = {}) const;
    void keepSoon(const std::shared_ptr<Keep>& keep, VersionKept kept);
    // Writes it (on the writer's thread): the file kept as it, or why not.
    static void write(Keep& keep);
    static QList<Version> list(const QString& besideDir, const QString& recoveryDir, const Owner& owner);
    static bool rename(const QString& file, const QString& name, const Owner& owner);
    // A version's entry in its folder's index, made as the open project's auto-save where it has none.
    static QJsonObject& entryOf(std::map<QString, QJsonObject>& index, const QFileInfo& version, const Owner& owner);
    // `own`: the folder beside the project, every version in it the project's.
    static void prune(const QString& dir, bool own, const Owner& owner, int max);
    // The open project's own key while it is open, for versions kept while it is untitled (an untitled project's are
    // its own only).
    QString untitledKey() const;

    EditorState* state_;
    std::shared_ptr<ProjectWriter> writer_;  // (the state's, which may go before this does)
    std::shared_ptr<ProjectWriter> copies_;  // the live recovery copy's own
    QString base_;
    QString sessionDir_;
    std::unique_ptr<QLockFile> lock_;
    QTimer live_;
    int snapshotInterval_ = 5 * 60 * 1000;
    int maxSnapshots_ = 20;
    QDateTime lastSnapshot_;
    bool dirtySinceSnapshot_ = false;
    bool versionOnSave_ = true;
    // The project file whose last version it is known where it went, and why not beside it ("" where it is beside it).
    mutable QString fallbackPath_, fallback_;
    mutable QString untitledKey_;
    mutable uint64_t untitledGeneration_ = 0;
};

}  // namespace montage
