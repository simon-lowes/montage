#include "SimpleAnalysis.h"

#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <set>

#include "AnalysisTasks.h"
#include "DialogJobs.h"
#include "EditorState.h"
#include "ModelPacks.h"
#include "core/Transcript.h"
#include "core/VisualIndex.h"
#include "media/Analysis.h"
#include "media/DescribePicture.h"
#include "media/LanguageModel.h"
#include "media/Loudness.h"
#include "media/Transcriber.h"
#include "media/VisualSearch.h"
#include "render/FootageWords.h"
#include "render/Highlights.h"
#include "render/MusicEdit.h"

namespace montage {

namespace {

struct Text {
    Q_DECLARE_TR_FUNCTIONS(montage::SimpleAnalysis)
};

std::atomic<int> gRuns{0};
std::set<SimpleAnalysis*>& instances() {
    static std::set<SimpleAnalysis*> all;
    return all;
}

Id idOf(const QString& s) { return Id(s.toULongLong()); }

QJsonArray numbers(const std::vector<double>& v) {
    QJsonArray a;
    for (double x : v) a.append(x);
    return a;
}
std::vector<double> numbers(const QJsonValue& v) {
    std::vector<double> out;
    for (const QJsonValue& x : v.toArray()) out.push_back(x.toDouble());
    return out;
}

std::string compact(const QJsonValue& v) {
    return QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact).toStdString();
}

// One analysis of one file, off the interface thread: its result as JSON, or false with `error`.
bool analyseOne(AnalysisKind k, const Project& p, const MediaItem& m, const QJsonObject& input, const std::function<void(double)>& progress,
                const std::atomic<bool>* cancel, QJsonValue* out, std::string* error) {
    switch (k) {
    case AnalysisKind::SceneCuts: {
        std::string err;
        const std::vector<double> cuts = detectSceneCuts(m.path, 0.5, progress, cancel, &err);
        if (!err.empty()) {
            if (error) *error = err;
            return false;
        }
        *out = numbers(cuts);
        return true;
    }
    case AnalysisKind::Liveliness: {
        // The scores render/Highlights adds, so that Best moments and Auto Highlights need not work them out again;
        // and the loudness of the whole file, for levelling.
        const size_t windows = size_t(std::ceil(m.duration / kHighlightStep));
        if (windows == 0) {
            if (error) *error = "The video has no length";
            return false;
        }
        progress(0);
        const std::vector<double> loud = m.hasAudio ? highlightSoundScores(m.path, windows) : std::vector<double>(windows, 0.0);
        progress(0.3);
        const std::vector<double> moving = highlightMotionScores(m.path, windows, cancel);
        if (cancel && cancel->load()) return false;
        double lufs = 0;
        if (m.hasAudio)
            if (AudioBufferPtr a = decodeAudio(m.path, 48000); a && !a->samples.empty())
                if (const LoudnessResult r = measureLoudness(*a); r.valid) lufs = r.integrated;
        *out = QJsonObject{{"loudness", numbers(loud)}, {"movement", numbers(moving)}, {"lufs", lufs}};
        return true;
    }
    case AnalysisKind::Beats: {
        BeatGrid g;
        progress(0);
        if (!mediaBeats(p, m.id, g, cancel, error)) return false;
        *out = beatGridToJson(g);
        return true;
    }
    case AnalysisKind::Transcript:
        return analyseMediaFile(QStringLiteral("transcript"), p, m, QJsonObject{{"model", input.value("speechModel").toString()}},
                                progress, cancel, out, error);
    case AnalysisKind::Shots: return analyseMediaFile(QStringLiteral("shots"), p, m, {}, progress, cancel, out, error);
    case AnalysisKind::Visual: return analyseMediaFile(QStringLiteral("visual"), p, m, {}, progress, cancel, out, error);
    }
    return false;
}

// The work: each file's analyses in turn, those finished by an earlier run of the task passed over.
bool runSimpleAnalysis(TaskRun& t) {
    const QJsonArray files = t.input.value("files").toArray();
    int steps = 0;
    for (const QJsonValue& f : files) steps += int(f.toObject().value("analyses").toArray().size());
    const double n = std::max(1, steps);
    int step = 0;
    QJsonObject items, failed;
    for (const QJsonValue& fv : files) {
        const QJsonObject f = fv.toObject();
        const QString id = f.value("id").toString();
        QJsonObject done = items.value(id).toObject(), bad = failed.value(id).toObject();
        for (const QJsonValue& av : f.value("analyses").toArray()) {
            if (t.cancelled()) return false;
            const QString name = av.toString();
            const QString part = QStringLiteral("media-%1-%2").arg(id, name);
            t.progress(step / n);
            QJsonValue v;
            if (t.part(part, &v)) {
                done[name] = v;
                ++step;
                continue;
            }
            AnalysisKind k{};
            const MediaItem* m = t.project->findMedia(idOf(id));
            std::string err;
            bool ok = false;
            if (!analysisFromName(name.toStdString(), &k)) err = "Not an analysis Montage knows";
            else if (!m || m->path != f.value("path").toString().toStdString()) err = "The media item is gone";
            else {
                const int at = step;
                ok = analyseOne(k, *t.project, *m, t.input, [&t, at, n](double x) { t.progress((at + std::clamp(x, 0.0, 1.0)) / n); },
                                t.cancel, &v, &err);
            }
            if (t.cancelled()) return false;
            ++step;
            if (ok) {
                ++gRuns;
                t.keepPart(part, v);
                done[name] = v;
            } else {
                bad[name] = QString::fromStdString(err.empty() ? "It could not be analysed" : err);
            }
        }
        if (!done.isEmpty()) items[id] = done;
        if (!bad.isEmpty()) failed[id] = bad;
    }
    t.result = QJsonObject{{"items", items}, {"failed", failed}};
    return true;
}

// Into the project as it is now (no undo step): each file still there under the same path gets its results.
QJsonObject applySimpleAnalysis(EditorState* state, const QJsonObject& input, const QJsonObject& result) {
    if (!state) return {};
    if (state->inGesture()) {
        // (Not in the middle of a drag: amending would end it. After it, then.)
        QPointer<EditorState> later(state);
        QTimer::singleShot(400, state, [later, input, result] { applySimpleAnalysis(later, input, result); });
        return {};
    }
    std::map<QString, QString> paths;
    for (const QJsonValue& f : input.value("files").toArray()) paths[f.toObject().value("id").toString()] = f.toObject().value("path").toString();
    const QJsonObject items = result.value("items").toObject(), failed = result.value("failed").toObject();
    int changed = 0;
    state->amend([&](Project& p, Sequence&) {
        for (const auto& [id, path] : paths) {
            MediaItem* m = p.findMedia(idOf(id));
            if (!m || QString::fromStdString(m->path) != path) continue;
            StoredAnalysis a = m->analysis ? *m->analysis : StoredAnalysis{};
            const QJsonObject done = items.value(id).toObject(), bad = failed.value(id).toObject();
            for (auto it = done.begin(); it != done.end(); ++it) {
                AnalysisKind k{};
                if (!analysisFromName(it.key().toStdString(), &k)) continue;
                const QJsonValue v = it.value();
                switch (k) {
                case AnalysisKind::SceneCuts: a.cuts = numbers(v); break;
                case AnalysisKind::Liveliness: {
                    const QJsonObject o = v.toObject();
                    a.loudness = numbers(o.value("loudness"));
                    a.movement = numbers(o.value("movement"));
                    a.lufs = o.value("lufs").toDouble();
                    break;
                }
                case AnalysisKind::Beats: {
                    const BeatGrid g = beatGridFromJson(v.toObject());
                    a.tempo = g.tempo;
                    a.beats = g.beats;
                    a.downbeats = g.downbeats;
                    a.beatsPerBar = g.beatsPerBar;
                    a.beatsDuration = g.duration;
                    break;
                }
                case AnalysisKind::Transcript: {
                    Transcript t;
                    if (!transcriptFromJson(compact(v), t)) continue;
                    if (!m->transcript) m->transcript = std::make_shared<const Transcript>(std::move(t));  // (one made meanwhile is kept)
                    break;
                }
                case AnalysisKind::Shots: {
                    std::vector<ShotDescription> s;
                    for (const QJsonValue& d : v.toArray()) {
                        const QJsonObject o = d.toObject();
                        s.push_back({o.value("start").toDouble(), o.value("end").toDouble(), o.value("text").toString().toStdString()});
                    }
                    if (m->shots.empty()) setShotDescriptions(*m, std::move(s));
                    break;
                }
                case AnalysisKind::Visual: {
                    VisualIndex vi;
                    if (!visualIndexFromJson(compact(v), vi)) continue;
                    if (!m->visual || m->visual->samples.empty()) m->visual = std::make_shared<const VisualIndex>(std::move(vi));
                    break;
                }
                }
                a.markDone(k);
            }
            for (auto it = bad.begin(); it != bad.end(); ++it) {
                AnalysisKind k{};
                if (analysisFromName(it.key().toStdString(), &k)) a.markFailed(k, it.value().toString().toStdString());
            }
            if (!m->analysis || !(*m->analysis == a)) {
                m->analysis = std::make_shared<const StoredAnalysis>(std::move(a));
                ++changed;
            }
        }
        return changed > 0;
    });
    return QJsonObject{{"analysed", changed}};
}

QString sizeText(int64_t bytes) {
    if (bytes >= 1000000000) return Text::tr("%1 GB").arg(QLocale().toString(double(bytes) / 1e9, 'f', 1));
    return Text::tr("%1 MB").arg(QLocale().toString(double(bytes) / 1e6, 'f', 0));
}

// Whether the pack is on this computer (the speech model also when the Transcribe dialog downloaded it).
bool ready(const ModelPack& pack) {
    if (pack.id == transcriptionModel().id) return !transcriptionModelPath().empty();
    return pack.installed();
}

}  // namespace

void registerSimpleAnalysisTaskKind() {
    DialogJobs::registerKind(QString::fromLatin1(kSimpleAnalysisKind), {runSimpleAnalysis, applySimpleAnalysis, false, nullptr});
}

bool simpleAnalysisAvailable(AnalysisKind k) {
    switch (k) {
    case AnalysisKind::Transcript: return transcriberAvailable() && !transcriptionModelPath().empty();
    case AnalysisKind::Shots: return describeAvailable() && describeModel().installed();
    case AnalysisKind::Visual: return visualSearchAvailable() && visualModel().installed();
    default: return true;
    }
}

// ---- The background analysis ----------------------------------------------------------------------------------------

SimpleAnalysis::SimpleAnalysis(EditorState* state, QWidget* window) : QObject(window), state_(state), window_(window) {
    instances().insert(this);
    scan_.setSingleShot(true);
    scan_.setInterval(250);
    connect(&scan_, &QTimer::timeout, this, &SimpleAnalysis::rescan);
    if (state) {
        connect(state, &EditorState::projectChanged, this, &SimpleAnalysis::projectChanged);
        connect(state, &EditorState::sequenceSwitched, this, [this] {
            // Another project (or the same one opened again): what this session asked for was for the one before.
            queued_.clear();
            seen_.clear();
            projectChanged();
        });
        connect(state, &EditorState::mediaFileChanged, this, [this](Id media) {
            // Its file changed on disk: what was found in it is out of date.
            if (!state_) return;
            state_->amend([media](Project& p, Sequence&) {
                MediaItem* m = p.findMedia(media);
                if (!m || !m->analysis) return false;
                m->analysis.reset();
                return true;
            });
            const QString prefix = QString::number(media) + QLatin1Char(':');
            for (auto it = queued_.begin(); it != queued_.end();) it = it->startsWith(prefix) ? queued_.erase(it) : std::next(it);
            projectChanged();
        });
    }
    if (DialogJobs* jobs = DialogJobs::of(window)) connect(jobs, &DialogJobs::taskEnded, this, &SimpleAnalysis::taskEnded);
}

SimpleAnalysis::~SimpleAnalysis() { instances().erase(this); }

int SimpleAnalysis::runs() { return gRuns.load(); }

int SimpleAnalysis::pending() const {
    int n = 0;
    for (const auto& [id, keys] : tasks_) n += int(keys.size());
    return n;
}

void SimpleAnalysis::setActive(bool on) {
    if (active_ == on) return;
    active_ = on;
    if (on) rescan();
    else scan_.stop();
}

void SimpleAnalysis::projectChanged() {
    if (active_) scan_.start();
}

void SimpleAnalysis::taskEnded(const QString& id) {
    if (!tasks_.erase(id)) return;
    if (tasks_.empty()) emit idle();
}

void SimpleAnalysis::rescan() {
    scan_.stop();
    if (!state_) return;
    const Project& p = state_->project();
    // Results that came in since the last look.
    std::vector<Id> changed;
    for (const MediaItem& m : p.media) {
        const Seen now{m.analysis.get(), m.transcript.get(), m.visual.get(), m.shots.size()};
        auto it = seen_.find(m.id);
        if (it != seen_.end() && (it->second.analysis != now.analysis || it->second.transcript != now.transcript ||
                                  it->second.visual != now.visual || it->second.shots != now.shots))
            changed.push_back(m.id);
        seen_[m.id] = now;
    }
    if (active_) {
        // What each file still wants: those needing no model in one task (so their ideas come first), the rest in
        // another.
        QJsonArray quick, slow;
        QStringList quickKeys, slowKeys;
        for (const MediaItem& m : p.media) {
            QJsonArray q, s;
            for (AnalysisKind k : analysesWanted(m, true)) {
                if (!simpleAnalysisAvailable(k)) continue;
                const QString key = QStringLiteral("%1:%2:%3").arg(m.id).arg(QString::fromStdString(m.path), QString::fromLatin1(analysisName(k)));
                if (queued_.contains(key)) continue;
                queued_.insert(key);
                (analysisNeedsModel(k) ? s : q).append(QString::fromLatin1(analysisName(k)));
                (analysisNeedsModel(k) ? slowKeys : quickKeys).append(key);
            }
            const QJsonObject file{{"id", QString::number(m.id)}, {"path", QString::fromStdString(m.path)}};
            if (!q.isEmpty()) {
                QJsonObject o = file;
                o["analyses"] = q;
                quick.append(o);
            }
            if (!s.isEmpty()) {
                QJsonObject o = file;
                o["analyses"] = s;
                slow.append(o);
            }
        }
        DialogJobs* jobs = DialogJobs::of(window_);
        auto start = [&](const QJsonArray& files, const QStringList& keys) {
            if (files.isEmpty() || !jobs) return;
            const QJsonObject input{{"files", files}, {"speechModel", QString::fromStdString(transcriptionModelPath())}};
            const QString id = jobs->start(state_, QString::fromLatin1(kSimpleAnalysisKind), tr("Looking through media for ideas"), input);
            if (!id.isEmpty()) tasks_[id] = keys;
        };
        start(quick, quickKeys);
        start(slow, slowKeys);
    }
    for (Id id : changed) emit analysed(id);
}

// ---- The optional models --------------------------------------------------------------------------------------------

std::vector<OptionalModel> simpleModels() {
    std::vector<OptionalModel> out;
    if (transcriberAvailable()) out.push_back({transcriptionModel(), Text::tr("Turns what is said into words, for ideas that tell the story.")});
    if (describeAvailable()) out.push_back({describeModel(), Text::tr("Describes each shot in a sentence, for themes and titles.")});
    if (visualSearchAvailable()) out.push_back({visualModel(), Text::tr("Finds shots by what they show, for ideas on one theme.")});
    if (languageModelAvailable()) out.push_back({languageModel(), Text::tr("Names ideas and suggests themes in words.")});
    return out;
}

std::vector<OptionalModel> missingSimpleModels() {
    std::vector<OptionalModel> out;
    for (OptionalModel& m : simpleModels())
        if (!ready(m.pack) && modelLicenceAccepted(m.pack.licence)) out.push_back(std::move(m));
    return out;
}

bool simpleModelsMissing() { return !missingSimpleModels().empty(); }

int64_t missingSimpleModelBytes() {
    int64_t n = 0;
    for (const OptionalModel& m : missingSimpleModels()) n += m.pack.bytes();
    return n;
}

ModelOfferDialog::ModelOfferDialog(std::vector<OptionalModel> models, QWidget* parent) : QDialog(parent) {
    for (OptionalModel& m : models) (modelLicenceAccepted(m.pack.licence) ? offered_ : refused_).push_back(std::move(m));
    setWindowTitle(tr("Get more ideas"));
    auto* lay = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Ideas that need nothing more work now. These optional models add more ideas. They run on this "
                                "computer, and nothing you make is uploaded."),
                             this);
    intro->setWordWrap(true);
    lay->addWidget(intro);
    for (const OptionalModel& m : offered_) {
        auto* row = new QLabel(tr("<b>%1</b> (%2, %3 licence): %4")
                                   .arg(QString::fromStdString(m.pack.title).toHtmlEscaped(), sizeText(m.pack.bytes()),
                                        QString::fromStdString(modelLicenceName(m.pack.licence)).toHtmlEscaped(), m.what.toHtmlEscaped()),
                               this);
        row->setWordWrap(true);
        row->setObjectName(QStringLiteral("model-") + QString::fromStdString(m.pack.id));
        lay->addWidget(row);
    }
    for (const OptionalModel& m : refused_) {
        auto* row = new QLabel(tr("The %1 is not offered: its licence (%2) is not one Montage accepts.")
                                   .arg(QString::fromStdString(m.pack.title),
                                        m.pack.licence.empty() ? tr("not stated") : QString::fromStdString(m.pack.licence)),
                               this);
        row->setWordWrap(true);
        lay->addWidget(row);
    }
    auto* total = new QLabel(tr("In all: a one-time download of %1. Each file is checked before it is used.").arg(sizeText(totalBytes())), this);
    total->setObjectName(QStringLiteral("total"));
    total->setWordWrap(true);
    lay->addWidget(total);
    bar_ = new QProgressBar(this);
    bar_->setRange(0, 1000);
    bar_->setAccessibleName(tr("Download progress"));
    bar_->hide();
    lay->addWidget(bar_);
    status_ = new QLabel(this);
    status_->setWordWrap(true);
    status_->hide();
    lay->addWidget(status_);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    closeButton_ = new QPushButton(tr("Not now"), this);
    downloadButton_ = new QPushButton(tr("Download (%1)").arg(sizeText(totalBytes())), this);
    downloadButton_->setDefault(true);
    downloadButton_->setEnabled(!offered_.empty());
    buttons->addWidget(closeButton_);
    buttons->addWidget(downloadButton_);
    lay->addLayout(buttons);
    connect(downloadButton_, &QPushButton::clicked, this, &ModelOfferDialog::download);
    connect(closeButton_, &QPushButton::clicked, this, [this] {
        if (current_) {
            stopped_ = true;
            current_->abort();
        } else {
            reject();
        }
    });
}

ModelOfferDialog::~ModelOfferDialog() {
    if (current_) {
        current_->disconnect(this);
        current_->abort();
    }
}

int64_t ModelOfferDialog::totalBytes() const {
    int64_t n = 0;
    for (const OptionalModel& m : offered_) n += m.pack.bytes();
    return n;
}

bool ModelOfferDialog::allInstalled() const {
    for (const OptionalModel& m : offered_)
        if (!ready(m.pack)) return false;
    return true;
}

void ModelOfferDialog::download() {
    if (current_) return;
    index_ = 0;
    done_ = 0;
    stopped_ = false;
    errors_.clear();
    downloadButton_->setEnabled(false);
    closeButton_->setText(tr("Stop"));
    bar_->setValue(0);
    bar_->show();
    status_->show();
    next();
}

void ModelOfferDialog::next() {
    while (index_ < offered_.size() && ready(offered_[index_].pack)) done_ += offered_[index_++].pack.bytes();
    if (stopped_ || index_ >= offered_.size()) {
        finish();
        return;
    }
    const ModelPack& pack = offered_[index_].pack;
    if (!modelLicenceAccepted(pack.licence)) {  // (offered_ holds none such: checked again before anything is fetched)
        errors_ << tr("The %1's licence is not one Montage accepts").arg(QString::fromStdString(pack.title));
        ++index_;
        next();
        return;
    }
    status_->setText(tr("Downloading the %1…").arg(QString::fromStdString(pack.title)));
    current_ = new ModelPackDownload(pack, this);
    const int64_t total = std::max<int64_t>(1, totalBytes());
    connect(current_, &ModelPackDownload::progress, this, [this, total](qint64 got, qint64) {
        bar_->setValue(int(1000 * std::min<int64_t>(total, done_ + got) / total));
    });
    connect(current_, &ModelPackDownload::finished, this, [this](bool ok, const QString& error) {
        const ModelPack& p = offered_[index_].pack;
        current_->deleteLater();
        current_ = nullptr;
        if (!ok && !error.isEmpty()) errors_ << QStringLiteral("%1: %2").arg(QString::fromStdString(p.title), error);
        done_ += p.bytes();
        ++index_;
        next();
    });
    current_->start();
}

void ModelOfferDialog::finish() {
    const bool ok = allInstalled();
    bar_->setValue(ok ? 1000 : bar_->value());
    closeButton_->setText(tr("Close"));
    downloadButton_->setEnabled(!ok);
    downloadButton_->setText(tr("Try again"));
    status_->setText(ok ? tr("Done: the new ideas appear as your media is looked through.")
                        : stopped_ ? tr("Stopped. What was downloaded is kept.")
                                   : errors_.join(QLatin1Char('\n')));
    for (SimpleAnalysis* a : instances()) a->rescan();
    emit downloadsFinished(ok);
    if (ok) accept();
}

bool offerSimpleModels(QWidget* parent) {
    std::vector<OptionalModel> missing = missingSimpleModels();
    if (missing.empty()) return true;
    ModelOfferDialog d(std::move(missing), parent);
    d.exec();
    return !simpleModelsMissing();
}

}  // namespace montage
