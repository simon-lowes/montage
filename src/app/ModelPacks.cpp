#include "ModelPacks.h"

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLocale>
#include <QLockFile>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProgressDialog>
#include <QStorageInfo>
#include <QThreadPool>
#include <QTimer>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>

#include "media/LensDatabase.h"
#include "media/Segmenter.h"
#include "media/DepthMap.h"
#include "media/VideoDepth.h"
#include "media/Matting.h"
#include "media/Inpaint.h"
#include "media/Faces.h"
#include "media/FaceMesh.h"
#include "media/Rife.h"
#include "media/TextToSpeech.h"
#include "media/VoiceClone.h"
#include "media/LipSync.h"
#include "media/MotionDeblur.h"
#include "media/SuperScale.h"
#include "media/SpeechEnhance.h"
#include "media/BandwidthExtension.h"
#include "media/MediaPool.h"
#include "audio/SpeechCleanup.h"
#include "WorkProgress.h"

namespace montage {

namespace {
QString megabytes(int64_t bytes) { return QLocale().toString(double(bytes) / 1e6, 'f', 0) + QStringLiteral(" MB"); }
QString sizeText(qint64 bytes) { return QLocale().formattedDataSize(bytes, bytes >= 1000000000 ? 1 : 0, QLocale::DataSizeSIFormat); }
}  // namespace

void DownloadRate::note(qint64 received, qint64 ms) {
    // (pieces close together kept as one, a fifth of a second long)
    if (at_.size() > 1 && at_.back().ms - at_[at_.size() - 2].ms < 200) at_.back() = {received, ms};
    else at_.push_back({received, ms});
    while (at_.size() > 2 && ms - at_[1].ms >= 10000) at_.pop_front();
}

double DownloadRate::perSecond() const {
    if (at_.size() < 2) return -1;
    const qint64 ms = at_.back().ms - at_.front().ms;
    return ms < 1000 ? -1 : double(at_.back().bytes - at_.front().bytes) * 1000 / double(ms);
}

QString downloadText(qint64 got, qint64 total, double perSecond) {
    const QLocale l;
    const auto size = [&](qint64 b) { return l.formattedDataSize(b, b >= 1000000000 ? 1 : 0, QLocale::DataSizeSIFormat); };
    const QString so = QObject::tr("%1 of %2").arg(size(got), total > 0 ? size(total) : QObject::tr("?"));
    if (perSecond < 0) return so;
    if (perSecond < 1) return QObject::tr("%1, waiting for the server").arg(so);
    const QString speed = l.formattedDataSize(qint64(perSecond), 1, QLocale::DataSizeSIFormat);
    if (total <= got) return QObject::tr("%1, %2/s").arg(so, speed);
    const double left = double(total - got) / perSecond;
    const QString time = left < 60 ? QObject::tr("about %n second(s) left", nullptr, std::max(1, int(std::ceil(left))))
                         : left < 3600 ? QObject::tr("about %n minute(s) left", nullptr, int(std::lround(left / 60)))
                                       : QObject::tr("about %n hour(s) left", nullptr, int(std::min(std::lround(left / 3600), 9999L)));
    return QObject::tr("%1, %2/s, %3").arg(so, speed, time);
}

DownloadMeter::DownloadMeter(QObject* parent) : QObject(parent), tick_(new QTimer(this)) {
    clock_.start();
    rate_.note(0, 0);
    connect(tick_, &QTimer::timeout, this, [this] {
        rate_.note(received_, clock_.elapsed());
        say();
    });
    tick_->start(1000);
}

void DownloadMeter::note(qint64 got, qint64 total, qint64 received) {
    got_ = got, total_ = total, received_ = received;
    checking_ = false;
    rate_.note(received, clock_.elapsed());
    if (clock_.elapsed() - saidAt_ >= 250) say();
}

void DownloadMeter::checking() {
    checking_ = true;
    say();
}

void DownloadMeter::say() {
    if (total_ <= 0 && got_ <= 0) return;  // (nothing has come yet)
    saidAt_ = clock_.elapsed();
    emit said(checking_ ? QObject::tr("%1, checking it").arg(downloadText(got_, total_, -1)) : downloadText(got_, total_, rate_.perSecond()));
}

ModelPackDownload::ModelPackDownload(const ModelPack& pack, QObject* parent)
    : QObject(parent), pack_(pack), net_(new QNetworkAccessManager(this)) {}

ModelPackDownload::~ModelPackDownload() {
    if (cancelCheck_) *cancelCheck_ = true;
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
        reply_->deleteLater();
    }
    // (what came is kept in the .part, for the next download to carry on from)
    if (file_ && file_->isOpen()) file_->close();
}

void ModelPackDownload::start() {
    index_ = 0;
    done_ = 0;
    received_ = 0;
    aborted_ = false;
    retried_ = false;
    offline_ = false;
    QMetaObject::invokeMethod(this, [this] { next(); }, Qt::QueuedConnection);
}

void ModelPackDownload::abort() {
    aborted_ = true;
    if (cancelCheck_) *cancelCheck_ = true;
    if (reply_) reply_->abort();
}

void ModelPackDownload::fail(const QString& error) {
    lock_.reset();
    emit finished(false, error);
}

namespace {

// The lock of a .part, held by the download that writes it. One left by a Montage that ended without letting go is
// taken over (at once on this computer; after an hour, from another one whose folder this is too).
std::unique_ptr<QLockFile> partLock(const QString& part) {
    auto lock = std::make_unique<QLockFile>(part + QStringLiteral(".lock"));
    lock->setStaleLockTime(60 * 60 * 1000);
    return lock;
}

}  // namespace

bool ModelPackDownload::underWay(const ModelPack& pack) {
    for (const ModelFile& f : pack.files) {
        const QString part = QString::fromStdString(pack.path(f)) + QStringLiteral(".part");
        if (!QFileInfo::exists(part)) continue;
        const auto lock = partLock(part);
        if (!lock->tryLock(0) && lock->error() == QLockFile::LockFailedError) return true;
    }
    return false;
}

void ModelPackDownload::noteWriteError() {
    const QString dir = QDir::toNativeSeparators(QString::fromStdString(pack_.directory()));
    writeError_ = file_->error() == QFileDevice::ResourceError
                      ? tr("The disk is full: there is no room in %1 for the rest of the %2. What was downloaded is kept, and the "
                           "download carries on from there when you try again.")
                            .arg(dir, QString::fromStdString(pack_.title))
                      : tr("Cannot write to %1 (%2). What was downloaded is kept, and the download carries on from there when you "
                           "try again.")
                            .arg(dir, file_->errorString());
}

bool ModelPackDownload::keep(const QByteArray& got) {
    // (what is on the disk stays an unbroken beginning of the file: nothing is written after a piece that was not)
    if (!writeError_.isEmpty() || tooLong_) return false;
    if (const qint64 whole = pack_.files[index_].bytes; whole > 0 && file_->size() + got.size() > whole) {
        tooLong_ = true;
        return false;
    }
    // (a disk that fills takes the part of a piece it has room for, and gives no reason; the next attempt, which puts
    // down nothing, says why. A small piece only goes into the file's buffer, and does the same at the flush.)
    for (qint64 at = 0; at < got.size();) {
        const qint64 put = file_->write(got.constData() + at, got.size() - at);
        if (put <= 0) {
            noteWriteError();
            return false;
        }
        at += put;
    }
    if (file_->flush() || file_->flush()) return true;
    noteWriteError();
    return false;
}

bool unreachable(int networkError) {
    switch (QNetworkReply::NetworkError(networkError)) {
        case QNetworkReply::ConnectionRefusedError:
        case QNetworkReply::HostNotFoundError:
        case QNetworkReply::TimeoutError:
        case QNetworkReply::TemporaryNetworkFailureError:
        case QNetworkReply::NetworkSessionFailedError:
        case QNetworkReply::UnknownNetworkError:
        case QNetworkReply::ProxyConnectionRefusedError:
        case QNetworkReply::ProxyNotFoundError:
        case QNetworkReply::ProxyTimeoutError:
            return true;
        default:
            return false;
    }
}

QString offlineError(const QString& what, const QUrl& from) {
    return QObject::tr("Montage could not reach %1 to download the %2: this computer seems to be offline. What was "
                       "downloaded is kept, and the download carries on from there once you are connected and try again.")
        .arg(from.host().isEmpty() ? from.toDisplayString() : from.host(), what);
}

void ModelPackDownload::next() {
    lock_.reset();
    if (aborted_) {
        fail({});
        return;
    }
    if (index_ >= pack_.files.size()) {
        emit finished(true, {});
        return;
    }
    // A file already in place (from an earlier, interrupted download) is kept only if its checksum matches.
    check(QString::fromStdString(pack_.path(pack_.files[index_])), [this](bool here) {
        if (here) fileDone();
        else fetch();
    });
}

namespace {

// The threads models are checked on: a pool of their own, as the shared one may be full of renders for hours. Never
// deleted: a check still reading as Montage closes is not waited for.
QThreadPool* checkThreads() {
    static QThreadPool* pool = [] {
        auto* p = new QThreadPool;
        p->setMaxThreadCount(4);
        return p;
    }();
    return pool;
}

}  // namespace

void ModelPackDownload::fileDone() {
    done_ += pack_.files[index_].bytes;
    ++index_;
    retried_ = false;
    offline_ = false;
    next();
}

void ModelPackDownload::check(const QString& path, std::function<void(bool)> then) {
    const ModelFile f = pack_.files[index_];
    // (known without reading it)
    if (const QFileInfo fi(path); !fi.exists() || fi.size() != f.bytes) {
        then(false);
        return;
    }
    cancelCheck_ = std::make_shared<std::atomic<bool>>(false);
    // (what hears of it may answer events: Cancel may be clicked, or the dialog this belongs to closed, before the check)
    const QPointer<ModelPackDownload> alive(this);
    emit progress(done_ + f.bytes, pack_.bytes());
    if (alive) emit checking();
    if (!alive) return;
    if (aborted_) {
        cancelCheck_.reset();
        fail({});
        return;
    }
    auto* watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher, then = std::move(then)] {
        const bool ok = watcher->result();
        watcher->deleteLater();
        cancelCheck_.reset();
        if (aborted_) fail({});
        else then(ok);
    });
    watcher->setFuture(QtConcurrent::run(checkThreads(), [path = path.toStdString(), f, cancel = cancelCheck_] { return modelFileVerified(path, f, cancel.get()); }));
}

void ModelPackDownload::fetch() {
    const auto& files = pack_.files;
    auto fileIn = [this](const ModelFile& f) { return QString::fromStdString(pack_.path(f)); };
    const ModelFile& f = files[index_];
    delete file_;
    file_ = new QFile(fileIn(f) + ".part", this);
    writeError_.clear();
    tooLong_ = false;
    const bool made = QDir().mkpath(QString::fromStdString(pack_.directory()));
    lock_ = partLock(file_->fileName());
    // (a folder that cannot be written is said below)
    if (!lock_->tryLock(0) && lock_->error() == QLockFile::LockFailedError) {
        fail(tr("The %1 is already being downloaded, here or by another Montage. Try again once that is done.").arg(QString::fromStdString(pack_.title)));
        return;
    }
    // An earlier download's part: carried on from where it stopped. One as long as the file is checked as it is (the
    // download stopped before it was renamed); one longer, or whole but not the file, is thrown away.
    const qint64 have = QFileInfo(file_->fileName()).size();
    if (have < f.bytes || f.bytes <= 0) {
        request(have, made);
        return;
    }
    check(file_->fileName(), [this, made, target = fileIn(f)](bool whole) {
        if (whole) {
            QFile::remove(target);
            if (QFile::rename(file_->fileName(), target)) {
                fileDone();
                return;
            }
        }
        QFile::remove(file_->fileName());
        request(0, made);
    });
}

void ModelPackDownload::request(qint64 have, bool made) {
    const auto& files = pack_.files;
    auto fileIn = [this](const ModelFile& f) { return QString::fromStdString(pack_.path(f)); };
    const ModelFile& f = files[index_];
    const QString dir = QString::fromStdString(pack_.directory());
    // Room for what is still to come, of this file and the ones after it.
    qint64 rest = f.bytes - have;
    for (size_t i = index_ + 1; i < files.size(); ++i)
        if (QFileInfo(fileIn(files[i])).size() != files[i].bytes)
            rest += std::max<qint64>(0, files[i].bytes - QFileInfo(fileIn(files[i]) + ".part").size());
    if (const qint64 room = QStorageInfo(dir).bytesAvailable(); made && room >= 0 && room < rest) {
        fail(tr("There is not enough room in %1 for the %2: %3 are still to come, and %4 are free.")
                 .arg(QDir::toNativeSeparators(dir), QString::fromStdString(pack_.title), sizeText(rest), sizeText(room)));
        return;
    }
    if (!made || !file_->open(QIODevice::WriteOnly | QIODevice::Append)) {
        fail(tr("Cannot write to %1").arg(QDir::toNativeSeparators(dir)));
        return;
    }
    offset_ = have;
    resumedFrom_ = 0;
    started_ = false;
    const QUrl url(QString::fromStdString(pack_.url(f)));
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Montage/" MONTAGE_VERSION));
    // (a connection that stops sending is given up after half a minute, and the part kept)
    req.setTransferTimeout(30000);
    if (offset_ > 0) req.setRawHeader("Range", "bytes=" + QByteArray::number(offset_) + "-");
    reply_ = net_->get(req);
    connect(reply_, &QNetworkReply::readyRead, this, [this] {
        if (!reply_ || !file_) return;
        if (!started_) begin();
        const QByteArray got = reply_->readAll();
        received_ += got.size();
        if (!refused_) {
            // (on disk as it comes: what a crash or a lost connection leaves is there to carry on from)
            if (!keep(got)) {
                reply_->abort();  // (nowhere to put the rest, or it is not the file's: not fetched)
                return;
            }
            // (said as it comes: the reply's own signal keeps back what comes within a tenth of a second of the last)
            emit progress(done_ + file_->size(), pack_.bytes());
        }
    });
    connect(reply_, &QNetworkReply::finished, this, [this, fileIn, url] {
        QNetworkReply* r = reply_;
        reply_ = nullptr;
        r->deleteLater();
        const ModelFile& f = pack_.files[index_];
        const QVariant status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute);
        if (!started_ && r->error() == QNetworkReply::NoError) begin();
        const QByteArray rest = r->isOpen() ? r->readAll() : QByteArray();  // (closed once aborted)
        if (started_ && !refused_) keep(rest);
        file_->close();
        if (writeError_.isEmpty() && file_->error() != QFileDevice::NoError) noteWriteError();
        const QString part = file_->fileName(), target = fileIn(f);
        QString err;
        if (!writeError_.isEmpty()) {
            fail(writeError_);  // (the part kept: it is a beginning of the file)
            return;
        }
        const QString damaged = tr("The downloaded %1 is damaged (its checksum does not match)").arg(QString::fromStdString(f.name));
        if (tooLong_) {  // (what is more than the file is not the file: not worth its end, nor keeping)
            QFile::remove(part);
            fail(damaged);
            return;
        }
        if (aborted_ || r->error() == QNetworkReply::OperationCanceledError) {
            fail({});  // (the part kept, to carry on from)
            return;
        }
        // A range the server cannot give (the part is not a beginning of this file): asked for again from nothing, once.
        if (status.isValid() && status.toInt() == 416 && !retried_) {
            QFile::remove(part);
            retried_ = true;
            next();
            return;
        }
        bool keepPart = false;
        if (r->error() != QNetworkReply::NoError && unreachable(r->error())) {
            err = offlineError(QString::fromStdString(pack_.title), url);
            offline_ = true;
            keepPart = true;
        } else if (r->error() == QNetworkReply::RemoteHostClosedError) {
            err = tr("The connection to %1 was lost. What was downloaded is kept, and the download carries on from there "
                     "when you try again.")
                      .arg(url.host().isEmpty() ? url.toDisplayString() : url.host());
            keepPart = true;
        } else if (status.isValid() && status.toInt() >= 400) {
            err = tr("The download failed (HTTP %1)").arg(status.toInt());
            keepPart = status.toInt() >= 500;  // (the server's trouble, not the part's)
        } else if (r->error() != QNetworkReply::NoError) {
            err = tr("The download failed: %1").arg(r->errorString());
            keepPart = QFileInfo(part).size() < f.bytes;
        } else if (QFileInfo(part).size() < f.bytes) {
            err = tr("The download of %1 stopped early. What was downloaded is kept, and the download carries on from there "
                     "when you try again.")
                      .arg(QString::fromStdString(f.name));
            keepPart = true;
        }
        if (!err.isEmpty()) {
            if (!keepPart || QFileInfo(part).size() == 0) QFile::remove(part);
            fail(err);
            return;
        }
        check(part, [this, part, target, damaged](bool whole) {
            QString err;
            if (!whole) err = damaged;
            else if (QFile::remove(target); !QFile::rename(part, target)) err = tr("Cannot save %1").arg(QDir::toNativeSeparators(target));
            if (err.isEmpty()) {
                fileDone();
                return;
            }
            QFile::remove(part);
            fail(err);
        });
    });
}

void ModelPackDownload::begin() {
    started_ = true;
    refused_ = false;
    if (!reply_) return;
    // (an error page is not the file: nothing of it is written, and the part is left as it was)
    if (const QVariant status = reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute); status.isValid() && status.toInt() >= 400) {
        refused_ = true;
        return;
    }
    if (offset_ == 0) return;
    // The rest of the file, from where the part ends: carried on. Anything else (the whole file again, from a server
    // that does not give ranges, or a file:// mirror): the part started again.
    const QVariant status = reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    const QByteArray range = reply_->rawHeader("Content-Range");
    const QByteArray expect = "bytes " + QByteArray::number(offset_) + "-";
    if (status.isValid() && status.toInt() == 206 && range.startsWith(expect)) {
        resumedFrom_ = offset_;
        return;
    }
    file_->resize(0);
    file_->seek(0);
    offset_ = 0;
}

bool ensureModelPack(QWidget* parent, const ModelPack& pack, const QString& title, const QString& why) {
    if (pack.installed()) return true;
    const auto answer = QMessageBox::question(
        parent, title, QObject::tr("%1 It is a one-time %2 download.\n\nDownload it now?").arg(why, megabytes(pack.bytes())),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes);
    if (answer != QMessageBox::Yes) return false;
    const QString name = QString::fromStdString(pack.title);
    QProgressDialog dlg(QObject::tr("Downloading the %1…").arg(name), QObject::tr("Cancel"), 0, 1000, parent);
    dlg.setWindowTitle(title);
    dlg.setWindowModality(Qt::WindowModal);
    dlg.setMinimumDuration(0);
    dlg.setAutoClose(false);
    dlg.setAutoReset(false);
    ModelPackDownload download(pack);
    QEventLoop loop;
    bool ok = false;
    QString error;
    DownloadMeter meter;
    QObject::connect(&download, &ModelPackDownload::progress, &dlg, [&dlg, &meter, &download](qint64 got, qint64 total) {
        if (total > 0) dlg.setValue(int(1000 * got / total));
        meter.note(got, total, download.received());
    });
    QObject::connect(&download, &ModelPackDownload::checking, &meter, &DownloadMeter::checking);
    QObject::connect(&meter, &DownloadMeter::said, &dlg, [&dlg, name](const QString& text) {
        dlg.setLabelText(QObject::tr("Downloading the %1: %2").arg(name, text));
    });
    QObject::connect(&dlg, &QProgressDialog::canceled, &download, &ModelPackDownload::abort);
    QObject::connect(&download, &ModelPackDownload::finished, &loop, [&](bool success, const QString& err) {
        ok = success;
        error = err;
        loop.quit();
    });
    download.start();
    loop.exec();
    dlg.disconnect();  // closing a progress dialog emits canceled()
    for (QTimer* t : dlg.findChildren<QTimer*>()) t->stop();
    dlg.close();
    if (!ok && !error.isEmpty()) QMessageBox::warning(parent, title, error);
    if (ok && pack.installed()) retryCleanupsMissingModels();  // (sound left as it was for want of it)
    return ok && pack.installed();
}

bool ensureObjectModel(QWidget* parent) {
    if (!segmenterAvailable()) {
        QMessageBox::information(parent, QObject::tr("Object Mask"),
                                 QObject::tr("This build of Montage cannot pick objects: it was built without ONNX Runtime."));
        return false;
    }
    return ensureModelPack(parent, objectModel(), QObject::tr("Object Mask"),
                           QObject::tr("Picking objects uses EdgeTAM, a segmentation model from Meta (Apache-2.0) that runs on this computer."));
}

bool ensureVoiceCloneModel(QWidget* parent) {
    if (!voiceCloneAvailable()) {
        QMessageBox::information(parent, QObject::tr("Cloned Voice"),
                                 QObject::tr("This build of Montage cannot clone voices: it was built without ONNX Runtime."));
        return false;
    }
    return ensureModelPack(parent, voiceCloneModel(), QObject::tr("Cloned Voice"),
                           QObject::tr("Speaking in a cloned voice uses Chatterbox Multilingual (Resemble AI, MIT), which runs on this "
                                       "computer. Only clone a voice with its owner's consent: every file it makes notes that it is "
                                       "generated, and from whose voice."));
}

bool ensureLipSyncModels(QWidget* parent) {
    const QString title = QObject::tr("Lip Sync");
    if (!lipSyncAvailable() || !faceSearchAvailable() || !faceMeshAvailable()) {
        QMessageBox::information(parent, title, QObject::tr("This build of Montage cannot use Lip Sync: it was built without ONNX Runtime."));
        return false;
    }
    if (!ensureModelPack(parent, faceModel(), title,
                         QObject::tr("Lip Sync finds faces with YuNet and SFace (MIT and Apache-2.0), which run on this computer.")))
        return false;
    if (!ensureModelPack(parent, faceMeshModel(), title,
                         QObject::tr("Lip Sync fits a mesh of 478 points to each face with MediaPipe's Face Mesh V2 (Apache-2.0), "
                                     "which runs on this computer.")))
        return false;
    return ensureModelPack(parent, lipSyncModel(), title,
                           QObject::tr("Lip Sync redraws the speaker's mouth to say another track's sound (a dub) with MuseTalk 1.5 "
                                       "(MIT), whisper-tiny (Apache-2.0) and sd-vae-ft-mse (MIT), which run on this computer. "
                                       "Signed exports' Content Credentials name it as AI-generated. It takes about 4 s a frame "
                                       "on four cores, so the monitors show it once the frames are rendered (Sequence › Render In to Out); "
                                       "exports always include it."));
}

bool ensureEffectModel(QWidget* parent, const std::string& type) {
    if (type == "lens_correction") {
        if (lensfunDatabaseFound()) return true;
        const bool ok = ensureModelPack(parent, lensDatabasePack(), QObject::tr("Lens Correction"),
                                        QObject::tr("Lens Correction uses lensfun's database of lens profiles (CC BY-SA 3.0)."));
        reloadLensDatabase();
        // (Lenses the user calibrated serve without it.)
        return (ok || lensDatabase()) && lensDatabase();
    }
    if (type == "super_scale") {
        if (!upscalerAvailable()) {
            QMessageBox::information(parent, QObject::tr("Super Scale"),
                                     QObject::tr("This build of Montage cannot use Super Scale: it was built without ONNX Runtime."));
            return false;
        }
        return ensureModelPack(parent, upscaleModel(), QObject::tr("Super Scale"),
                               QObject::tr("Super Scale uses Real-ESRGAN (BSD-3-Clause), an image model that runs on this computer."));
    }
    if (type == "motion_deblur") {
        if (!deblurAvailable()) {
            QMessageBox::information(parent, QObject::tr("Motion Deblur"),
                                     QObject::tr("This build of Montage cannot use Motion Deblur: it was built without ONNX Runtime."));
            return false;
        }
        return ensureModelPack(parent, deblurModel(), QObject::tr("Motion Deblur"),
                               QObject::tr("Motion Deblur uses NAFNet (MIT, trained on the GoPro dataset, CC BY 4.0), an image model that "
                                           "runs on this computer. It takes seconds a frame, so the monitors show it once the frames are rendered "
                                           "(Sequence › Render In to Out); exports always include it."));
    }
    if (type == "depth_blur" || type == "depth_fog" || type == "depth_map" || type == "relight" || type == "mask.depth") {
        if (!depthAvailable()) {
            QMessageBox::information(parent, QObject::tr("Depth"),
                                     QObject::tr("This build of Montage cannot see depth: it was built without ONNX Runtime."));
            return false;
        }
        return ensureModelPack(parent, depthModel(), QObject::tr("Depth"),
                               QObject::tr("Depth effects use Depth Anything V2 Small (Apache-2.0), a model that works out how near each "
                                           "part of the picture is. It runs on this computer."));
    }
    if (type == "video_depth") {
        if (!videoDepthAvailable()) {
            QMessageBox::information(parent, QObject::tr("Steady Depth"),
                                     QObject::tr("This build of Montage cannot see depth: it was built without ONNX Runtime."));
            return false;
        }
        return ensureModelPack(parent, videoDepthModel(), QObject::tr("Steady Depth"),
                               QObject::tr("Steady depth uses Video Depth Anything Small (Apache-2.0), a model that works out how near "
                                           "each part of the picture is from 32 frames at a time, so depth holds still as the camera moves. "
                                           "It runs on this computer; a clip is analysed once and kept."));
    }
    if (type == "object_removal") {
        if (!inpaintAvailable()) {
            QMessageBox::information(parent, QObject::tr("Object Removal"),
                                     QObject::tr("This build of Montage cannot remove objects: it was built without ONNX Runtime."));
            return false;
        }
        return ensureModelPack(parent, inpaintModel(), QObject::tr("Object Removal"),
                               QObject::tr("Object Removal fills what you mask with LaMa (Apache-2.0), an inpainting model that runs on "
                                           "this computer."));
    }
    if (type == "face_refine" || type == "blemish_remover" || type == "redact_faces" || type == "focus.face") {
        const QString title = type == "redact_faces" ? QObject::tr("Redact Faces")
                              : type == "focus.face" ? QObject::tr("Nearest Face")
                                                     : QObject::tr("Face Refinement");
        if (!faceSearchAvailable()) {
            QMessageBox::information(parent, title, QObject::tr("This build of Montage cannot find faces: it was built without ONNX Runtime."));
            return false;
        }
        return ensureModelPack(parent, faceModel(), title,
                               QObject::tr("Face Refinement, Blemish Remover, Redact Faces and Lens Blur's Nearest Face find faces with "
                                           "YuNet and SFace (MIT and Apache-2.0), which run on this computer. Without them no face "
                                           "is found."));
    }
    if (type == "face_shape" || type == "look_at_lens") {
        const QString title = type == "face_shape" ? QObject::tr("Face Shape") : QObject::tr("Look at Lens");
        if (!faceSearchAvailable() || !faceMeshAvailable()) {
            QMessageBox::information(parent, title, QObject::tr("This build of Montage cannot find faces: it was built without ONNX Runtime."));
            return false;
        }
        if (!ensureModelPack(parent, faceModel(), title,
                             QObject::tr("%1 finds faces with YuNet and SFace (MIT and Apache-2.0), which run on this computer.").arg(title)))
            return false;
        return ensureModelPack(parent, faceMeshModel(), title,
                               QObject::tr("%1 fits a mesh of 478 points (the irises with it) to each face with MediaPipe's "
                                           "Face Mesh V2 (Apache-2.0), which runs on this computer.")
                                   .arg(title));
    }
    if (type == "lip_sync") {
        const QString title = QObject::tr("Lip Sync");
        const auto answer = QMessageBox::question(
            parent, title,
            QObject::tr("Lip Sync redraws the mouth of the person shown to say what another track says. Do you have their consent?"),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes) return false;
        return ensureLipSyncModels(parent);
    }
    if (type == "remove_background" || type == "mask.people" || type == "behind_people") {
        if (!mattingAvailable()) {
            QMessageBox::information(parent, QObject::tr("Remove Background"),
                                     QObject::tr("This build of Montage cannot find people: it was built without ONNX Runtime."));
            return false;
        }
        return ensureModelPack(parent, mattingModel(), QObject::tr("Remove Background"),
                               QObject::tr("Cutting people out uses MODNet (Apache-2.0), a portrait matting model that runs on this computer."));
    }
    if (type == "tts") {
        if (!ttsAvailable()) return false;
        return ensureModelPack(parent, ttsModel(), QObject::tr("Generate Voiceover"),
                               QObject::tr("Voiceovers from text use Kokoro (Apache-2.0), which runs on this computer."));
    }
    if (type == "rife") {
        if (!rifeAvailable()) {
            QMessageBox::information(parent, QObject::tr("AI Frames"),
                                     QObject::tr("This build of Montage cannot make AI frames: it was built without ONNX Runtime."));
            return false;
        }
        return ensureModelPack(parent, rifeModel(), QObject::tr("AI Frames"),
                               QObject::tr("AI frames for slow motion use RIFE 4.26 (MIT), downloaded from its authors' release. "
                                           "It runs on this computer."));
    }
    if (type == "bandwidth_extension") {
        if (bandwidthExtensionAvailable()) return true;  // (its models depend on the clip: ensureBandwidthModels)
        QMessageBox::information(parent, QObject::tr("Bandwidth Extension"),
                                 QObject::tr("This build of Montage cannot restore speech: it was built without ONNX Runtime."));
        return false;
    }
    if (type != "enhance_speech") return true;
    if (!speechEnhancerAvailable()) {
        QMessageBox::information(parent, QObject::tr("Enhance Speech"),
                                 QObject::tr("This build of Montage cannot enhance speech: it was built without ONNX Runtime."));
        return false;
    }
    return ensureModelPack(parent, speechModel(), QObject::tr("Enhance Speech"),
                           QObject::tr("Enhance Speech uses DeepFilterNet3 (MIT or Apache-2.0), a speech model that runs on this computer."));
}

bool ensureBandwidthModels(QWidget* parent, const Project& p, const Sequence& s, const Clip& c) {
    const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
    if (!m || m->path.empty() || !bandwidthExtensionAvailable()) return true;
    const Effect* e = nullptr;
    for (const Effect& x : c.effects)
        if (x.type == "bandwidth_extension") e = &x;
    Effect probe;
    probe.type = "bandwidth_extension";
    if (!bandwidthExtensionApplies(e ? *e : probe, c)) return true;  // (a Music or Effects clip is left alone)
    // (The clip's sound as it plays, and where its speech stops: a long recording takes a while, so off this thread.)
    struct Found {
        bool sound = false, cancelled = false;
        BweResult plan;
    };
    const std::string key = audioKey(m->path, c.channels);
    const int rate = s.sampleRate;
    const double cutoff = e ? e->p("cutoff_hz", 0, 0) : 0;
    const Found found = withProgress<Found>(parent, QObject::tr("Finding where the speech stops…"), [=](const auto& progress) {
        Found f;
        const AudioBufferPtr sound = MediaPool::instance().audio(key, rate);
        if (!progress(0.5, QString())) return f.cancelled = true, f;
        if (!sound) return f;
        f.sound = true;
        f.plan = bandwidthPlanFor(*sound, cutoff);
        f.cancelled = !progress(1, QString());
        return f;
    });
    if (found.cancelled) return false;
    if (!found.sound) return true;
    const BweResult& plan = found.plan;
    for (const BweCheckpoint& k : plan.plan)
        if (!ensureModelPack(parent, bweModel(k), QObject::tr("Bandwidth Extension"),
                             QObject::tr("The speech in this clip stops at %1 kHz. Bandwidth Extension rebuilds what is above with "
                                         "AP-BWE (MIT), which runs on this computer, using its %2 to %3 kHz model.")
                                 .arg(plan.cutoff / 1000, 0, 'f', 1)
                                 .arg(k.low / 1000)
                                 .arg(k.high / 1000)))
            return false;
    return true;
}

}  // namespace montage
