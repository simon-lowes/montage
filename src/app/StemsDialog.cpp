#include "StemsDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QProgressDialog>
#include <QPushButton>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <atomic>
#include <memory>

#include "EditorState.h"
#include "ModelPacks.h"
#include "WorkThreads.h"
#include "core/EditOps.h"
#include "core/Interpretation.h"
#include "media/BanditSeparation.h"
#include "media/Decoder.h"
#include "media/SpeakerSeparation.h"
#include "media/StemSeparation.h"

namespace montage {

namespace {

struct Job {
    Id clip = 0;
    std::string path;            // the media file (with any interpretation)
    std::vector<int> channels;   // the clip's channels
    double from = 0, to = 0;     // source seconds separated
    std::vector<QString> outs;   // one WAV per stem
    std::string name;            // the clip's name, for the files and their note
};

}  // namespace

std::vector<Id> separateStems(EditorState* state, const std::vector<Id>& clips, const StemOptions& o, QWidget* parent, QString* error) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        if (!why.isEmpty()) state->message(why, 6000);
        return std::vector<Id>{};
    };
    const Sequence* s = state->sequence();
    const std::vector<std::string>& names = stemNames(o.stems);
    if (!s || names.empty()) return fail(QObject::tr("Separation is into 2, 3, 4 or 5 stems or two speakers"));
    if (state->readOnly()) return fail(QObject::tr("This project is open read-only"));
    std::vector<Job> jobs;
    QString why;
    for (const Id id : clips) {
        Job j;
        j.clip = id;
        std::string err;
        if (!stemSource(state->project(), *s, id, o.handles, j.from, j.to, &err)) {
            why = QString::fromStdString(err);
            continue;
        }
        const Clip* c = edit::clipById(const_cast<Sequence&>(*s), id);
        const MediaItem* m = state->project().findMedia(c->mediaId);
        j.path = m->path;
        j.channels = c->channels;
        j.name = c->name.empty() ? m->name : c->name;
        jobs.push_back(std::move(j));
    }
    if (jobs.empty()) return fail(why.isEmpty() ? QObject::tr("Select the audio clips to separate") : why);
    if (!stemSeparationAvailable()) return fail(QObject::tr("This build of Montage has no ONNX Runtime"));
    const bool dme = !dmeLanguageOf(o.stems).empty(), speakers = o.stems == kSpeakerStems;
    const QString model =
        dme ? QObject::tr("Separating dialogue, music and effects uses Bandit v2 (Watcharasupat, Wu and Orife; "
                          "the model is licensed CC BY-SA 4.0), which runs on this computer.")
        : speakers ? QObject::tr("Separating speakers uses Conv-TasNet (Luo and Mesgarani) as trained by Joris Cosentino on "
                                 "LibriSpeech's voices (the model is licensed CC BY-SA 4.0), which runs on this computer.")
                   : QObject::tr("Separating stems uses Spleeter (Deezer Research, MIT), which runs on this computer.");
    if (!ensureModelPack(parent, stemModel(o.stems), QObject::tr("Separate Stems"), model))
        return {};
    // Beside the project, as recorded takes are.
    const QString project = state->filePath();
    const QString folder = (project.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::MusicLocation) + QStringLiteral("/Montage")
                                              : QFileInfo(project).absolutePath()) +
                           QStringLiteral("/Stems");
    QDir().mkpath(folder);
    QStringList files;
    for (Job& j : jobs) {
        QString base = QString::fromStdString(j.name);
        for (const QChar bad : QStringLiteral("/\\:*?\"<>|")) base.replace(bad, '_');
        for (const std::string& n : names) {
            QString path = folder + '/' + base + ' ' + QString::fromStdString(stemTitle(n)) + QStringLiteral(".wav");
            for (int k = 2; QFileInfo::exists(path) || files.contains(path, Qt::CaseInsensitive); ++k)
                path = folder + '/' + base + ' ' + QString::fromStdString(stemTitle(n)) + ' ' + QString::number(k) + QStringLiteral(".wav");
            j.outs.push_back(path);
            files << path;
        }
    }
    QProgressDialog progress(QObject::tr("Separating stems…"), QObject::tr("Cancel"), 0, 1000, parent);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(300);
    auto done = std::make_shared<std::atomic<double>>(0.0);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    QObject::connect(&progress, &QProgressDialog::canceled, &progress, [cancel] { *cancel = true; });
    QTimer tick;
    QObject::connect(&tick, &QTimer::timeout, &progress, [&progress, done] { progress.setValue(int(*done * 1000)); });
    tick.start(100);
    QFutureWatcher<std::string> watcher;
    QEventLoop wait;
    QObject::connect(&watcher, &QFutureWatcher<std::string>::finished, &wait, &QEventLoop::quit);
    const int stems = o.stems;
    watcher.setFuture(QtConcurrent::run(longWork(), [jobs, stems, done, cancel]() -> std::string {
        double total = 0, before = 0;
        for (const Job& j : jobs) total += j.to - j.from;
        for (const Job& j : jobs) {
            std::vector<std::string> outs;
            for (const QString& q : j.outs) outs.push_back(q.toStdString());
            std::string err;
            if (!separateStemsToFiles(
                    j.path, j.from, j.to, j.channels, stems, outs, [&](double f) { *done = (before + f * (j.to - j.from)) / std::max(1e-9, total); },
                    cancel.get(), &err))
                return err.empty() ? "The separation failed" : err;
            before += j.to - j.from;
        }
        return {};
    }));
    if (!watcher.isFinished()) wait.exec();
    tick.stop();
    QObject::disconnect(&progress, &QProgressDialog::canceled, nullptr, nullptr);  // closing a progress dialog emits canceled()
    progress.close();
    const std::string err = watcher.result();
    if (!err.empty()) {
        for (const QString& f : files) QFile::remove(f);
        return fail(err == "Cancelled" ? QString() : QString::fromStdString(err));
    }
    // The stems come in and go on the timeline in one undo step.
    std::vector<MediaItem> items;
    for (size_t k = 0; k < size_t(files.size()); ++k) {
        MediaItem m;
        std::string why;
        if (!probeMedia(files[qsizetype(k)].toStdString(), m, &why)) {
            for (const QString& f : files) QFile::remove(f);
            return fail(QObject::tr("The stems could not be read: %1").arg(QString::fromStdString(why)));
        }
        const Job& j = jobs[k / names.size()];
        const std::string& n = names[k % names.size()];
        m.bin = "Stems";
        // Where it came from.
        m.metadata["comment"] = stemTitle(n) + " separated from " + j.name + " (" +
                                QFileInfo(QString::fromStdString(uninterpretedPath(j.path))).fileName().toStdString() + ") with " +
                                (dme ? "Bandit v2 (" + dmeLanguageName(dmeLanguageOf(o.stems)) + ")"
                                 : speakers ? std::string("Conv-TasNet") : std::string("Spleeter")) + " in Montage";
        m.keywords.push_back("Stem");
        items.push_back(std::move(m));
    }
    std::vector<std::string> titles;
    for (const std::string& n : names) titles.push_back(stemTitle(n));
    std::vector<Id> created;
    const bool placed = state->apply(QObject::tr("Separate Stems"), [&](Project& p, Sequence& sq) {
        std::vector<Id> media;
        for (MediaItem& m : items) {
            m.id = p.newId();
            media.push_back(m.id);
            p.media.push_back(m);
        }
        if (std::find(p.bins.begin(), p.bins.end(), "Stems") == p.bins.end()) p.bins.push_back("Stems");
        size_t k = 0;
        for (const Job& j : jobs) {
            const std::vector<Id> mine(media.begin() + std::ptrdiff_t(k), media.begin() + std::ptrdiff_t(k + names.size()));
            k += names.size();
            const edit::Result r = placeStems(p, sq, j.clip, mine, titles, j.from, o.muteOriginal);
            if (!r.ok) return r;
            created.insert(created.end(), r.created.begin(), r.created.end());
        }
        edit::Result all;
        all.ok = true;
        all.created = created;
        return all;
    });
    if (!placed) {
        for (const QString& f : files) QFile::remove(f);
        created.clear();
        return fail(QObject::tr("The stems could not be placed"));
    }
    for (const MediaItem& m : items) state->startAudioDecode(m);
    if (!created.empty())
        state->message(speakers ? QObject::tr("Separated %n clip(s) into two speakers each", "", int(jobs.size()))
                                : QObject::tr("Separated %n clip(s) into %1 stems each", "", int(jobs.size())).arg(int(names.size())), 5000);
    return created;
}

StemsDialog::StemsDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Separate Stems"));
    auto* form = new QFormLayout;
    stems_ = new QComboBox(this);
    stems_->setObjectName(QStringLiteral("stems"));
    stems_->addItem(tr("Vocals, drums, bass and other (4 stems)"), 4);
    stems_->addItem(tr("Vocals, piano, drums, bass and other (5 stems)"), 5);
    stems_->addItem(tr("Vocals and accompaniment (2 stems)"), 2);
    stems_->addItem(tr("Dialogue, music and effects (a film's mix)"), 3);
    stems_->addItem(tr("Two voices talking over each other (one track each)"), kSpeakerStems);
    form->addRow(tr("Separate into:"), stems_);
    // The dialogue's language: each has its own model (the many-language one for the others).
    language_ = new QComboBox(this);
    language_->setObjectName(QStringLiteral("dmeLanguage"));
    for (const std::string& code : dmeLanguages()) {
        QString name = QString::fromStdString(dmeLanguageName(code));
        if (code == "eng") name = tr("English");
        else if (code == "multi") name = tr("Many languages");
        else if (code == "deu") name = tr("German");
        else if (code == "fra") name = tr("French");
        else if (code == "spa") name = tr("Spanish");
        else if (code == "cmn") name = tr("Mandarin Chinese");
        else if (code == "fao") name = tr("Faroese");
        language_->addItem(name, QString::fromStdString(code));
    }
    form->addRow(tr("Dialogue language:"), language_);
    mute_ = new QCheckBox(tr("Mute the original clip"), this);
    mute_->setObjectName(QStringLiteral("muteOriginal"));
    mute_->setChecked(true);
    form->addRow(QString(), mute_);
    auto* note = new QLabel(this);
    note->setObjectName(QStringLiteral("stemsNote"));
    note->setWordWrap(true);
    auto describe = [this, note] {
        language_->setEnabled(stems_->currentData().toInt() == 3);
        if (stems_->currentData().toInt() == 3)
            note->setText(tr("Each stem goes on its own track (with the Dialogue, Music or Effects role), linked with the clip. Bandit v2 "
                             "runs on this computer, slower than real time without a GPU; the model for the dialogue's language is "
                             "downloaded the first time (447 MB each). Dialogue comes out cleanest: music and effects are less exact "
                             "on real film mixes, so check an M&E built from them. For a language not listed, the many-language "
                             "model is the one to choose."));
        else if (stems_->currentData().toInt() == kSpeakerStems)
            note->setText(tr("Each voice goes on its own track (with the Dialogue role), linked with the clip, heard as mono at 16 kHz. "
                             "Conv-TasNet runs on this computer; the model is downloaded the first time (20 MB). It was trained on "
                             "clean read speech: a voice that moves, music or a noisy room under the voices make it less exact."));
        else
            note->setText(tr("Each stem goes on its own track, linked with the clip. Spleeter (Deezer Research) runs on this "
                             "computer; the model is downloaded the first time (73 to 183 MB)."));
    };
    describe();
    connect(stems_, &QComboBox::currentIndexChanged, this, describe);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Separate"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(note);
    layout->addWidget(buttons);
}

StemOptions StemsDialog::options() const {
    StemOptions o;
    o.stems = stems_->currentData().toInt();
    if (o.stems == 3) o.stems = dmeStems(language_->currentData().toString().toStdString());
    o.muteOriginal = mute_->isChecked();
    return o;
}

}  // namespace montage
