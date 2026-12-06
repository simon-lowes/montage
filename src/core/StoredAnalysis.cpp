#include "StoredAnalysis.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cstdlib>

namespace montage {

namespace {

struct Named {
    AnalysisKind kind;
    const char* name;
};
constexpr Named kNames[] = {{AnalysisKind::SceneCuts, "cuts"},         {AnalysisKind::Liveliness, "liveliness"},
                            {AnalysisKind::Beats, "beats"},            {AnalysisKind::Transcript, "transcript"},
                            {AnalysisKind::Shots, "shots"},            {AnalysisKind::Visual, "visual"}};

QJsonArray numbers(const std::vector<double>& v) {
    QJsonArray a;
    for (double x : v) a.append(x);
    return a;
}
std::vector<double> numbers(const QJsonValue& v) {
    std::vector<double> out;
    for (const QJsonValue& x : v.toArray())
        if (x.isDouble()) out.push_back(x.toDouble());
    return out;
}

}  // namespace

const char* analysisName(AnalysisKind k) {
    for (const Named& n : kNames)
        if (n.kind == k) return n.name;
    return "";
}

bool analysisFromName(const std::string& name, AnalysisKind* out) {
    for (const Named& n : kNames)
        if (name == n.name) {
            if (out) *out = n.kind;
            return true;
        }
    return false;
}

bool analysisNeedsModel(AnalysisKind k) {
    return k == AnalysisKind::Transcript || k == AnalysisKind::Shots || k == AnalysisKind::Visual;
}

bool StoredAnalysis::has(AnalysisKind k) const { return std::find(done.begin(), done.end(), analysisName(k)) != done.end(); }

bool StoredAnalysis::tried(AnalysisKind k) const { return has(k) || failed.count(analysisName(k)); }

void StoredAnalysis::markDone(AnalysisKind k) {
    failed.erase(analysisName(k));
    if (!has(k)) done.push_back(analysisName(k));
}

void StoredAnalysis::markFailed(AnalysisKind k, const std::string& why) {
    if (!has(k)) failed[analysisName(k)] = why;
}

std::vector<double> smoothLiveliness(const std::vector<double>& score) {
    const size_t windows = score.size();
    std::vector<double> smooth(windows, 0.0);
    for (size_t w = 0; w < windows; ++w) {
        double acc = 0, n = 0;
        for (int d = -2; d <= 2; ++d) {
            const long j = long(w) + d;
            if (j < 0 || j >= long(windows)) continue;
            const double wt = 3 - std::abs(d);
            acc += score[size_t(j)] * wt, n += wt;
        }
        smooth[w] = acc / n;
    }
    return smooth;
}

std::vector<double> livelinessCurve(const StoredAnalysis& a, double soundWeight, double motionWeight) {
    if (!a.has(AnalysisKind::Liveliness)) return {};
    const size_t windows = std::max(a.loudness.size(), a.movement.size());
    std::vector<double> score(windows, 0.0);
    for (size_t w = 0; w < windows; ++w)
        score[w] = soundWeight * (w < a.loudness.size() ? a.loudness[w] : 0.0) + motionWeight * (w < a.movement.size() ? a.movement[w] : 0.0);
    return smoothLiveliness(score);
}

std::string storedAnalysisToJson(const StoredAnalysis& a) {
    QJsonObject o;
    QJsonArray done;
    for (const std::string& d : a.done) done.append(QString::fromStdString(d));
    o["done"] = done;
    if (!a.failed.empty()) {
        QJsonObject f;
        for (const auto& [k, why] : a.failed) f[QString::fromStdString(k)] = QString::fromStdString(why);
        o["failed"] = f;
    }
    if (!a.cuts.empty()) o["cuts"] = numbers(a.cuts);
    if (!a.loudness.empty()) o["loudness"] = numbers(a.loudness);
    if (!a.movement.empty()) o["movement"] = numbers(a.movement);
    if (a.lufs != 0) o["lufs"] = a.lufs;
    if (!a.beats.empty()) {
        o["tempo"] = a.tempo;
        o["beats"] = numbers(a.beats);
        o["downbeats"] = numbers(a.downbeats);
        o["beatsPerBar"] = a.beatsPerBar;
        o["beatsDuration"] = a.beatsDuration;
    }
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}

bool storedAnalysisFromJson(const std::string& json, StoredAnalysis& out) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return false;
    const QJsonObject o = doc.object();
    StoredAnalysis a;
    for (const QJsonValue& d : o.value("done").toArray()) {
        const std::string name = d.toString().toStdString();
        // (An analysis a later Montage makes is kept as it is, so that saving does not lose it.)
        if (!name.empty() && std::find(a.done.begin(), a.done.end(), name) == a.done.end()) a.done.push_back(name);
    }
    const QJsonObject f = o.value("failed").toObject();
    for (auto it = f.begin(); it != f.end(); ++it) a.failed[it.key().toStdString()] = it.value().toString().toStdString();
    a.cuts = numbers(o.value("cuts"));
    a.loudness = numbers(o.value("loudness"));
    a.movement = numbers(o.value("movement"));
    a.lufs = o.value("lufs").toDouble();
    a.beats = numbers(o.value("beats"));
    if (!a.beats.empty()) {
        a.tempo = o.value("tempo").toDouble();
        a.downbeats = numbers(o.value("downbeats"));
        a.beatsPerBar = std::clamp(o.value("beatsPerBar").toInt(4), 1, 16);  // (as many as a bar has)
        a.beatsDuration = o.value("beatsDuration").toDouble();
    }
    out = std::move(a);
    return true;
}

bool analysisApplies(const MediaItem& m, AnalysisKind k) {
    if (m.path.empty() || m.subclipOf) return false;  // nested sequences, and subclips (their parent is analysed)
    const bool video = m.kind == MediaKind::Video && m.hasVideo;
    switch (k) {
    case AnalysisKind::SceneCuts:
    case AnalysisKind::Liveliness:
    case AnalysisKind::Shots:
    case AnalysisKind::Visual: return video;
    case AnalysisKind::Beats: return m.kind == MediaKind::Audio && m.hasAudio;
    case AnalysisKind::Transcript: return (m.kind == MediaKind::Video || m.kind == MediaKind::Audio) && m.hasAudio;
    }
    return false;
}

bool analysisDone(const MediaItem& m, AnalysisKind k) {
    if (m.analysis && m.analysis->has(k)) return true;
    // Made in Full mode, or before Simple mode noted it: the result itself is there.
    switch (k) {
    case AnalysisKind::Transcript: return bool(m.transcript);
    case AnalysisKind::Shots: return !m.shots.empty();
    case AnalysisKind::Visual: return m.visual && !m.visual->samples.empty();
    default: return false;
    }
}

bool analysisFailed(const MediaItem& m, AnalysisKind k) {
    return !analysisDone(m, k) && m.analysis && m.analysis->failed.count(analysisName(k));
}

AnalysisReadiness analysisReadiness(const Project& p, AnalysisKind k, const std::vector<Id>& media) {
    AnalysisReadiness r;
    auto count = [&](const MediaItem& m) {
        if (!analysisApplies(m, k)) return;
        ++r.total;
        if (analysisDone(m, k)) ++r.done;
        else if (analysisFailed(m, k)) ++r.failed;
    };
    if (media.empty()) {
        for (const MediaItem& m : p.media) count(m);
    } else {
        for (Id id : media)
            if (const MediaItem* m = p.findMedia(id)) count(*m);
    }
    return r;
}

std::vector<AnalysisKind> analysesWanted(const MediaItem& m, bool withModels) {
    std::vector<AnalysisKind> out;
    for (AnalysisKind k : kAllAnalyses)
        if ((withModels || !analysisNeedsModel(k)) && analysisApplies(m, k) && !analysisDone(m, k) && !analysisFailed(m, k))
            out.push_back(k);
    return out;
}

namespace {

void forget(StoredAnalysis& a, AnalysisKind k) {
    std::erase(a.done, std::string(analysisName(k)));
    a.failed.erase(analysisName(k));
}

std::shared_ptr<const StoredAnalysis> keptOrNull(StoredAnalysis a) {
    if (a.done.empty() && a.failed.empty()) return nullptr;
    return std::make_shared<const StoredAnalysis>(std::move(a));
}

}  // namespace

std::shared_ptr<const StoredAnalysis> storedAnalysisForPart(const StoredAnalysis& in, double shift, double span, bool sameSound) {
    StoredAnalysis a = in;
    const double end = shift + span;
    auto moved = [&](const std::vector<double>& times, bool keepStart) {
        std::vector<double> out;
        for (double t : times)
            if ((keepStart ? t >= shift : t > shift) && t < end) out.push_back(t - shift);
        return out;
    };
    a.cuts = moved(a.cuts, false);  // (a shot change at the copy's first frame is no change)
    if (!a.beats.empty()) {
        a.beats = moved(a.beats, true);
        a.downbeats = moved(a.downbeats, true);
        a.beatsDuration = std::clamp(a.beatsDuration - shift, 0.0, span);
    }
    // Each score covers a half second from the file's start: a copy from elsewhere, or with other sound, is scored again.
    const size_t windows = std::max(a.loudness.size(), a.movement.size());
    const bool whole = shift <= 1e-6 && (windows == 0 || span > (double(windows) - 1) * kAnalysisStep - 1e-6);
    if (!whole || !sameSound) {
        a.loudness.clear();
        a.movement.clear();
        a.lufs = 0;
        forget(a, AnalysisKind::Liveliness);
    }
    forget(a, AnalysisKind::Visual);  // (the copy's index is made again)
    return keptOrNull(std::move(a));
}

std::shared_ptr<const StoredAnalysis> storedAnalysisRelinked(const StoredAnalysis& in) {
    StoredAnalysis a = in;
    a.failed.clear();
    auto zero = [](const std::vector<double>& v) { return std::all_of(v.begin(), v.end(), [](double x) { return x == 0; }); };
    if (a.has(AnalysisKind::Liveliness) && zero(a.loudness) && zero(a.movement) && a.lufs == 0) {
        a.loudness.clear();
        a.movement.clear();
        forget(a, AnalysisKind::Liveliness);
    }
    return keptOrNull(std::move(a));
}

}  // namespace montage
