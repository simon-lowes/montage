#include "TranscribeDialog.h"
#include "Language.h"
#include "Settings.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <atomic>
#include <memory>

#include "AnalysisTasks.h"
#include "EditorState.h"
#include "ModelPacks.h"
#include "media/Diarizer.h"

namespace montage {

// ---- Model download ---------------------------------------------------------

ModelDownload::ModelDownload(QObject* parent) : QObject(parent), net_(new QNetworkAccessManager(this)) {}

ModelDownload::~ModelDownload() {
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
        reply_->deleteLater();
    }
    if (file_ && file_->isOpen()) {
        file_->close();
        file_->remove();
    }
}

void ModelDownload::start(const std::string& model) {
    if (reply_) return;
    const QString dir = QString::fromStdString(whisperModelsDirectory());
    target_ = dir + "/ggml-" + QString::fromStdString(model) + ".bin";
    delete file_;
    file_ = new QFile(target_ + ".part", this);
    if (!QDir().mkpath(dir) || !file_->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        const QString err = tr("Cannot write to %1").arg(QDir::toNativeSeparators(dir));
        QMetaObject::invokeMethod(this, [this, err] { done(false, err); }, Qt::QueuedConnection);
        return;
    }
    QNetworkRequest req(QUrl(QString::fromStdString(whisperModelUrl(model))));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Montage/" MONTAGE_VERSION));
    reply_ = net_->get(req);
    connect(reply_, &QNetworkReply::readyRead, this, [this] {
        if (reply_ && file_) file_->write(reply_->readAll());
    });
    connect(reply_, &QNetworkReply::downloadProgress, this, &ModelDownload::progress);
    connect(reply_, &QNetworkReply::finished, this, [this] {
        QNetworkReply* r = reply_;
        reply_ = nullptr;
        r->deleteLater();
        file_->write(r->readAll());
        file_->close();
        const QString part = file_->fileName();
        const bool aborted = r->error() == QNetworkReply::OperationCanceledError;
        const QVariant status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute);
        QString err;
        if (aborted) {
            // Cancelled: no message.
        } else if (r->error() != QNetworkReply::NoError) {
            err = tr("The download failed: %1").arg(r->errorString());
        } else if (status.isValid() && status.toInt() >= 400) {
            err = tr("The download failed (HTTP %1)").arg(status.toInt());
        } else if (!isWhisperModelFile(part.toStdString())) {
            err = tr("The downloaded file is not a speech model");
        } else {
            QFile::remove(target_);
            if (!QFile::rename(part, target_)) err = tr("Cannot save %1").arg(QDir::toNativeSeparators(target_));
        }
        if (aborted || !err.isEmpty()) QFile::remove(part);
        done(!aborted && err.isEmpty(), err);
    });
}

void ModelDownload::abort() {
    if (reply_) reply_->abort();
}

void ModelDownload::done(bool ok, const QString& error) { emit finished(ok, error); }

// ---- Options dialog ---------------------------------------------------------

namespace {

QString megabytes(int64_t bytes) { return QLocale().toString(double(bytes) / 1e6, 'f', 0) + QStringLiteral(" MB"); }

const WhisperModel* modelNamed(const std::string& name) {
    for (const auto& m : whisperModels())
        if (m.name == name) return &m;
    return nullptr;
}

}  // namespace

TranscribeDialog::TranscribeDialog(int mediaCount, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Transcribe"));
    auto* lay = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Turn the speech in %n clip(s) into a word-timed transcript, for captions and search. "
                                "It runs on this computer; nothing is uploaded.",
                                "", mediaCount),
                             this);
    intro->setWordWrap(true);
    lay->addWidget(intro);
    auto* form = new QFormLayout;
    model_ = new QComboBox(this);
    QSettings settings = appSettings();
    const QString english = QLocale::system().language() == QLocale::English ? "base.en" : "base";
    const QString chosen = settings.value("transcribe/model", english).toString();
    for (const auto& m : whisperModels()) {
        const bool have = !whisperModelPath(m.name).empty();
        model_->addItem(have ? tr("%1 (downloaded)").arg(QString::fromStdString(m.label))
                             : tr("%1, %2 download").arg(QString::fromStdString(m.label), megabytes(m.bytes)),
                        QString::fromStdString(m.name));
        if (QString::fromStdString(m.name) == chosen) model_->setCurrentIndex(model_->count() - 1);
    }
    form->addRow(tr("Model:"), model_);
    language_ = new QComboBox(this);
    language_->addItem(tr("Detect automatically"), "auto");
    static const char* codes[] = {"en", "es", "fr", "de", "it", "pt", "nl", "pl", "sv", "da", "no", "fi", "cs", "el",
                                  "tr", "ru", "uk", "ar", "he", "hi", "id", "vi", "th", "ja", "ko", "zh"};
    // Each language by its own name ("Deutsch", "日本語"), as language lists are read.
    for (const char* c : codes) {
        const QLocale l(QString::fromLatin1(c));
        const QString own = l.nativeLanguageName();
        language_->addItem(own.isEmpty() ? QLocale::languageToString(l.language()) : own.left(1).toUpper() + own.mid(1), QString::fromLatin1(c));
    }
    language::keepUntranslated(language_);
    const int lang = language_->findData(settings.value("transcribe/language", "auto"));
    language_->setCurrentIndex(std::max(0, lang));
    form->addRow(tr("Language:"), language_);
    translate_ = new QCheckBox(tr("Translate to English"), this);
    form->addRow(QString(), translate_);
    // Who speaks: for interviews, podcasts and multicam.
    auto* who = new QWidget(this);
    auto* wh = new QHBoxLayout(who);
    wh->setContentsMargins(0, 0, 0, 0);
    speakers_ = new QCheckBox(tr("Label speakers"), who);
    speakers_->setObjectName(QStringLiteral("labelSpeakers"));
    speakerCount_ = new QComboBox(who);
    speakerCount_->setObjectName(QStringLiteral("speakerCount"));
    speakerCount_->addItem(tr("Any number of people"), 0);
    for (int n = 1; n <= 8; ++n) speakerCount_->addItem(tr("%n person(s)", "", n), n);
    wh->addWidget(speakers_);
    wh->addWidget(speakerCount_, 1);
    form->addRow(QString(), who);
    if (!diarizerAvailable()) {
        speakers_->setEnabled(false);
        speakers_->setToolTip(tr("This build of Montage was built without ONNX Runtime"));
    } else {
        speakers_->setChecked(settings.value("transcribe/speakers", false).toBool());
        speakerCount_->setCurrentIndex(std::max(0, speakerCount_->findData(settings.value("transcribe/speakerCount", 0))));
    }
    speakerCount_->setEnabled(speakers_->isChecked());
    connect(speakers_, &QCheckBox::toggled, speakerCount_, &QWidget::setEnabled);
    connect(speakers_, &QCheckBox::toggled, this, &TranscribeDialog::updateState);
    lay->addLayout(form);
    note_ = new QLabel(this);
    note_->setWordWrap(true);
    note_->setStyleSheet(QStringLiteral("color: palette(mid);"));
    lay->addWidget(note_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Transcribe"));
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        QSettings s = appSettings();
        s.setValue("transcribe/model", model_->currentData());
        s.setValue("transcribe/language", language_->currentData());
        s.setValue("transcribe/speakers", speakers_->isChecked());
        s.setValue("transcribe/speakerCount", speakerCount_->currentData());
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(buttons);
    connect(model_, &QComboBox::currentIndexChanged, this, &TranscribeDialog::updateState);
    updateState();
}

void TranscribeDialog::updateState() {
    const WhisperModel* m = modelNamed(model_->currentData().toString().toStdString());
    const bool english = m && m->englishOnly;
    language_->setEnabled(!english);
    translate_->setEnabled(!english);
    if (english) translate_->setChecked(false);
    QString note;
    if (m && whisperModelPath(m->name).empty())
        note = tr("The model (%1) is downloaded once and kept for next time.").arg(megabytes(m->bytes));
    else
        note = english ? tr("English-only models are faster and a little more accurate for English.")
                       : tr("Larger models are more accurate but slower.");
    if (speakers_->isChecked() && !speakerModel().installed())
        note += QStringLiteral(" ") + tr("Labelling speakers needs a one-time %1 download.").arg(megabytes(speakerModel().bytes()));
    note_->setText(note);
}

TranscribeOptions TranscribeDialog::options() const {
    TranscribeOptions o;
    o.model = model_->currentData().toString().toStdString();
    o.language = language_->isEnabled() ? language_->currentData().toString().toStdString() : "en";
    o.translate = translate_->isEnabled() && translate_->isChecked();
    o.speakers = speakers_->isEnabled() && speakers_->isChecked();
    o.speakerCount = speakerCount_->currentData().toInt();
    return o;
}

// ---- Running ----------------------------------------------------------------

namespace {

// Closes a progress dialog and gives the focus back to the window it covered.
void closeProgress(QProgressDialog* dlg, QWidget* parent) {
    // Its update timer must not show it again between closing and deletion.
    for (QTimer* t : dlg->findChildren<QTimer*>()) t->stop();
    dlg->close();
    dlg->deleteLater();
    if (parent) parent->window()->activateWindow();
}

struct TranscribeJob {
    Id id;
    std::string path;
    QString name;
};

// A background job (app/AnalysisTasks.h): each file's transcript kept as it is made, so a run cut short is taken up
// where it stopped; watched or left to run, the transcripts go into the project as one undo step when it ends.
void runTranscription(EditorState* state, const std::vector<TranscribeJob>& jobs, const TranscribeOptions& options,
                      QWidget* parent) {
    QJsonArray vocabulary;
    for (const std::string& w : options.vocabulary) vocabulary.append(QString::fromStdString(w));
    const QJsonObject o{{"model", QString::fromStdString(options.model)}, {"language", QString::fromStdString(options.language)},
                        {"translate", options.translate},                 {"speakers", options.speakers},
                        {"speakerCount", options.speakerCount},           {"vocabulary", vocabulary}};
    std::vector<Id> ids;
    for (const TranscribeJob& j : jobs) ids.push_back(j.id);
    const QString title = jobs.size() == 1 ? QObject::tr("Transcribing %1…").arg(jobs[0].name) : QObject::tr("Transcribing…");
    const TaskOutcome r = runMediaAnalysis(state, mediaAnalysisInput(QStringLiteral("transcript"), ids, o), title, parent);
    if (r.how == TaskOutcome::Cancelled) state->message(QObject::tr("Transcription cancelled"));
    QStringList errors;
    if (r.how == TaskOutcome::Failed && !r.error.isEmpty()) errors << r.error;
    if (r.done()) {
        if (r.applied.contains("message")) state->message(r.applied.value("message").toString());
        for (const QJsonValue& e : r.applied.value("errors").toArray()) errors << e.toString();
    }
    if (!errors.isEmpty())
        QMessageBox::warning(parent, QObject::tr("Transcribe"), QObject::tr("Some clips could not be transcribed:\n\n%1").arg(errors.join('\n')));
}

}  // namespace

void startTranscription(EditorState* state, const std::vector<Id>& media, const TranscribeOptions& optionsIn,
                        QWidget* parent) {
    TranscribeOptions options = optionsIn;
    if (options.vocabulary.empty()) options.vocabulary = state->project().vocabulary;  // the names and terms to expect
    // The speaker model first (asked for and fetched here); without it, words only.
    if (options.speakers &&
        !ensureModelPack(parent, speakerModel(), QObject::tr("Transcribe"),
                         QObject::tr("Labelling speakers uses pyannote's segmentation model (MIT) and the CAM++ voice model "
                                     "(Apache-2.0), which run on this computer.")))
        options.speakers = false;
    std::vector<TranscribeJob> jobs;
    for (Id id : media)
        if (const MediaItem* m = state->project().findMedia(id); m && m->hasAudio && !m->path.empty())
            jobs.push_back({id, m->path, QString::fromStdString(m->name)});
    if (jobs.empty()) {
        state->message(QObject::tr("Nothing to transcribe: choose clips with sound"));
        return;
    }
    if (!whisperModelPath(options.model).empty()) {
        runTranscription(state, jobs, options, parent);
        return;
    }
    // Fetch the model first, then carry on.
    const WhisperModel* model = modelNamed(options.model);
    const QString label = model ? QString::fromStdString(model->label) : QString::fromStdString(options.model);
    auto* dlg = new QProgressDialog(QObject::tr("Downloading the speech model…"), QObject::tr("Cancel"), 0, 1000, parent);
    dlg->setWindowTitle(QObject::tr("Transcribe"));
    dlg->setWindowModality(Qt::WindowModal);
    dlg->setMinimumDuration(0);
    dlg->setAutoClose(false);
    dlg->setAutoReset(false);
    auto* download = new ModelDownload(dlg);
    auto* meter = new DownloadMeter(dlg);
    QObject::connect(download, &ModelDownload::progress, dlg, [dlg, meter](qint64 got, qint64 total) {
        if (total > 0) dlg->setValue(int(1000 * got / total));
        meter->note(got, total, got);
    });
    QObject::connect(meter, &DownloadMeter::said, dlg, [dlg, label](const QString& text) {
        dlg->setLabelText(QObject::tr("Downloading the %1 speech model: %2").arg(label, text));
    });
    QObject::connect(dlg, &QProgressDialog::canceled, download, &ModelDownload::abort);
    QPointer<EditorState> st(state);
    QObject::connect(download, &ModelDownload::finished, dlg,
                     [st, dlg, jobs, options, parent](bool ok, const QString& error) {
                         closeProgress(dlg, parent);
                         if (!st) return;
                         if (ok) runTranscription(st, jobs, options, parent);
                         else if (!error.isEmpty()) QMessageBox::warning(parent, QObject::tr("Transcribe"), error);
                     });
    download->start(options.model);
}

void exportTranscript(const MediaItem& media, QWidget* parent) {
    if (!media.transcript) return;
    QSettings settings = appSettings();
    const QString dir = settings.value("transcribe/exportDir", QFileInfo(QString::fromStdString(media.path)).absolutePath())
                            .toString();
    const QString srt = QObject::tr("SubRip captions (*.srt)"), vtt = QObject::tr("WebVTT captions (*.vtt)"),
                  txt = QObject::tr("Plain text (*.txt)"), json = QObject::tr("Transcript with word timings (*.json)");
    QString filter = srt;
    QString path = QFileDialog::getSaveFileName(
        parent, QObject::tr("Export Transcript"),
        dir + "/" + QFileInfo(QString::fromStdString(media.name)).completeBaseName() + ".srt",
        QStringList{srt, vtt, txt, json}.join(";;"), &filter);
    if (path.isEmpty()) return;
    QString format = QFileInfo(path).suffix().toLower();
    if (!QStringList{"srt", "vtt", "txt", "json"}.contains(format)) {
        format = filter == vtt ? "vtt" : filter == txt ? "txt" : filter == json ? "json" : "srt";
        path += "." + format;
    }
    settings.setValue("transcribe/exportDir", QFileInfo(path).absolutePath());
    QSaveFile f(path);
    const std::string text = transcriptAs(*media.transcript, format.toStdString());
    if (!f.open(QIODevice::WriteOnly) || f.write(text.data(), qint64(text.size())) != qint64(text.size()) || !f.commit())
        QMessageBox::warning(parent, QObject::tr("Export Transcript"),
                             QObject::tr("Cannot write %1").arg(QDir::toNativeSeparators(path)));
}

}  // namespace montage
