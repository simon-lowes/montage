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
#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QLockFile>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <memory>
#include <vector>

namespace montage {

class EditorState;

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
    };

    // `baseDir` empty = the user's app data folder (or $MONTAGE_RECOVERY_DIR).
    explicit RecoveryManager(EditorState* state, const QString& baseDir = QString(), QObject* parent = nullptr);
    ~RecoveryManager() override;

    QString baseDir() const { return base_; }
    // Sessions that ended without a clean exit, newest first. Call before
    // beginSession() at startup; their locks are taken over (and released).
    std::vector<Session> crashedSessions();
    // Loads a crashed session's unsaved work into the editor, keeping the
    // original project path and marking it modified. Removes the session.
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
    // Writes the live recovery copy now (and a snapshot if one is due).
    void saveNow();

    // ---- Project history ----
    struct Version {
        QString file;         // the saved copy (.montage)
        QString kind;         // "auto" (every few minutes), "saved" (on each save), "named", "restore" (before a restore)
        QString name;         // a named version's name; for "restore", the version restored over it
        QDateTime time;
        QString projectPath;  // the project file it was a version of ("" when untitled or not known)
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
    // Why the open project's last version went to the recovery folder instead of beside it ("" when it did not).
    QString historyFallback() const;
    // Keeps the open project as it is now as a version; its file, or "" when it is the same as the newest version
    // (nothing is written) or writing failed (`error`).
    QString saveVersion(const QString& kind, const QString& name = QString(), QString* error = nullptr);
    // Brings `file` back as the open project in one undo step ("Restore Version of …"), the project as it was kept as
    // a version first, the playhead, marks and the sequence in view as they are.
    bool restoreVersion(const QString& file, QString* error = nullptr);
    bool renameVersion(const QString& file, const QString& name);
    void setVersionOnSave(bool on) { versionOnSave_ = on; }

private:
    void writeSessionInfo();
    void takeSnapshot();
    QString writeVersion(const QString& kind, const QString& name, QString* error);
    // `own`: the folder beside the project, every version in it the project's.
    void prune(const QString& dir, bool own);
    // The open project's own key while it is open, for versions kept while it is untitled (an untitled project's are
    // its own only).
    QString untitledKey() const;
    // Whether a version (its index entry, null when the index names none) is the open project's (at `projectPath`).
    bool ownsVersion(const QJsonObject* entry, const QString& projectPath) const;

    EditorState* state_;
    QString base_;
    QString sessionDir_;
    std::unique_ptr<QLockFile> lock_;
    QTimer live_;
    int snapshotInterval_ = 5 * 60 * 1000;
    int maxSnapshots_ = 20;
    QDateTime lastSnapshot_;
    bool dirtySinceSnapshot_ = false;
    bool versionOnSave_ = true;
    uint64_t generation_ = 0;  // the project open when the file state last changed (EditorState::projectGeneration)
    QString fallbackPath_, fallback_;  // the project file whose versions last could not be kept beside it, and why
    mutable QString untitledKey_;
    mutable uint64_t untitledGeneration_ = 0;
};

}  // namespace montage
