#include "AnalysisTasks.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>

#include "EditorState.h"
#include "core/EditOps.h"
#include "core/FaceIndex.h"
#include "core/Transcript.h"
#include "core/VisualIndex.h"
#include "media/Faces.h"
#include "media/Proxy.h"
#include "media/SoundSearch.h"
#include "media/Transcriber.h"
#include "media/VisualSearch.h"
#include "render/FootageWords.h"
#include "render/MusicEdit.h"

namespace montage {

namespace {

// (texts under the names of the places they were written for, as lupdate files them)
struct WindowText {
    Q_DECLARE_TR_FUNCTIONS(montage::MainWindow)
};
struct BinText {
    Q_DECLARE_TR_FUNCTIONS(montage::MediaBinWidget)
};

Id idOf(const QJsonValue& v) { return Id(v.toString().toULongLong()); }

QJsonObject parsed(const std::string& json) { return QJsonDocument::fromJson(QByteArray::fromStdString(json)).object(); }
std::string text(const QJsonValue& v) {
    return QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact).toStdString();
}

TranscribeOptions transcribeOptions(const QJsonObject& o) {
    TranscribeOptions t;
    t.model = o.value("model").toString().toStdString();
    t.language = o.value("language").toString(QStringLiteral("auto")).toStdString();
    t.translate = o.value("translate").toBool();
    t.speakers = o.value("speakers").toBool();
    t.speakerCount = o.value("speakerCount").toInt();
    for (const QJsonValue& v : o.value("vocabulary").toArray()) t.vocabulary.push_back(v.toString().toStdString());
    return t;
}

// One file analysed: its result as JSON, or false with the error.
bool analyseNow(const QString& analysis, const Project& p, const MediaItem& m, const QJsonObject& options, const std::function<void(double)>& progress,
                const std::atomic<bool>* cancel, QJsonValue* out, std::string* error) {
    if (analysis == QLatin1String("transcript")) {
        Transcript t;
        if (!transcribeMedia(m.path, transcribeOptions(options), t, progress, cancel, error)) return false;
        *out = parsed(transcriptToJson(t));
        return true;
    }
    if (analysis == QLatin1String("visual") || analysis == QLatin1String("sounds")) {
        VisualIndex v;
        const bool ok = analysis == QLatin1String("visual") ? indexVideo(analysisSource(m), m.duration, v, 0, progress, cancel, error)
                                                            : indexSound(soundSource(m, true), m.duration, v, 0, progress, cancel, error);
        if (!ok) return false;
        *out = parsed(visualIndexToJson(v));
        return true;
    }
    if (analysis == QLatin1String("faces")) {
        FaceIndex f;
        if (!indexFaces(m.path, m.kind == MediaKind::Image ? 0.0 : m.duration, f, 0, 8, 32, progress, cancel, error)) return false;
        *out = parsed(faceIndexToJson(f));
        return true;
    }
    if (analysis == QLatin1String("shots")) {
        const std::vector<ShotDescription> shots = describeShots(m, {}, progress, cancel, error);
        if (shots.empty()) return false;
        QJsonArray a;
        for (const ShotDescription& d : shots) a.append(QJsonObject{{"start", d.start}, {"end", d.end}, {"text", QString::fromStdString(d.text)}});
        *out = a;
        return true;
    }
    if (analysis == QLatin1String("beats")) {
        BeatGrid g;
        progress(0);
        if (!mediaBeats(p, m.id, g, cancel, error)) return false;
        *out = beatGridToJson(g);
        return true;
    }
    if (error) *error = "Not an analysis Montage knows: " + analysis.toStdString();
    return false;
}

// What names one analysis of one file, for analyseShared: the analysis, the file and the options that change what it
// finds (a transcript's, with its model found as transcribing finds it).
std::string sharedKey(const QString& analysis, const Project& p, const MediaItem& m, const QJsonObject& options) {
    std::string key = analysis.toStdString() + '\n' + m.path;
    if (analysis == QLatin1String("transcript")) {
        TranscribeOptions t = transcribeOptions(options);
        if (const std::string found = whisperModelPath(t.model); !found.empty()) t.model = found;
        key += '\n' + t.model + '\n' + t.language + '\n' + (t.translate ? "t" : "") + '\n' + (t.speakers ? std::to_string(t.speakerCount) : "-");
        for (const std::string& w : t.vocabulary) key += '\n' + w;
    } else if (analysis == QLatin1String("visual") || analysis == QLatin1String("sounds")) {
        key += '\n' + (analysis == QLatin1String("visual") ? analysisSource(m) : soundSource(m, true));
    }
    (void)p;
    return key;
}

bool analyse(const QString& analysis, const Project& p, const MediaItem& m, const QJsonObject& options, const std::function<void(double)>& progress,
             const std::atomic<bool>* cancel, QJsonValue* out, std::string* error, const std::atomic<bool>* paused = nullptr, bool background = false) {
    return analyseShared(
        sharedKey(analysis, p, m, options), cancel, paused,
        [&](const std::function<void(double)>& said, QJsonValue* v, std::string* e) { return analyseNow(analysis, p, m, options, said, cancel, v, e); },
        out, error, progress, background);
}

// The work, off the interface thread: each file in turn, those finished by an earlier run passed over.
bool runAnalysis(TaskRun& t) {
    const QString analysis = t.input.value("analysis").toString();
    const QJsonArray media = t.input.value("media").toArray();
    const QJsonObject options = t.input.value("options").toObject();
    const double n = std::max<double>(1, double(media.size()));
    QJsonObject items;
    QJsonArray errors;
    int passedOver = 0;
    for (qsizetype i = 0; i < media.size(); ++i) {
        if (t.cancelled()) return false;
        const QString id = media[i].toString();
        const QString part = QStringLiteral("media-") + id;
        t.progress(double(i) / n);
        QJsonValue v;
        if (t.part(part, &v)) {
            items[id] = v;
            ++passedOver;
            continue;
        }
        const MediaItem* m = t.project->findMedia(idOf(media[i]));
        if (!m) {
            errors.append(QCoreApplication::translate("montage::MainWindow", "a media item is gone"));
            continue;
        }
        std::string err;
        const bool ok = analyse(analysis, *t.project, *m, options,
                                [&t, i, n](double f) { t.progress((double(i) + std::clamp(f, 0.0, 1.0)) / n); }, t.cancel, &v, &err, t.paused,
                                t.background);
        if (t.cancelled()) return false;
        if (ok) {
            t.keepPart(part, v);
            items[id] = v;
            t.progress(double(i + 1) / n);  // (a pause asked for here comes after the part is kept)
        } else {
            errors.append(QStringLiteral("%1: %2").arg(QString::fromStdString(m->name), QString::fromStdString(err)));
        }
    }
    if (items.isEmpty() && !errors.isEmpty()) {
        t.error = errors.size() == 1 ? errors[0].toString().toStdString()
                                     : errors[0].toString().toStdString() + " (and " + std::to_string(errors.size() - 1) + " more)";
        return false;
    }
    t.result = QJsonObject{{"items", items}, {"errors", errors}, {"passedOver", passedOver}};
    return true;
}

// On the interface thread, once it has ended well: the results into the project.
QJsonObject applyAnalysis(EditorState* state, const QJsonObject& input, const QJsonObject& result) {
    const QString analysis = input.value("analysis").toString();
    const QJsonObject items = result.value("items").toObject();
    QJsonObject out;
    if (!result.value("errors").toArray().isEmpty()) out["errors"] = result.value("errors");
    if (analysis == QLatin1String("transcript")) {
        std::vector<std::pair<Id, std::shared_ptr<const Transcript>>> done;
        size_t words = 0;
        for (auto it = items.begin(); it != items.end(); ++it) {
            Transcript t;
            if (!transcriptFromJson(text(it.value()), t)) continue;
            words += t.wordCount();
            done.emplace_back(idOf(it.key()), std::make_shared<const Transcript>(std::move(t)));
        }
        const bool edited = !done.empty() && state->edit(QObject::tr("Transcribe"), [&](Project& p, Sequence&) {
            bool any = false;
            for (const auto& [id, t] : done)
                if (MediaItem* m = p.findMedia(id)) m->transcript = t, any = true;
            return any;
        });
        if (edited) out["message"] = QObject::tr("Transcribed %n clip(s): %1 words", "", int(done.size())).arg(words);
    } else if (analysis == QLatin1String("visual") || analysis == QLatin1String("sounds") || analysis == QLatin1String("faces")) {
        // Saved with the project, but not an edit to undo.
        const bool faces = analysis == QLatin1String("faces"), visual = analysis == QLatin1String("visual");
        std::vector<std::pair<Id, std::shared_ptr<const VisualIndex>>> indexes;
        std::vector<std::pair<Id, std::shared_ptr<const FaceIndex>>> found;
        for (auto it = items.begin(); it != items.end(); ++it) {
            if (faces) {
                FaceIndex f;
                if (faceIndexFromJson(text(it.value()), f)) found.emplace_back(idOf(it.key()), std::make_shared<const FaceIndex>(std::move(f)));
            } else {
                VisualIndex v;
                if (visualIndexFromJson(text(it.value()), v)) indexes.emplace_back(idOf(it.key()), std::make_shared<const VisualIndex>(std::move(v)));
            }
        }
        state->amend([&](Project& p, Sequence&) {
            for (const auto& [id, v] : indexes)
                if (MediaItem* m = p.findMedia(id)) (visual ? m->visual : m->sounds) = v;
            for (const auto& [id, f] : found)
                if (MediaItem* m = p.findMedia(id)) m->faces = f;
            if (faces) groupPeople(p);
            return true;
        });
        out["indexed"] = int(indexes.size() + found.size());
    } else if (analysis == QLatin1String("shots")) {
        std::vector<std::pair<Id, std::vector<ShotDescription>>> shots;
        for (auto it = items.begin(); it != items.end(); ++it) {
            std::vector<ShotDescription> s;
            for (const QJsonValue& v : it.value().toArray()) {
                const QJsonObject d = v.toObject();
                s.push_back({d.value("start").toDouble(), d.value("end").toDouble(), d.value("text").toString().toStdString()});
            }
            if (!s.empty()) shots.emplace_back(idOf(it.key()), std::move(s));
        }
        const bool edited = !shots.empty() && state->edit(BinText::tr("Describe Shots"), [&](Project& p, Sequence&) {
            for (const auto& [id, s] : shots)
                if (MediaItem* m = p.findMedia(id)) setShotDescriptions(*m, s);
            return true;
        });
        if (edited) out["message"] = BinText::tr("Described the shots of %n item(s): Find What's Said searches them", "", int(shots.size()));
    } else if (analysis == QLatin1String("beats")) {
        // Bar or beat markers on the clip the task was started for (when it was).
        const Id clip = idOf(input.value("clip"));
        const QJsonArray media = input.value("media").toArray();
        if (clip && !media.isEmpty() && items.contains(media[0].toString())) {
            const BeatGrid grid = beatGridFromJson(items.value(media[0].toString()).toObject());
            const bool everyBeat = input.value("everyBeat").toBool();
            int n = 0;
            bool gone = false;
            state->edit(everyBeat ? WindowText::tr("Add Beat Markers") : WindowText::tr("Add Bar Markers"), [&](Project&, Sequence& s) {
                const Clip* k = edit::clipById(s, clip);
                gone = !k;
                if (!k) return false;
                n = montage::addBeatMarkers(s, *k, grid, everyBeat);
                return n > 0;
            });
            out["markers"] = n;
            out["message"] = gone ? WindowText::tr("The beats were found at %1 BPM, but the clip they were for is gone: no markers were added").arg(grid.tempo, 0, 'f', 1)
                                  : WindowText::tr("%n marker(s) at %1 BPM", "", n).arg(grid.tempo, 0, 'f', 1);
        }
    }
    return out;
}

}  // namespace

QJsonObject mediaAnalysisInput(const QString& analysis, const std::vector<Id>& media, const QJsonObject& options) {
    QJsonArray ids;
    for (Id id : media) ids.append(QString::number(id));
    return QJsonObject{{"analysis", analysis}, {"media", ids}, {"options", options}};
}

TaskOutcome runMediaAnalysis(EditorState* state, const QJsonObject& input, const QString& title, QWidget* parent) {
    DialogJobs* jobs = DialogJobs::of(parent);
    if (!jobs) return {};
    return jobs->run(state, QString::fromLatin1(kMediaAnalysisKind), title, input, parent);
}

bool analyseMediaFile(const QString& analysis, const Project& p, const MediaItem& m, const QJsonObject& options,
                      const std::function<void(double)>& progress, const std::atomic<bool>* cancel, QJsonValue* out,
                      std::string* error, const std::atomic<bool>* paused, bool background) {
    return analyse(analysis, p, m, options, progress ? progress : [](double) {}, cancel, out, error, paused, background);
}

namespace {

// One analysis being worked out, and those waiting for it.
struct Flight {
    std::mutex m;
    std::condition_variable cv;
    bool done = false, ok = false, stopped = false;
    QJsonValue value;
    std::string error;
    // The working task's (valid while it works: a waiter reads them only before `done`).
    const std::atomic<bool>* paused = nullptr;
    const std::atomic<bool>* cancel = nullptr;
    bool background = false;
    std::atomic<double> progress{0};  // how far it is, 0 to 1, for those waiting to say
};
std::mutex gFlightsLock;
std::map<std::string, std::shared_ptr<Flight>> gFlights;
std::atomic<int> gWorkRuns{0};

bool held(const std::atomic<bool>* flag) { return flag && flag->load(); }

}  // namespace

bool analyseShared(const std::string& key, const std::atomic<bool>* cancel, const std::atomic<bool>* paused, const SharedWork& work,
                   QJsonValue* out, std::string* error, const std::function<void(double)>& progress, bool background) {
    const std::function<void(double)> report = progress ? progress : [](double) {};
    for (;;) {
        std::shared_ptr<Flight> f;
        bool lead = false;
        {
            std::lock_guard l(gFlightsLock);
            auto& slot = gFlights[key];
            if (!slot) {
                slot = std::make_shared<Flight>();
                slot->paused = paused;
                slot->cancel = cancel;
                slot->background = background;
                lead = true;
            }
            f = slot;
        }
        if (lead) {
            ++gWorkRuns;
            QJsonValue v;
            std::string err;
            const bool ok = work([&](double x) {
                f->progress = std::clamp(x, 0.0, 1.0);
                report(x);
            }, &v, &err);
            {
                std::lock_guard l(gFlightsLock);
                if (const auto it = gFlights.find(key); it != gFlights.end() && it->second == f) gFlights.erase(it);
            }
            {
                std::lock_guard l(f->m);
                f->done = true;
                f->stopped = held(cancel);
                f->ok = ok && !f->stopped;
                f->value = v;
                f->error = err;
            }
            f->cv.notify_all();
            if (out) *out = v;
            if (error) *error = err;
            return ok;
        }
        // Waiting, it says how far the one working on it is (nightly 7 Dec: a Transcribe waiting on Simple mode's
        // background run sat at 0 %). Not waited for: one being stopped, or one paused, which may wait for this task's
        // place; but background work does not take over from a paused task someone asked for, which never waits for
        // background work's place (DialogJobs counts theirs alone): the pause is theirs (nightly 7 Dec: pausing a
        // Transcribe made Simple mode's waiting analysis transcribe the file itself).
        auto mayTakeOver = [&] { return held(f->cancel) || (held(f->paused) && (f->background || !background)); };
        double said = -1;
        std::unique_lock l(f->m);
        while (!f->done && !mayTakeOver()) {
            if (held(cancel)) return false;
            if (const double now = f->progress.load(); now != said) {
                said = now;
                l.unlock();
                report(now);  // (a waiter paused itself waits in here)
                l.lock();
                if (f->done || mayTakeOver()) break;
            }
            f->cv.wait_for(l, std::chrono::milliseconds(20));
        }
        if (f->done) {
            if (f->ok) {
                if (out) *out = f->value;
                return true;
            }
            if (!f->stopped) {
                if (error) *error = f->error;
                return false;
            }
            continue;  // (the one working was stopped: this one works it out now)
        }
        l.unlock();
        ++gWorkRuns;
        return work(report, out, error);
    }
}

int analysisWorkRuns() { return gWorkRuns.load(); }

void registerMediaAnalysisTaskKind() { DialogJobs::registerKind(QString::fromLatin1(kMediaAnalysisKind), {runAnalysis, applyAnalysis, false, nullptr, true}); }

}  // namespace montage
