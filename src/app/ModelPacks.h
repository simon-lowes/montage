// Montage — getting a downloadable model (media/ModelFiles.h) onto the
// machine: asked for once, downloaded with progress, each file checked
// against its SHA-256 before it is used.
#pragma once

#include <QObject>
#include <QString>
#include <QUrl>
#include <cstdint>
#include <string>

#include "core/Model.h"
#include "media/ModelFiles.h"

class QWidget;
class QFile;
class QNetworkAccessManager;
class QNetworkReply;

namespace montage {

// Downloads every file of a model pack that is missing, one after another. A file is written to <name>.part and kept
// only once its SHA-256 matches. A download that stops (Stop, the connection lost, Montage quit) keeps its .part, and
// the next one carries on from there: the server is asked for the rest (an HTTP range), and a server that sends the
// whole file again is taken from the start. A part that cannot be the file (longer than it, or not matching once
// whole) is thrown away and the file fetched again. Where the server cannot be reached the error says the computer
// seems to be offline (offlineError).
class ModelPackDownload : public QObject {
    Q_OBJECT
public:
    explicit ModelPackDownload(const ModelPack& pack, QObject* parent = nullptr);
    ~ModelPackDownload() override;
    void start();
    void abort();

    // Bytes of the current file taken from an earlier download's .part (0 when it started from nothing).
    qint64 resumedFrom() const { return resumedFrom_; }
    // The server could not be reached at all (the error is offlineError's).
    bool offline() const { return offline_; }

signals:
    void progress(qint64 received, qint64 total);
    void finished(bool ok, const QString& error);

private:
    void next();
    void fail(const QString& error);
    void begin();  // the reply's first answer: carry on the part, or start it again

    ModelPack pack_;
    QNetworkAccessManager* net_;
    QNetworkReply* reply_ = nullptr;
    QFile* file_ = nullptr;
    size_t index_ = 0;
    qint64 done_ = 0;    // bytes of the files already finished
    qint64 offset_ = 0;  // bytes of the current file already in its .part when it was asked for
    qint64 resumedFrom_ = 0;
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
