#include "SimpleAnalysis.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <set>
#include <unordered_map>

#include "AnalysisTasks.h"
#include "DialogJobs.h"
#include "EditorState.h"
#include "ModelPacks.h"
#include "core/Transcript.h"
#include "core/VisualIndex.h"
#include "media/Analysis.h"
#include "media/DescribePicture.h"
#include "media/Decoder.h"
#include "media/ImageSequence.h"
#include "media/LanguageModel.h"
#include "media/Loudness.h"
#include "media/Relink.h"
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

// One analysis of one file, off the interface thread: its result as JSON, or false with `error`. Worked out once
// when two tasks ask for it at once (AnalysisTasks.h analyseShared): one taken up after a restart beside a new one, or
// the Transcribe dialog's beside this.
bool analyseOne(AnalysisKind k, const Project& p, const MediaItem& m, const QJsonObject& input, const std::function<void(double)>& progress,
                const std::atomic<bool>* cancel, const std::atomic<bool>* paused, bool background, QJsonValue* out, std::string* error) {
    switch (k) {
    case AnalysisKind::SceneCuts:
        return analyseShared("simple-cuts\n" + m.path, cancel, paused, [&](const std::function<void(double)>& said, QJsonValue* v, std::string* e) {
            std::string err;
            const std::vector<double> cuts = detectSceneCuts(m.path, 0.5, said, cancel, &err);
            if (cancel && cancel->load()) return false;
            if (cuts.empty() && err.empty()) {
                // (none found, or none could be looked for: a file that cannot be opened is not one without a cut)
                VideoDecoder dec;
                if (!dec.open(m.path, &err) && err.empty()) err = "Its pictures could not be read";
            }
            if (!err.empty()) {
                if (e) *e = err;
                return false;
            }
            *v = numbers(cuts);
            return true;
        }, out, error, progress, background);
    case AnalysisKind::Liveliness:
        return analyseShared("simple-liveliness\n" + m.path, cancel, paused, [&](const std::function<void(double)>& said, QJsonValue* v, std::string* e) {
            // The scores render/Highlights adds, so that Best moments and Auto Highlights need not work them out
            // again; and the loudness of the whole file, for levelling. The sound is read a second at a time (a long
            // recording is never held whole) and a stop is heard within that.
            const size_t windows = size_t(std::ceil(m.duration / kHighlightStep));
            if (windows == 0) {
                if (e) *e = "The video has no length";
                return false;
            }
            said(0);
            bool heard = true, seen = true;
            const std::vector<double> loud = m.hasAudio ? highlightSoundScores(m.path, windows, cancel, &heard) : std::vector<double>(windows, 0.0);
            if (cancel && cancel->load()) return false;
            said(0.3);
            const std::vector<double> moving = highlightMotionScores(m.path, windows, cancel, &seen);
            if (cancel && cancel->load()) return false;
            // (a file that cannot be read is not lively nowhere: it could not be analysed)
            if (!heard || !seen) {
                if (e) *e = heard ? "Its pictures could not be read" : "Its sound could not be read";
                return false;
            }
            said(0.8);
            double lufs = 0;
            if (m.hasAudio) {
                LoudnessMeter meter(48000);
                const bool read = decodeAudioStereoBlocks(m.path, 48000, 48000, [&](const std::vector<float>& s) {
                    meter.add(s.data(), int64_t(s.size() / 2));
                    return !(cancel && cancel->load());
                }, nullptr, cancel);
                if (cancel && cancel->load()) return false;
                if (const LoudnessResult r = meter.result(); read && r.valid) lufs = r.integrated;
            }
            *v = QJsonObject{{"loudness", numbers(loud)}, {"movement", numbers(moving)}, {"lufs", lufs}};
            return true;
        }, out, error, progress, background);
    case AnalysisKind::Beats:
        // (as the Beats panel finds them, and found once with it: the beats of one file are the same for every clip)
        progress(0);
        return analyseMediaFile(QStringLiteral("beats"), p, m, {}, progress, cancel, out, error, paused, background);
    case AnalysisKind::Transcript:
        return analyseMediaFile(QStringLiteral("transcript"), p, m, QJsonObject{{"model", input.value("speechModel").toString()}},
                                progress, cancel, out, error, paused, background);
    case AnalysisKind::Shots: return analyseMediaFile(QStringLiteral("shots"), p, m, {}, progress, cancel, out, error, paused, background);
    case AnalysisKind::Visual: return analyseMediaFile(QStringLiteral("visual"), p, m, {}, progress, cancel, out, error, paused, background);
    }
    return false;
}

// When the file was last written and its size, so that a result is not applied to a file changed since.
QJsonObject fileStamp(const std::string& path) {
    const QFileInfo fi(QString::fromStdString(mediaFileOnDisk(path)));
    return QJsonObject{{"modified", QString::number(fi.lastModified().toMSecsSinceEpoch())}, {"size", QString::number(fi.size())}};
}

// The work: each file's analyses in turn, those finished by an earlier run of the task passed over. Stopped part-way
// (Simple mode left, another project opened, Stop in the Render Queue), it ends with what it finished, so that is kept.
bool runSimpleAnalysis(TaskRun& t) {
    const QJsonArray files = t.input.value("files").toArray();
    int steps = 0;
    for (const QJsonValue& f : files) steps += int(f.toObject().value("analyses").toArray().size());
    const double n = std::max(1, steps);
    int step = 0;
    // (a file found offline is in neither: it is asked for again once it is back)
    QJsonObject items, failed;
    auto finish = [&](bool stopped) {
        t.result = QJsonObject{{"items", items}, {"failed", failed}};
        if (stopped) t.result["stopped"] = true;
        return true;
    };
    for (const QJsonValue& fv : files) {
        const QJsonObject f = fv.toObject();
        const QString id = f.value("id").toString();
        QJsonObject done = items.value(id).toObject(), bad = failed.value(id).toObject();
        bool gone = false;
        for (const QJsonValue& av : f.value("analyses").toArray()) {
            if (t.cancelled()) return finish(true);
            const QString name = av.toString();
            const QString part = QStringLiteral("media-%1-%2").arg(id, name);
            t.progress(step / n);
            QJsonValue v;
            if (t.part(part, &v)) {
                done[name] = v;
                items[id] = done;
                ++step;
                continue;
            }
            AnalysisKind k{};
            const MediaItem* m = t.project->findMedia(idOf(id));
            std::string err;
            bool ok = false;
            if (!analysisFromName(name.toStdString(), &k)) err = "Not an analysis Montage knows";
            else if (!m || m->path != f.value("path").toString().toStdString()) err = "The media item is gone";
            else if (gone || isOffline(*m)) gone = true;  // (its drive unplugged: tried again once it is back)
            else {
                const int at = step;
                ok = analyseOne(k, *t.project, *m, t.input, [&t, at, n](double x) { t.progress((at + std::clamp(x, 0.0, 1.0)) / n); },
                                t.cancel, t.paused, t.background, &v, &err);
                if (!ok && isOffline(*m)) gone = true;  // (gone while it was read: not a file that cannot be read)
            }
            if (t.cancelled()) return finish(true);
            ++step;
            if (ok) {
                ++gRuns;
                t.keepPart(part, v);
                done[name] = v;
                items[id] = done;
            } else if (!gone) {
                bad[name] = QString::fromStdString(err.empty() ? "It could not be analysed" : err);
                failed[id] = bad;
            }
        }
    }
    return finish(false);
}

// Into the project as it is now, and every state undo and redo can bring back (no undo step: what was found in a file
// is a fact about it, as its length is): each file still there under the same path, and not changed since, gets its
// results.
QJsonObject applySimpleAnalysis(EditorState* state, const QJsonObject& input, const QJsonObject& result) {
    if (!state) return {};
    struct File {
        Id id = 0;
        std::string path;
        QJsonObject done, bad;
        std::shared_ptr<const Transcript> transcript;
        std::shared_ptr<const VisualIndex> visual;
        std::vector<ShotDescription> shots;
    };
    std::vector<File> files;
    const QJsonObject items = result.value("items").toObject(), failed = result.value("failed").toObject();
    for (const QJsonValue& fv : input.value("files").toArray()) {
        const QJsonObject f = fv.toObject();
        File file;
        const QString id = f.value("id").toString();
        file.id = idOf(id);
        file.path = f.value("path").toString().toStdString();
        file.done = items.value(id).toObject();
        file.bad = failed.value(id).toObject();
        if (file.done.isEmpty() && file.bad.isEmpty()) continue;
        // (changed on disk while it was read: what was found is of the file as it was)
        if (f.contains("stamp") && fileStamp(file.path) != f.value("stamp").toObject()) continue;
        // Read once for every state; one that cannot be read is noted as not made, so it is not made at every open.
        if (file.done.contains("transcript")) {
            Transcript t;
            if (transcriptFromJson(compact(file.done.value("transcript")), t)) file.transcript = std::make_shared<const Transcript>(std::move(t));
            else file.bad["transcript"] = QStringLiteral("What was said could not be read back"), file.done.remove("transcript");
        }
        if (file.done.contains("visual")) {
            VisualIndex vi;
            if (visualIndexFromJson(compact(file.done.value("visual")), vi)) file.visual = std::make_shared<const VisualIndex>(std::move(vi));
            else file.bad["visual"] = QStringLiteral("The visual index could not be read back"), file.done.remove("visual");
        }
        for (const QJsonValue& d : file.done.value("shots").toArray()) {
            const QJsonObject o = d.toObject();
            file.shots.push_back({o.value("start").toDouble(), o.value("end").toDouble(), o.value("text").toString().toStdString()});
        }
        files.push_back(std::move(file));
    }
    // Each state's item is given the same results: where states shared one stored analysis, they share the new one
    // (nightly 7 Dec: a copy for each of hundreds of undo states, for every result).
    std::unordered_map<Id, size_t> byId;
    for (size_t i = 0; i < files.size(); ++i) byId.emplace(files[i].id, i);
    // (old one -> new one; the old one held meanwhile, so no new one is made where it was)
    using Made = std::pair<std::shared_ptr<const StoredAnalysis>, std::shared_ptr<const StoredAnalysis>>;
    std::vector<std::map<const StoredAnalysis*, Made>> made(files.size());
    int calls = 0, changedHere = 0;
    state->amendFacts([&](Project& p) {
        const bool current = calls++ == 0;  // (the project itself comes first)
        bool any = false;
        for (MediaItem& item : p.media) {
            const auto at = byId.find(item.id);
            if (at == byId.end() || item.path != files[at->second].path) continue;
            const File& f = files[at->second];
            MediaItem* m = &item;
            bool changed = false;
            // (what an item holds besides its stored analysis is set in each state: it is shared, or small; one made
            // meanwhile is kept)
            for (auto it = f.done.begin(); it != f.done.end(); ++it) {
                AnalysisKind k{};
                if (!analysisFromName(it.key().toStdString(), &k)) continue;
                if (k == AnalysisKind::Transcript && !m->transcript && f.transcript) m->transcript = f.transcript, changed = true;
                if (k == AnalysisKind::Shots && m->shots.empty() && !f.shots.empty()) setShotDescriptions(*m, f.shots), changed = true;
                if (k == AnalysisKind::Visual && (!m->visual || m->visual->samples.empty()) && f.visual && f.visual != m->visual)
                    m->visual = f.visual, changed = true;
            }
            auto& mine = made[at->second];
            const std::shared_ptr<const StoredAnalysis> held = m->analysis;
            const StoredAnalysis* was = held.get();
            if (const auto known = mine.find(was); known != mine.end()) {
                if (known->second.second != m->analysis) m->analysis = known->second.second, changed = true;
                any = any || changed;
                if (current && changed) ++changedHere;
                continue;
            }
            StoredAnalysis a = m->analysis ? *m->analysis : StoredAnalysis{};
            for (auto it = f.done.begin(); it != f.done.end(); ++it) {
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
                case AnalysisKind::Transcript:
                case AnalysisKind::Shots:
                case AnalysisKind::Visual: break;  // (set above)
                }
                a.markDone(k);
            }
            for (auto it = f.bad.begin(); it != f.bad.end(); ++it) {
                AnalysisKind k{};
                if (analysisFromName(it.key().toStdString(), &k)) a.markFailed(k, it.value().toString().toStdString());
            }
            if (!m->analysis || !(*m->analysis == a)) m->analysis = std::make_shared<const StoredAnalysis>(std::move(a)), changed = true;
            mine[was] = {held, m->analysis};
            any = any || changed;
            if (current && changed) ++changedHere;
        }
        return any;
    });
    return QJsonObject{{"analysed", changedHere}};
}

QString sizeText(int64_t bytes) {
    if (bytes >= 1000000000) return Text::tr("%1 GB").arg(QLocale().toString(double(bytes) / 1e9, 'f', 1));
    return Text::tr("%1 MB").arg(QLocale().toString(double(bytes) / 1e6, 'f', 0));
}

// Where the speech model is, without checking a file of the Transcribe dialog's on the window's thread (nightly 7 Dec:
// its 140 MB were hashed there the first time Simple mode looked): until it is checked, "", and once it is, Simple mode
// looks again and brings its offer of models up to date. The check is watched from this thread, so nothing of the
// window's is touched from the one making it, and once for each check however often it was asked for meanwhile
// (nightly 8 Dec: each look queued one more look for when it ended).
std::string speechModelFile() {
    bool checking = false;
    std::string path = transcriptionModelPathChecked(&checking);
    if (checking && QCoreApplication::instance() && QThread::currentThread() == QCoreApplication::instance()->thread()) {
        static QPointer<QTimer> watch;
        if (!watch) {
            watch = new QTimer(QCoreApplication::instance());
            watch->setInterval(200);
            QObject::connect(watch, &QTimer::timeout, watch, [] {
                bool still = false;
                transcriptionModelPathChecked(&still);
                if (still) return;
                watch->stop();
                for (SimpleAnalysis* a : instances()) {
                    a->rescan();
                    emit a->modelsChecked();
                }
            });
        }
        if (!watch->isActive()) watch->start();
    }
    return path;
}

// Whether the pack is on this computer (the speech model also when the Transcribe dialog downloaded it). `wait`: a
// file of the Transcribe dialog's is checked now, as one asked for by hand (Get more ideas) waits for.
bool ready(const ModelPack& pack, bool wait = false) {
    if (pack.id == transcriptionModel().id) return !(wait ? transcriptionModelPath() : speechModelFile()).empty();
    return pack.installed();
}

}  // namespace

void registerSimpleAnalysisTaskKind() {
    // (work nobody asked for: it never keeps the user's own tasks waiting, and nothing is said when it ends)
    TaskKind k{runSimpleAnalysis, applySimpleAnalysis, false, nullptr};
    k.background = true;
    DialogJobs::registerKind(QString::fromLatin1(kSimpleAnalysisKind), k);
}

bool simpleAnalysisAvailable(AnalysisKind k) {
    switch (k) {
    case AnalysisKind::Transcript: return transcriberAvailable() && !speechModelFile().empty();
    case AnalysisKind::Shots: return describeAvailable() && describeModel().installed();
    case AnalysisKind::Visual: return visualSearchAvailable() && visualModel().installed();
    default: return true;
    }
}

// ---- The background analysis ----------------------------------------------------------------------------------------

namespace {

// A key's parts: "<media id>:<path>:<analysis>" (the path may hold colons).
Id keyMedia(const QString& key) { return idOf(key.section(QLatin1Char(':'), 0, 0)); }
QString keyPath(const QString& key) { return key.section(QLatin1Char(':'), 1, -2); }
QString keyAnalysis(const QString& key) { return key.section(QLatin1Char(':'), -1); }

}  // namespace

SimpleAnalysis::SimpleAnalysis(EditorState* state, QWidget* window) : QObject(window), state_(state), window_(window) {
    instances().insert(this);
    scan_.setSingleShot(true);
    scan_.setInterval(250);
    connect(&scan_, &QTimer::timeout, this, &SimpleAnalysis::rescan);
    // Files passed over because they are offline (a drive unplugged) are looked for again now and then.
    offlineLook_.setSingleShot(true);
    offlineLook_.setInterval(5000);
    connect(&offlineLook_, &QTimer::timeout, this, &SimpleAnalysis::rescan);
    if (state) {
        generation_ = state->projectGeneration();
        connect(state, &EditorState::projectChanged, this, &SimpleAnalysis::projectChanged);
        connect(state, &EditorState::sequenceSwitched, this, [this] {
            // Another project (or the same one opened again), not another sequence of this one.
            if (state_ && state_->projectGeneration() != generation_) newProject();
        });
        connect(state, &EditorState::mediaFileChanged, this, [this](Id media) {
            // Its file changed on disk: what was found in it is out of date, in every state undo can bring back too.
            if (!state_) return;
            const MediaItem* now = state_->project().findMedia(media);
            const std::string path = now ? now->path : std::string();
            state_->amendFacts([media, path](Project& p) {
                MediaItem* m = p.findMedia(media);
                if (!m || !m->analysis || m->path != path) return false;
                m->analysis.reset();
                return true;
            });
            const QString prefix = QString::number(media) + QLatin1Char(':');
            for (QSet<QString>* keys : {&queued_, &heldBack_})
                for (auto it = keys->begin(); it != keys->end();) it = it->startsWith(prefix) ? keys->erase(it) : std::next(it);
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
    if (on) {
        heldBack_.clear();  // (what was stopped by hand is asked for again when Simple mode is shown again)
        rescan();
    } else {
        // Nobody asked for it, so it stops with Simple mode (what it finished is kept) and holds up nothing.
        scan_.stop();
        offlineLook_.stop();
        stopAll();
    }
}

void SimpleAnalysis::stopAll() {
    const std::map<QString, QStringList> was = std::move(tasks_);
    tasks_.clear();
    queued_.clear();
    if (DialogJobs* jobs = DialogJobs::of(window_))
        for (const auto& [id, keys] : was) jobs->stop(id);
    if (!was.empty()) emit idle();
}

void SimpleAnalysis::newProject() {
    // What this session asked for was for the project before: stopped (its result could not be applied here), and
    // what the new one wants is looked for afresh.
    stopAll();
    heldBack_.clear();
    seen_.clear();
    generation_ = state_ ? state_->projectGeneration() : 0;
    projectChanged();
}

void SimpleAnalysis::projectChanged() {
    if (active_) scan_.start();
}

void SimpleAnalysis::taskEnded(const QString& id) {
    const auto it = tasks_.find(id);
    if (it == tasks_.end()) return;
    const QStringList keys = it->second;
    tasks_.erase(it);
    // Its result is in the project by now. What it made, or found could not be made, is not asked for again; what it
    // did not get to (stopped by hand, failed as a whole, not applied) is held back until Simple mode is shown again or
    // the project opened again, unless its file is offline now: then it is asked for once the file is back.
    for (const QString& key : keys) {
        queued_.remove(key);
        const MediaItem* m = state_ ? state_->project().findMedia(keyMedia(key)) : nullptr;
        AnalysisKind k{};
        if (!m || QString::fromStdString(m->path) != keyPath(key) || !analysisFromName(keyAnalysis(key).toStdString(), &k)) continue;
        if (analysisDone(*m, k) || analysisFailed(*m, k) || state_->isMediaOffline(m->id)) continue;
        heldBack_.insert(key);
    }
    if (tasks_.empty()) emit idle();
    projectChanged();
}

void SimpleAnalysis::rescan() {
    scan_.stop();
    if (!state_) return;
    if (state_->projectGeneration() != generation_) {
        newProject();
        return;
    }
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
        DialogJobs* jobs = DialogJobs::of(window_);
        // Taken up after a restart: an analysis of this project's left running when Montage stopped goes on, and is
        // this window's (not asked for again beside it); one of another project's is stopped. While the project open
        // is still the one Montage started with, untitled and untouched, it is left to run: the project it is for may
        // be opened next, as the command line and the start window open one once the window is up (nightly 7 Dec: Montage
        // started in Simple mode stopped it before its project was opened, and everything was analysed again). One
        // being stopped (Simple mode left a moment ago) is not taken back.
        if (jobs)
            for (const DialogJobs::TaskInfo& t : jobs->tasks()) {
                if (t.kind != QLatin1String(kSimpleAnalysisKind) || tasks_.count(t.id) || !jobs->takenUp(t.id) || jobs->stopping(t.id)) continue;
                if (!jobs->isFor(t.id, state_)) {
                    const bool startedWith = state_->projectGeneration() == 0 && state_->filePath().isEmpty() && !state_->isModified();
                    if (!startedWith) jobs->stop(t.id);
                    continue;
                }
                QStringList keys;
                for (const QJsonValue& fv : t.input.value("files").toArray()) {
                    const QJsonObject f = fv.toObject();
                    for (const QJsonValue& a : f.value("analyses").toArray())
                        keys << QStringLiteral("%1:%2:%3").arg(f.value("id").toString(), f.value("path").toString(), a.toString());
                }
                for (const QString& key : keys) queued_.insert(key);
                tasks_[t.id] = keys;
            }
        // What each file still wants: those needing no model in one task (so their ideas come first), the rest in
        // another. A file offline now is passed over, and looked for again in a while.
        QJsonArray quick, slow;
        QStringList quickKeys, slowKeys;
        bool offline = false;
        for (const MediaItem& m : p.media) {
            QJsonArray q, s;
            QStringList qk, sk;
            for (AnalysisKind k : analysesWanted(m, true)) {
                if (!simpleAnalysisAvailable(k)) continue;
                const QString key = QStringLiteral("%1:%2:%3").arg(m.id).arg(QString::fromStdString(m.path), QString::fromLatin1(analysisName(k)));
                if (queued_.contains(key) || heldBack_.contains(key)) continue;
                (analysisNeedsModel(k) ? s : q).append(QString::fromLatin1(analysisName(k)));
                (analysisNeedsModel(k) ? sk : qk).append(key);
            }
            if (q.isEmpty() && s.isEmpty()) continue;
            if (state_->isMediaOffline(m.id)) {
                offline = true;
                continue;
            }
            const QJsonObject file{{"id", QString::number(m.id)}, {"path", QString::fromStdString(m.path)}, {"stamp", fileStamp(m.path)}};
            if (!q.isEmpty()) {
                QJsonObject o = file;
                o["analyses"] = q;
                quick.append(o);
                quickKeys << qk;
            }
            if (!s.isEmpty()) {
                QJsonObject o = file;
                o["analyses"] = s;
                slow.append(o);
                slowKeys << sk;
            }
        }
        if (offline && !offlineLook_.isActive()) offlineLook_.start();
        auto start = [&](const QJsonArray& files, const QStringList& keys) {
            if (files.isEmpty() || !jobs) return;
            const QJsonObject input{{"files", files}, {"speechModel", QString::fromStdString(speechModelFile())}};
            const QString id = jobs->start(state_, QString::fromLatin1(kSimpleAnalysisKind), tr("Looking through media for ideas"), input);
            if (id.isEmpty()) return;  // (not started: asked for again at the next look)
            for (const QString& key : keys) queued_.insert(key);
            tasks_[id] = keys;
        };
        start(quick, quickKeys);
        start(slow, slowKeys);
    }
    for (Id id : changed) emit analysed(id);
    if (!changed.empty()) emit analysedBatch();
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

std::vector<OptionalModel> missingSimpleModels(bool wait) {
    std::vector<OptionalModel> out;
    for (OptionalModel& m : simpleModels())
        if (!ready(m.pack, wait) && modelLicenceAccepted(m.pack.licence)) out.push_back(std::move(m));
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
        if (!ready(m.pack, true)) return false;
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
    while (index_ < offered_.size() && ready(offered_[index_].pack, true)) done_ += offered_[index_++].pack.bytes();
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
    auto* meter = new DownloadMeter(current_);
    connect(current_, &ModelPackDownload::progress, this, [this, total, meter](qint64 got, qint64) {
        bar_->setValue(int(1000 * std::min<int64_t>(total, done_ + got) / total));
        meter->note(got, offered_[index_].pack.bytes(), current_->received());
    });
    connect(current_, &ModelPackDownload::checking, meter, &DownloadMeter::checking);
    connect(meter, &DownloadMeter::said, this, [this, title = QString::fromStdString(pack.title)](const QString& text) {
        if (current_) status_->setText(tr("Downloading the %1: %2").arg(title, text));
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
    std::vector<OptionalModel> missing = missingSimpleModels(true);
    if (missing.empty()) return true;
    ModelOfferDialog d(std::move(missing), parent);
    d.exec();
    return missingSimpleModels(true).empty();
}

}  // namespace montage
