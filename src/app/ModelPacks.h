// Montage — getting a downloadable model (media/ModelFiles.h) onto the
// machine: asked for once, downloaded with progress, each file checked
// against its SHA-256 before it is used.
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QUrl>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>

#include "core/Model.h"
#include "media/ModelFiles.h"

class QWidget;
class QFile;
class QLockFile;
class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace montage {

// How fast a download is going: over its last ten seconds, so it follows the connection without jumping about.
class DownloadRate {
public:
    // `received` bytes have come so far, `ms` milliseconds after the download began.
    void note(qint64 received, qint64 ms);
    // Bytes a second as of the last note; -1 until it has gone on for a second.
    double perSecond() const;

private:
    struct At {
        qint64 bytes, ms;
    };
    std::deque<At> at_;
};
// "3 MB of 148 MB, 2.4 MB/s, about 1 minute left"; the size alone before the speed is known (perSecond < 0), and
// "waiting for the server" while nothing comes (0).
QString downloadText(qint64 got, qint64 total, double perSecond);

// Says how a download is going (downloadText) as it goes on: a few times a second at the most, and every second while
// nothing comes.
class DownloadMeter : public QObject {
    Q_OBJECT
public:
    explicit DownloadMeter(QObject* parent = nullptr);
    // `got` of `total` bytes are here, `received` of them since this download began (the rest an earlier one left).
    void note(qint64 got, qint64 total, qint64 received);
    // What came is being checked, until the next note: said instead of the speed.
    void checking();

signals:
    void said(const QString& text);

private:
    void say();

    DownloadRate rate_;
    QElapsedTimer clock_;
    QTimer* tick_;
    qint64 got_ = 0, total_ = 0, received_ = 0, saidAt_ = -1000;
    bool checking_ = false;
};

// Downloads every file of a model pack that is missing, one after another. A file is written to <name>.part and kept
// only once its SHA-256 matches. A download that stops (Stop, the connection lost, Montage quit) keeps its .part, and
// the next one carries on from there: the server is asked for the rest (an HTTP range), and a server that sends the
// whole file again is taken from the start. A part that cannot be the file (longer than it, or not matching once
// whole) is thrown away and the file fetched again. Where the server cannot be reached the error says the computer
// seems to be offline (offlineError). A disk without room for what is still to come is said before anything is fetched,
// and one that fills on the way stops the download there, the part kept. One download at a time writes a .part, whoever
// asked for it (the model manager, a feature's own question, another Montage): a lock file beside it says it is taken.
// Files are checked on a thread of their own (checking says when), so the window is never held: a large one takes
// seconds. More than the file's size is never written: a server that sends more is sending something else.
class ModelPackDownload : public QObject {
    Q_OBJECT
public:
    explicit ModelPackDownload(const ModelPack& pack, QObject* parent = nullptr);
    ~ModelPackDownload() override;
    void start();
    void abort();

    // Bytes of the current file taken from an earlier download's .part (0 when it started from nothing).
    qint64 resumedFrom() const { return resumedFrom_; }
    // Bytes that have come from the server since start().
    qint64 received() const { return received_; }
    // The server could not be reached at all (the error is offlineError's).
    bool offline() const { return offline_; }
    // A connection that sends nothing for this long is given up, the part kept, and the error says so (shorter in tests).
    static inline int patienceMs = 30000;
    // Whether a file of `pack` is being downloaded now, by this Montage or another.
    static bool underWay(const ModelPack& pack);

signals:
    void progress(qint64 received, qint64 total);
    // A whole file's checksum is being checked; progress was emitted before it, with the file counted as here.
    void checking();
    void finished(bool ok, const QString& error);

private:
    void next();
    void fetch();                             // the current file: from its .part, or the server
    void request(qint64 have, bool made);  // ... asked of the server from `have` on (`made`: its folder is there)
    void fileDone();
    // Checks `path` against the current file's checksum off this thread, then calls `then`; not once aborted (that ends
    // the download with what is there kept).
    void check(const QString& path, std::function<void(bool)> then);
    void fail(const QString& error);
    void begin();  // the reply's first answer: carry on the part, or start it again
    bool keep(const QByteArray& got);  // writes it to the part; once that fails nothing more is written (writeError_)
    void noteWriteError();

    ModelPack pack_;
    QNetworkAccessManager* net_;
    QNetworkReply* reply_ = nullptr;
    QFile* file_ = nullptr;
    std::unique_ptr<QLockFile> lock_;  // the current .part is this download's
    QString writeError_;               // why the part could not be written
    std::shared_ptr<std::atomic<bool>> cancelCheck_;  // while a file is being checked
    bool tooLong_ = false;  // the server sent more than the file's size
    size_t index_ = 0;
    qint64 done_ = 0;    // bytes of the files already finished
    qint64 offset_ = 0;  // bytes of the current file already in its .part when it was asked for
    qint64 resumedFrom_ = 0;
    qint64 received_ = 0;
    bool started_ = false;  // the current reply's first answer seen
    bool refused_ = false;  // ... and it was an error page, not the file
    bool retried_ = false;  // the current file asked for again from nothing
    bool aborted_ = false;
    bool offline_ = false;
};

// Whether a download's error means the server could not be reached at all (no network, the name not found, the
// connection refused or timed out), and the sentence that says so plainly, naming what was being fetched and from where.
bool unreachable(int networkError);
QString offlineError(const QString& what, const QUrl& from);

// True when `pack` is ready, after asking (with `why`, a sentence on what it
// is for) and downloading it if needed. Blocks in a local event loop.
bool ensureModelPack(QWidget* parent, const ModelPack& pack, const QString& title, const QString& why);
// The object model, after checking that this build can run it.
bool ensureObjectModel(QWidget* parent);
// The voice cloning model (media/VoiceClone.h), after checking that this build can run it.
bool ensureVoiceCloneModel(QWidget* parent);
// True when effects of `type` can run: no model needed, or theirs is ready
// (asking and downloading if needed, e.g. Enhance Speech).
bool ensureEffectModel(QWidget* parent, const std::string& type);
// Bandwidth Extension's models for the clip's sound: its cut-off found (decoding it if need be) and the checkpoints
// that restore it downloaded if missing, after asking. True when they are ready (or nothing is missing).
bool ensureBandwidthModels(QWidget* parent, const Project& p, const Sequence& s, const Clip& c);
// Lip Sync's models (faces, face mesh, MuseTalk), each downloaded if missing after asking; the caller has the consent of
// the person shown (ensureEffectModel("lip_sync") asks for it first).
bool ensureLipSyncModels(QWidget* parent);

}  // namespace montage
