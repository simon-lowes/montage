#include "ModelManager.h"
#include "Language.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <map>

#include "ModelPacks.h"
#include "core/Preferences.h"
#include "media/BanditSeparation.h"
#include "media/BandwidthExtension.h"
#include "media/DepthMap.h"
#include "media/DescribePicture.h"
#include "media/Diarizer.h"
#include "media/FaceMesh.h"
#include "media/Faces.h"
#include "media/Inpaint.h"
#include "media/LanguageModel.h"
#include "media/LensDatabase.h"
#include "media/LipSync.h"
#include "media/Matting.h"
#include "media/MotionDeblur.h"
#include "media/Rife.h"
#include "media/Segmenter.h"
#include "media/Sofa.h"
#include "media/SoundSearch.h"
#include "media/SpeakerSeparation.h"
#include "media/SpeechEnhance.h"
#include "media/SpeechSearch.h"
#include "media/StemSeparation.h"
#include "media/SuperScale.h"
#include "media/TextReader.h"
#include "media/TextToSpeech.h"
#include "media/Transcriber.h"
#include "media/Translator.h"
#include "media/VideoDepth.h"
#include "media/VisualSearch.h"
#include "media/VoiceClone.h"

namespace montage {

namespace {

QString sizeOf(qint64 bytes) { return QLocale().formattedDataSize(bytes, bytes >= 1000000000 ? 1 : 0, QLocale::DataSizeSIFormat); }

// One row of the catalog. `licence` is the pack's own when it states one; else the licence its files are published
// under, as the features that download them say (app/ModelPacks.cpp, scripts/fetch-models.sh).
CatalogModel entry(const ModelPack& pack, const QString& name, const QString& what, const QString& group, bool runnable,
                   const char* licence = nullptr) {
    CatalogModel m;
    m.pack = pack;
    if (m.pack.licence.empty() && licence) m.pack.licence = licence;
    m.name = name;
    m.what = what;
    m.group = group;
    m.runnable = runnable;
    return m;
}

// The "base" transcription model is one row, though it may be in either of two folders: the one of its own Simple mode
// downloads it to, or the Transcribe dialog's (both find it in either). The row stands for the one that is here, or of
// which more is; for its own folder's while there is nothing.
ModelPack dialogBaseModel() {
    for (const ModelPack& pack : whisperModelPacks())
        if (pack.id == "whisper-base") return pack;
    return transcriptionModel();
}

ModelPack baseModel() {
    ModelPack pack = dialogBaseModel();
    if (transcriptionModel().installed() || modelBytesHere(pack) <= modelBytesHere(transcriptionModel())) return transcriptionModel();
    pack.id = transcriptionModel().id;
    return pack;
}

}  // namespace

std::vector<CatalogModel> modelCatalog() {
    const QString pictures = ModelManager::tr("Pictures"), sound = ModelManager::tr("Sound"),
                  speech = ModelManager::tr("Speech and text"), translation = ModelManager::tr("Translation");
    std::vector<CatalogModel> v;
    // Pictures
    v.push_back(entry(objectModel(), ModelManager::tr("Object model (EdgeTAM)"),
                      ModelManager::tr("Object Mask: picks out an object with a click and follows it through the shot."), pictures,
                      segmenterAvailable(), "Apache-2.0"));
    v.push_back(entry(visualModel(), ModelManager::tr("Visual search model (CLIP)"),
                      ModelManager::tr("Find Shots: finds shots by what they show; Simple mode's themes."), pictures,
                      visualSearchAvailable()));
    v.push_back(entry(upscaleModel(), ModelManager::tr("Super Scale model (Real-ESRGAN)"),
                      ModelManager::tr("Super Scale: enlarges pictures with detail made to fit."), pictures, upscalerAvailable(),
                      "BSD-3-Clause"));
    v.push_back(entry(deblurModel(), ModelManager::tr("Motion Deblur model (NAFNet)"),
                      ModelManager::tr("Motion Deblur: takes the smear of movement out of a frame."), pictures, deblurAvailable(), "MIT"));
    {
        // (the face mesh is kept in the face models' folder, so the two are one row: downloaded and removed together)
        ModelPack faces = faceModel();
        for (const ModelFile& f : faceMeshModel().files) faces.files.push_back(f);
        v.push_back(entry(faces, ModelManager::tr("Face models (YuNet, SFace and a face mesh)"),
                          ModelManager::tr("Find People, Face Refinement, Blemish Remover, Redact Faces, Nearest Face, Face Shape, "
                                           "Look at Lens and Lip Sync: finds faces, tells them apart and fits a mesh of 478 points "
                                           "to each."),
                          pictures, faceSearchAvailable() && faceMeshAvailable(), "MIT AND Apache-2.0"));
    }
    v.push_back(entry(depthModel(), ModelManager::tr("Depth model (Depth Anything V2 Small)"),
                      ModelManager::tr("Depth Blur, Depth Fog, Depth Map, Relight and depth masks: how near each part of the "
                                       "picture is."),
                      pictures, depthAvailable(), "Apache-2.0"));
    v.push_back(entry(videoDepthModel(), ModelManager::tr("Video depth model (Video Depth Anything Small)"),
                      ModelManager::tr("Steady depth: depth that holds still as the camera moves."), pictures, videoDepthAvailable(),
                      "Apache-2.0"));
    v.push_back(entry(rifeModel(), ModelManager::tr("Frame interpolation model (RIFE 4.26)"),
                      ModelManager::tr("AI frames for slow motion and frame rate changes."), pictures, rifeAvailable(), "MIT"));
    v.push_back(entry(mattingModel(), ModelManager::tr("Background removal model (MODNet)"),
                      ModelManager::tr("Remove Background, people masks and Behind People."), pictures, mattingAvailable(),
                      "Apache-2.0"));
    v.push_back(entry(inpaintModel(), ModelManager::tr("Object removal model (LaMa)"),
                      ModelManager::tr("Object Removal: fills what you mask."), pictures, inpaintAvailable(), "Apache-2.0"));
    v.push_back(entry(ocrModel(), ModelManager::tr("Text reading model (PP-OCR)"),
                      ModelManager::tr("Reads the text in pictures, for search and captions."), pictures, ocrAvailable(), "Apache-2.0"));
    v.push_back(entry(describeModel(), ModelManager::tr("Picture description model"),
                      ModelManager::tr("Simple mode: describes each shot in a sentence, for themes and titles."), pictures,
                      describeAvailable()));
    v.push_back(entry(lensDatabasePack(), ModelManager::tr("Lens profiles (lensfun)"),
                      ModelManager::tr("Lens Correction: the distortion, vignetting and colour fringes of known lenses."), pictures,
                      true, "CC-BY-SA-3.0"));
    v.push_back(entry(lipSyncModel(), ModelManager::tr("Lip sync model (MuseTalk 1.5)"),
                      ModelManager::tr("Lip Sync: redraws a speaker's mouth to say another track's sound."), pictures,
                      lipSyncAvailable(), "MIT AND Apache-2.0"));
    // Sound
    v.push_back(entry(speechModel(), ModelManager::tr("Speech enhancement model (DeepFilterNet3)"),
                      ModelManager::tr("Enhance Speech: takes noise and room out of voices."), sound, speechEnhancerAvailable(),
                      "MIT OR Apache-2.0"));
    v.push_back(entry(soundModel(), ModelManager::tr("Sound search model (CLAP)"),
                      ModelManager::tr("What's Heard: finds sounds by words."), sound, soundSearchAvailable(), "Apache-2.0"));
    for (int stems : {2, 4, 5})
        v.push_back(entry(stemModel(stems), ModelManager::tr("%1-stem separation model (Spleeter)").arg(stems),
                          ModelManager::tr("Separate Stems: music split into %1 parts.").arg(stems), sound, stemSeparationAvailable()));
    v.push_back(entry(speakerSeparationModel(), ModelManager::tr("Two-speaker separation model (Conv-TasNet)"),
                      ModelManager::tr("Separate Stems: two voices speaking at once, each on its own."), sound, stemSeparationAvailable()));
    for (const std::string& language : dmeLanguages())
        v.push_back(entry(dmeModel(language),
                          ModelManager::tr("Dialogue, music and effects model (Bandit v2, %1)").arg(language::engine(dmeLanguageName(language))),
                          ModelManager::tr("Separate Stems: a mix split into its dialogue, music and effects."), sound,
                          stemSeparationAvailable()));
    for (const BweCheckpoint& c : bweCheckpoints())
        v.push_back(entry(bweModel(c), ModelManager::tr("Speech bandwidth model (AP-BWE, %1 to %2 kHz)").arg(c.low / 1000).arg(c.high / 1000),
                          ModelManager::tr("Bandwidth Extension: rebuilds the top of speech recorded through a phone or a call."), sound,
                          bandwidthExtensionAvailable(), "MIT"));
    v.push_back(entry(sadieKu100Pack(), ModelManager::tr("Head-related impulse responses (SADIE II KU100)"),
                      ModelManager::tr("Binaural sound from ambisonics, for headphones."), sound, sofaSupported(), "Apache-2.0"));
    // Speech and text
    // The transcription models, by their names in the Transcribe dialog. "base" is Simple mode's too, and has one row:
    // kept in either's folder, both find it.
    for (ModelPack pack : whisperModelPacks()) {
        const bool base = pack.id == "whisper-base", english = pack.id.ends_with(".en");
        if (base) pack = baseModel();
        const QString name = base ? QStringLiteral("base") : QString::fromStdString(pack.id).mid(8);
        v.push_back(entry(pack, ModelManager::tr("Speech recognition model (Whisper %1)").arg(name),
                          base      ? ModelManager::tr("Transcripts and captions from speech in 99 languages; Simple mode's ideas.")
                          : english ? ModelManager::tr("Transcripts and captions from speech in English.")
                                    : ModelManager::tr("Transcripts and captions from speech in 99 languages."),
                          speech, transcriberAvailable()));
    }
    v.push_back(entry(speakerModel(), ModelManager::tr("Speaker model (pyannote and CAM++)"),
                      ModelManager::tr("Speaker labels in transcripts: who says what."), speech, diarizerAvailable(),
                      "MIT AND Apache-2.0"));
    v.push_back(entry(sentenceModel(), ModelManager::tr("Speech search model (MiniLM)"),
                      ModelManager::tr("Find What's Said: finds passages by what they mean."), speech, speechSearchAvailable(),
                      "Apache-2.0"));
    v.push_back(entry(languageModel(), ModelManager::tr("Language model"),
                      ModelManager::tr("Simple mode: names ideas and suggests themes in words."), speech, languageModelAvailable()));
    v.push_back(entry(ttsModel(), ModelManager::tr("Voice model (Kokoro)"), ModelManager::tr("Generate Voiceover: speech from text."),
                      speech, ttsAvailable(), "Apache-2.0"));
    v.push_back(entry(voiceCloneModel(), ModelManager::tr("Voice cloning model (Chatterbox Multilingual)"),
                      ModelManager::tr("Cloned voices, with their owner's consent."), speech, voiceCloneAvailable(), "MIT"));
    // Translation: each direction to and from English.
    for (const TranslationLanguage& l : translationLanguages()) {
        if (l.code == "en") continue;
        for (const auto& [from, to] : {std::pair{l.code, std::string("en")}, std::pair{std::string("en"), l.code}})
            if (const ModelPack* p = translationModel(from, to))
                v.push_back(entry(*p,
                                  ModelManager::tr("Translation model (%1 to %2)")
                                      .arg(language::engine(translationLanguageName(from)),
                                           language::engine(translationLanguageName(to))),
                                  ModelManager::tr("Translate Captions and Transcript (Opus-MT)."), translation, translatorAvailable(),
                                  "CC-BY-4.0"));
    }
    return v;
}

QString licenceText(const std::string& spdx) {
    if (spdx.empty()) return ModelManager::tr("not stated");
    const QString s = QString::fromStdString(spdx);
    // ("A AND B": each file under one of them; "A OR B": all under either)
    for (const QString& joiner : {QStringLiteral(" AND "), QStringLiteral(" OR ")}) {
        if (!s.contains(joiner)) continue;
        QStringList names;
        for (const QString& part : s.split(joiner)) names << QString::fromStdString(modelLicenceName(part.trimmed().toStdString()));
        return names.join(joiner == QLatin1String(" AND ") ? ModelManager::tr(" and ") : ModelManager::tr(" or "));
    }
    if (spdx == "CC-BY-SA-3.0") return QStringLiteral("Creative Commons Attribution-ShareAlike 3.0");
    return QString::fromStdString(modelLicenceName(spdx));
}

QString modelSource(const ModelPack& pack) {
    QStringList out;
    for (const ModelFile& f : pack.files) {
        const QUrl url(QString::fromStdString(f.url));
        const QStringList path = url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
        QString s = url.host();
        if (url.host() == QLatin1String("huggingface.co") && path.size() >= 4 && path[2] == QLatin1String("resolve"))
            s = ModelManager::tr("%1 at %2").arg(url.host() + QLatin1Char('/') + path[0] + QLatin1Char('/') + path[1], path[3].left(7));
        else if (url.host() == QLatin1String("github.com") && path.size() >= 5 && path[2] == QLatin1String("releases"))
            s = ModelManager::tr("%1, release %2").arg(url.host() + QLatin1Char('/') + path[0] + QLatin1Char('/') + path[1], path[4]);
        else if (url.host() == QLatin1String("raw.githubusercontent.com") && path.size() >= 3)
            s = ModelManager::tr("%1 at %2").arg(QStringLiteral("github.com/") + path[0] + QLatin1Char('/') + path[1], path[2].left(7));
        else if (url.host() == QLatin1String("zenodo.org") && path.size() >= 2 && path[0] == QLatin1String("records"))
            s = ModelManager::tr("%1, record %2").arg(url.host(), path[1]);
        else if (!path.isEmpty())
            s = url.host() + QLatin1Char('/') + path[0];
        if (!out.contains(s)) out << s;
    }
    return out.join(QStringLiteral("; "));
}

qint64 modelBytesHere(const ModelPack& pack) {
    qint64 n = 0;
    for (const ModelFile& f : pack.files) {
        const QString path = QString::fromStdString(pack.path(f));
        const QFileInfo whole(path);
        if (whole.exists()) n += std::min<qint64>(whole.size(), f.bytes);
        else n += std::min<qint64>(QFileInfo(path + QStringLiteral(".part")).size(), f.bytes);
    }
    return n;
}

bool modelFolderIsMontages(const ModelPack& pack) {
    // (the transcription models' folder, unless Preferences or the environment names another)
    if (pack.sharedFolder) return prefs::text(QStringLiteral("models/speech")).isEmpty();
    const QString models = QDir::cleanPath(QString::fromStdString(modelsDirectory()) + QStringLiteral("/models"));
    const QString dir = QDir::cleanPath(QString::fromStdString(pack.directory()));
    // (a folder linked to somewhere else is the user's: what is there may be more than the model)
    const QFileInfo fi(dir);
    return dir.startsWith(models + QLatin1Char('/')) && !fi.isSymLink() && !fi.isJunction();
}

// ---- The manager ----------------------------------------------------------------------------------------------------

ModelManager::ModelManager(QWidget* parent) : ModelManager(modelCatalog(), parent) {}

ModelManager::ModelManager(std::vector<CatalogModel> models, QWidget* parent) : QWidget(parent), models_(std::move(models)) {
    setObjectName(QStringLiteral("modelManager"));
    build();
    refresh();
}

ModelManager::~ModelManager() {
    if (current_) {
        current_->disconnect(this);
        current_->abort();
    }
}

void ModelManager::build() {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    auto* intro = new QLabel(tr("The models Montage's features can use. Each runs on this computer, and is downloaded once from "
                                "the source shown, pinned to that revision and checked before it is used."),
                             this);
    intro->setWordWrap(true);
    lay->addWidget(intro);
    list_ = new QTreeWidget(this);
    list_->setObjectName(QStringLiteral("modelList"));
    list_->setAccessibleName(tr("Models"));
    list_->setColumnCount(6);
    list_->setHeaderLabels({tr("Model"), tr("For"), tr("Size"), tr("Licence"), tr("Source"), tr("On this computer")});
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->setRootIsDecorated(true);
    list_->setUniformRowHeights(true);
    list_->setMinimumHeight(list_->fontMetrics().lineSpacing() * 12);
    std::map<QString, QTreeWidgetItem*> groups;
    for (const CatalogModel& m : models_) {
        QTreeWidgetItem*& g = groups[m.group];
        if (!g) {
            g = new QTreeWidgetItem(list_, {m.group});
            g->setFlags(Qt::ItemIsEnabled);
            g->setFirstColumnSpanned(false);
            g->setExpanded(true);
        }
        auto* item = new QTreeWidgetItem(g);
        item->setData(0, Qt::UserRole, QString::fromStdString(m.pack.id));
        item->setText(0, m.name);
        item->setText(1, m.what);
        item->setToolTip(1, m.what);
        item->setText(2, sizeOf(m.pack.bytes()));
        item->setData(2, Qt::UserRole, qlonglong(m.pack.bytes()));
        item->setText(3, licenceText(m.pack.licence));
        item->setText(4, modelSource(m.pack));
        item->setToolTip(4, m.pack.files.empty() ? QString() : QString::fromStdString(m.pack.files.front().url));
    }
    list_->header()->setSectionResizeMode(QHeaderView::Interactive);
    for (int c : {0, 2, 3, 5}) list_->resizeColumnToContents(c);
    list_->setColumnWidth(1, list_->fontMetrics().averageCharWidth() * 40);
    lay->addWidget(list_, 1);
    bar_ = new QProgressBar(this);
    bar_->setObjectName(QStringLiteral("modelProgress"));
    bar_->setRange(0, 1000);
    bar_->setAccessibleName(tr("Download progress"));
    bar_->hide();
    lay->addWidget(bar_);
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("modelStatus"));
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(status_);
    auto* row = new QHBoxLayout;
    download_ = new QPushButton(tr("Download"), this);
    download_->setObjectName(QStringLiteral("modelDownload"));
    stop_ = new QPushButton(tr("Stop"), this);
    stop_->setObjectName(QStringLiteral("modelStop"));
    remove_ = new QPushButton(tr("Remove"), this);
    remove_->setObjectName(QStringLiteral("modelRemove"));
    row->addWidget(download_);
    row->addWidget(stop_);
    row->addWidget(remove_);
    row->addStretch(1);
    lay->addLayout(row);
    auto selectedIds = [this] {
        QStringList ids;
        for (QTreeWidgetItem* item : list_->selectedItems())
            if (const QString id = item->data(0, Qt::UserRole).toString(); !id.isEmpty()) ids << id;
        return ids;
    };
    connect(download_, &QPushButton::clicked, this, [this, selectedIds] { download(selectedIds()); });
    connect(stop_, &QPushButton::clicked, this, &ModelManager::stop);
    connect(remove_, &QPushButton::clicked, this, [this, selectedIds] {
        for (const QString& id : selectedIds())
            if (!remove(id)) break;
    });
    connect(list_, &QTreeWidget::itemSelectionChanged, this, &ModelManager::selectionChanged);
}

const CatalogModel* ModelManager::find(const QString& id) const {
    for (const CatalogModel& m : models_)
        if (QString::fromStdString(m.pack.id) == id) return &m;
    return nullptr;
}

QTreeWidgetItem* ModelManager::itemFor(const QString& id) const {
    for (QTreeWidgetItemIterator it(list_); *it; ++it)
        if ((*it)->data(0, Qt::UserRole).toString() == id) return *it;
    return nullptr;
}

QString ModelManager::stateOf(const QString& id) const {
    const QTreeWidgetItem* item = itemFor(id);
    return item ? item->text(5) : QString();
}

QString ModelManager::status() const { return status_->text(); }

void ModelManager::refresh() {
    for (CatalogModel& m : models_) {
        // (downloaded meanwhile by the Transcribe dialog, or by Simple mode, or its folder changed)
        if (m.pack.id == transcriptionModel().id && QString::fromStdString(m.pack.id) != currentId_) m.pack = baseModel();
        QTreeWidgetItem* item = itemFor(QString::fromStdString(m.pack.id));
        if (!item) continue;
        const qint64 here = modelBytesHere(m.pack), total = m.pack.bytes();
        QString state;
        if (QString::fromStdString(m.pack.id) == currentId_) state = tr("Downloading…");
        else if (m.pack.installed()) state = tr("On this computer");
        else if (here > 0) state = tr("Partly downloaded: %1 of %2").arg(sizeOf(here), sizeOf(total));
        else if (!m.runnable) state = tr("Not downloaded (this build cannot run it)");
        else state = tr("Not downloaded");
        if (!modelFolderIsMontages(m.pack) && m.pack.installed())
            state = tr("On this computer, in %1").arg(QDir::toNativeSeparators(QString::fromStdString(m.pack.directory())));
        item->setText(5, state);
        item->setToolTip(5, QDir::toNativeSeparators(QString::fromStdString(m.pack.directory())));
    }
    selectionChanged();
}

void ModelManager::selectionChanged() {
    bool canDownload = false, canRemove = false;
    for (QTreeWidgetItem* item : list_->selectedItems()) {
        const CatalogModel* m = find(item->data(0, Qt::UserRole).toString());
        if (!m) continue;
        canDownload |= m->runnable && !m->pack.installed();
        canRemove |= modelBytesHere(m->pack) > 0;
    }
    download_->setEnabled(canDownload && !busy());
    stop_->setEnabled(busy());
    remove_->setEnabled(canRemove && !busy());
}

bool ModelManager::download(const QStringList& ids) {
    if (busy()) return false;
    QStringList wanted;
    for (const QString& id : ids) {
        const CatalogModel* m = find(id);
        if (!m) continue;
        if (!m->runnable) {
            status_->setText(tr("The %1 cannot be downloaded here: this build of Montage cannot run it.").arg(m->name));
            return false;
        }
        if (!m->pack.installed()) wanted << id;
    }
    queue_ = wanted;
    errors_.clear();
    stopped_ = false;
    if (queue_.isEmpty()) {
        status_->setText(tr("Every model chosen is on this computer."));
        emit downloadsFinished(true);
        return true;
    }
    bar_->setValue(0);
    bar_->show();
    next();
    return true;
}

void ModelManager::next() {
    if (stopped_ || queue_.isEmpty()) {
        currentId_.clear();
        bar_->hide();
        bool ok = !stopped_ && errors_.isEmpty();
        status_->setText(stopped_ ? tr("Stopped. What was downloaded is kept, and the download carries on from there next time.")
                         : ok     ? tr("Done: each file is checked and on this computer.")
                                  : errors_.join(QLatin1Char('\n')));
        refresh();
        emit downloadsFinished(ok);
        return;
    }
    currentId_ = queue_.takeFirst();
    const CatalogModel* m = find(currentId_);
    status_->setText(tr("Downloading the %1…").arg(m->name));
    current_ = new ModelPackDownload(m->pack, this);
    const qint64 total = std::max<qint64>(1, m->pack.bytes());
    // (gone with the download)
    auto* meter = new DownloadMeter(current_);
    connect(current_, &ModelPackDownload::progress, this, [this, total, meter](qint64 got, qint64) {
        bar_->setValue(int(1000 * std::min<qint64>(got, total) / total));
        meter->note(std::min<qint64>(got, total), total, current_->received());
    });
    connect(current_, &ModelPackDownload::checking, meter, &DownloadMeter::checking);
    connect(meter, &DownloadMeter::said, this, [this, name = m->name](const QString& text) {
        if (current_ && !stopped_) status_->setText(tr("Downloading the %1: %2").arg(name, text));
    });
    connect(current_, &ModelPackDownload::finished, this, [this](bool ok, const QString& error) {
        const CatalogModel* m = find(currentId_);
        const bool offline = current_->offline();
        current_->deleteLater();
        current_ = nullptr;
        if (!ok && !error.isEmpty()) errors_ << tr("%1: %2").arg(m ? m->name : currentId_, error);
        if (!ok && error.isEmpty()) stopped_ = true;
        if (!ok && offline) queue_.clear();  // (one model that cannot be reached: the rest cannot either)
        next();
    });
    refresh();
    current_->start();
}

void ModelManager::stop() {
    if (!current_) return;
    stopped_ = true;
    current_->abort();
}

bool ModelManager::remove(const QString& id) {
    const CatalogModel* m = find(id);
    if (!m) return false;
    std::vector<ModelPack> copies = {m->pack};
    if (m->pack.id == transcriptionModel().id) copies = {transcriptionModel(), dialogBaseModel()};
    // (by this list, or by the Transcribe dialog or another question)
    if (id == currentId_ || std::any_of(copies.begin(), copies.end(), &ModelPackDownload::underWay)) {
        status_->setText(tr("The %1 is being downloaded: stop it first.").arg(m->name));
        return false;
    }
    bool ok = true;
    QString kept;  // a folder of the user's own it is in
    for (const ModelPack& pack : copies) {
        const QString dir = QString::fromStdString(pack.directory());
        if (!modelFolderIsMontages(pack)) {
            // (where it is in truth: Qt follows a link by itself, and a junction, Windows's link to a folder, only when asked)
            const QFileInfo named(dir);
            const QString real = QFileInfo(named.isJunction() ? named.junctionTarget() : dir).canonicalFilePath();
            if (copies.size() == 1 || modelBytesHere(pack) > 0) kept = real.isEmpty() ? dir : real;
            continue;
        }
        bool gone = true;
        for (const ModelFile& f : pack.files) {
            const QString path = QString::fromStdString(pack.path(f));
            for (const QString& p : {path, path + QStringLiteral(".part")})
                if (QFileInfo::exists(p) && !QFile::remove(p)) gone = false;
        }
        // (its folder too, when it has one to itself: what a model makes beside its files on first use goes with it)
        if (gone && !pack.sharedFolder && QDir(dir).exists() && !QDir(dir).removeRecursively()) gone = false;
        ok = ok && gone;
    }
    if (ok && !kept.isEmpty()) {
        refresh();
        status_->setText(tr("The %1 is in a folder of your own (%2): remove it there.").arg(m->name, QDir::toNativeSeparators(kept)));
        return false;
    }
    status_->setText(ok ? tr("Removed the %1.").arg(m->name) : tr("Some of the %1's files could not be removed.").arg(m->name));
    refresh();
    return ok;
}

}  // namespace montage
