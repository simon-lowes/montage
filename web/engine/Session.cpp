#include "Session.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <algorithm>
#include <cmath>
#include <utility>

#include "HeadlessGui.h"
#include "WebMedia.h"
#include "core/EditOps.h"
#include "core/ProjectIO.h"
#include "core/ProposedEdit.h"
#include "core/Recipe.h"
#include "core/SimpleStory.h"
#include "core/StarterPack.h"
#include "core/StoredAnalysis.h"
#include "media/Beats.h"
#include "media/Loudness.h"
#include "media/MediaReader.h"
#include "media/Reframe.h"
#include "render/Liveliness.h"
#include "render/Titles.h"

namespace montage::web {

namespace {

std::string toJsonString(const QJsonObject& o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}

std::string toJsonString(const QJsonArray& a) {
    return QJsonDocument(a).toJson(QJsonDocument::Compact).toStdString();
}

bool parseObj(const std::string& text, QJsonObject& out, std::string* err = nullptr) {
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(text), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (err) *err = pe.error != QJsonParseError::NoError ? pe.errorString().toStdString() : "Expected a JSON object";
        return false;
    }
    out = doc.object();
    return true;
}

bool parseArr(const std::string& text, QJsonArray& out) {
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(text), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isArray()) return false;
    out = doc.array();
    return true;
}

QJsonArray toDoubleArr(const std::vector<double>& v) {
    QJsonArray a;
    for (double x : v) a.append(x);
    return a;
}

edit::Edge parseEdge(const QString& s) {
    return s.compare(QStringLiteral("in"), Qt::CaseInsensitive) == 0 ? edit::Edge::In : edit::Edge::Out;
}

std::string clipText(const Clip& c) {
    return c.generator.s("text");
}

Rational fpsToRational(double fps) {
    if (fps <= 0 || !std::isfinite(fps)) return Rational{30, 1};
    if (std::fabs(fps - 23.976) < 0.02) return Rational{24000, 1001};
    if (std::fabs(fps - 29.97) < 0.02) return Rational{30000, 1001};
    if (std::fabs(fps - 59.94) < 0.02) return Rational{60000, 1001};
    const int n = std::max(1, int(std::lround(fps)));
    return Rational{n, 1};
}

}  // namespace

ideas::RecipeList Session::webRecipes() {
    ideas::RecipeList kept;
    const unsigned blocked = ideas::NeedTranscript | ideas::NeedShots | ideas::NeedVisualIndex;
    for (const auto& r : ideas::builtinRecipes()) {
        if (!r) continue;
        if ((r->needs() & blocked) != 0) continue;
        if (r->id() == "steady-shots") continue;  // owner ruling, 31 Dec 2026
        kept.push_back(r);
    }
    return kept;
}

std::string Session::errJson(const std::string& msg) {
    return toJsonString(QJsonObject{{"ok", false}, {"error", QString::fromStdString(msg)}});
}

Session::Session() : project_(makeDefaultProject()) {
    if (project_.sequences.empty()) {
        Sequence seq;
        seq.id = project_.newId();
        seq.name = "Simple";
        seq.width = 1920;
        seq.height = 1080;
        seq.fps = Rational{30, 1};
        project_.sequences.push_back(std::move(seq));
        project_.activeSequence = project_.sequences.front().id;
    }
    generator_ = std::make_unique<ideas::IdeaGenerator>(webRecipes(), seed_);
    generator_->setPreferences(prefs_, false);
}

std::string Session::addMedia(const std::string& json) {
    QJsonObject o;
    std::string err;
    if (!parseObj(json, o, &err)) return errJson(err);

    MediaItem m;
    m.id = project_.newId();
    m.path = o.value("path").toString().toStdString();
    m.name = o.value("name").toString().toStdString();
    const QString kind = o.value("kind").toString();
    if (kind == QLatin1String("video")) {
        m.kind = MediaKind::Video;
        m.hasVideo = true;
        m.hasAudio = o.value("hasAudio").toBool(false);
    } else if (kind == QLatin1String("still") || kind == QLatin1String("image")) {
        m.kind = MediaKind::Image;
        m.hasVideo = true;
        m.hasAudio = false;
    } else if (kind == QLatin1String("audio")) {
        m.kind = MediaKind::Audio;
        m.hasVideo = false;
        m.hasAudio = true;
    } else {
        return errJson("Unknown media kind");
    }
    m.duration = o.value("duration").toDouble(0);
    m.width = o.value("width").toInt(0);
    m.height = o.value("height").toInt(0);
    const double fps = o.value("fps").toDouble(m.kind == MediaKind::Audio ? 0.0 : 30.0);
    m.fps = fps > 0 ? fpsToRational(fps) : Rational{0, 1};
    m.sampleRate = m.hasAudio ? kSoundRate : 0;

    if (m.kind == MediaKind::Video || m.kind == MediaKind::Image) {
        setPictureFacts(m.path, m.duration, m.fps.valid() ? m.fps.toDouble() : 30.0,
                        m.kind == MediaKind::Image, m.width > 0 ? m.width : kFrameW,
                        m.height > 0 ? m.height : kFrameH);
    }
    const Id id = m.id;
    project_.media.push_back(std::move(m));
    return toJsonString(QJsonObject{{"ok", true}, {"id", double(id)}});
}

void Session::addFrames(const std::string& path, const std::vector<double>& times, const uint8_t* rgba, size_t count) {
    montage::web::addFrames(path, times, rgba, count);
}

void Session::setSound(const std::string& path, std::vector<float> stereo48k) {
    montage::web::setSound(path, std::move(stereo48k));
}

std::string Session::analyse(double idVal) {
    const Id id = Id(idVal);
    MediaItem* m = project_.findMedia(id);
    if (!m) return errJson("Media item not found");

    StoredAnalysis a;
    if (m->analysis) a = *m->analysis;

    QJsonArray doneArr;
    QJsonObject failedObj;

    if (m->kind == MediaKind::Video) {
        // Only run picture analyses if frames exist; otherwise fail plainly with the exact desktop string.
        const PictureEntry* pic = findPictures(m->path);
        if (!pic || pic->times.empty()) {
            const std::string why = "Its pictures could not be read";
            a.markFailed(AnalysisKind::SceneCuts, why);
            a.markFailed(AnalysisKind::Liveliness, why);
            failedObj.insert("cuts", QString::fromStdString(why));
            failedObj.insert("liveliness", QString::fromStdString(why));
        } else {
            std::vector<double> cuts;
            std::string err;
            if (analyseSceneCuts(*m, cuts, {}, nullptr, &err)) {
                a.cuts = std::move(cuts);
                a.markDone(AnalysisKind::SceneCuts);
                doneArr.append("cuts");
            } else {
                const std::string why = err.empty() ? "Its pictures could not be read" : err;
                a.markFailed(AnalysisKind::SceneCuts, why);
                failedObj.insert("cuts", QString::fromStdString(why));
            }

            LivelinessResult lr;
            err.clear();
            if (analyseLiveliness(*m, lr, {}, nullptr, &err)) {
                a.loudness = std::move(lr.loudness);
                a.movement = std::move(lr.movement);
                a.lufs = lr.lufs;
                a.markDone(AnalysisKind::Liveliness);
                doneArr.append("liveliness");
            } else {
                const std::string why = err.empty() ? "Its pictures could not be read" : err;
                a.markFailed(AnalysisKind::Liveliness, why);
                failedObj.insert("liveliness", QString::fromStdString(why));
            }
            keepFramesEvery(m->path, 0.25);
        }
    } else if (m->kind == MediaKind::Image) {
        a.markDone(AnalysisKind::SceneCuts);
        a.markDone(AnalysisKind::Liveliness);
        doneArr.append("cuts");
        doneArr.append("liveliness");
    } else if (m->kind == MediaKind::Audio) {
        if (findSound(m->path)) {
            LoudnessMeter meter(kSoundRate);
            const bool read = reading::soundStereoBlocks(m->path, kSoundRate, kSoundRate, [&](const std::vector<float>& s) {
                meter.add(s.data(), int64_t(s.size() / 2));
                return true;
            });
            if (const LoudnessResult r = meter.result(); read && r.valid) a.lufs = r.integrated;
            if (m->duration >= ideas::kMinMusicSeconds) {
                std::string err;
                const BeatGrid g = detectBeatsInFile(m->path, nullptr, &err);
                if (!g.empty()) {
                    a.tempo = g.tempo;
                    a.beats = g.beats;
                    a.downbeats = g.downbeats;
                    a.beatsPerBar = g.beatsPerBar;
                    a.beatsDuration = g.duration;
                    a.markDone(AnalysisKind::Beats);
                    doneArr.append("beats");
                } else {
                    const std::string why = err.empty() ? "No beat was found" : err;
                    a.markFailed(AnalysisKind::Beats, why);
                    failedObj.insert("beats", QString::fromStdString(why));
                }
            }
        } else {
            const std::string why = "Its sound could not be read";
            a.markFailed(AnalysisKind::Beats, why);
            failedObj.insert("beats", QString::fromStdString(why));
        }
    }

    m->analysis = std::make_shared<StoredAnalysis>(std::move(a));
    return toJsonString(QJsonObject{{"ok", true}, {"done", doneArr}, {"failed", failedObj}});
}

std::string Session::rememberIdea(const ideas::Idea& idea) {
    offered_[idea.key] = idea;
    QJsonObject o;
    o.insert("key", QString::fromStdString(idea.key));
    o.insert("recipe", QString::fromStdString(idea.recipe));
    o.insert("title", QString::fromStdString(idea.recipeName.empty() ? idea.plan.title : idea.recipeName));
    o.insert("why", QString::fromStdString(idea.why));
    o.insert("seconds", idea.seconds);
    o.insert("shape", QString::fromStdString(ideas::shapeName(idea.settings.shape)));
    o.insert("pace", QString::fromStdString(ideas::paceName(idea.settings.pace)));
    o.insert("order", QString::fromStdString(ideas::orderName(idea.settings.order)));
    o.insert("music", double(idea.settings.music));

    const auto moments = !idea.plan.moments.empty()
        ? idea.plan.moments
        : (idea.plan.polished
               ? proposal::momentsOf(project_, idea.plan.polished->cut)
               : (project_.active() ? proposal::momentsOf(project_, *project_.active()) : std::vector<proposal::Moment>{}));
    QJsonArray mediaPaths;
    for (const auto& mom : moments) {
        if (mediaPaths.size() >= 6) break;
        const MediaItem* m = project_.findMedia(mom.media);
        if (!m || (m->kind != MediaKind::Video && m->kind != MediaKind::Image)) continue;
        mediaPaths.append(QString::fromStdString(m->path));
    }
    o.insert("mediaPaths", mediaPaths);
    o.insert("momentCount", int(moments.size()));
    o.insert("hasMusic", idea.plan.polish.music != 0 || idea.settings.music != 0);
    o.insert("hasTitle", !idea.plan.polish.title.empty() || idea.recipe == "add-title");
    return toJsonString(o);
}

std::string Session::ideas(int count) {
    const ideas::Material mat = ideas::materialOf(project_, project_.activeSequence);
    const auto list = generator_->first(mat, std::max(1, count));
    QJsonArray arr;
    for (const auto& idea : list) {
        QJsonObject o;
        parseObj(rememberIdea(idea), o);
        arr.append(o);
    }
    return toJsonString(arr);
}

std::string Session::nextIdea(const std::string& onScreenJson) {
    std::vector<ideas::Idea> onScreen;
    QJsonArray keys;
    if (parseArr(onScreenJson, keys)) {
        for (const auto& v : keys) {
            const std::string k = v.toString().toStdString();
            if (auto it = offered_.find(k); it != offered_.end()) onScreen.push_back(it->second);
        }
    }
    const ideas::Material mat = ideas::materialOf(project_, project_.activeSequence);
    const auto got = generator_->next(mat, onScreen);
    if (!got) return "null";
    return rememberIdea(*got);
}

std::string Session::previewIdea(const std::string& key) {
    auto it = offered_.find(key);
    if (it == offered_.end()) return errJson("Idea not found");
    Project copy;
    Id seqId = 0;
    std::string err;
    if (!proposal::preview(project_, it->second.plan, copy, &seqId, &err)) return errJson(err);
    const Sequence* s = copy.findSequence(seqId);
    if (!s) return errJson("Preview sequence missing");
    std::string json = sequenceOf(copy, *s);
    previewProject_ = std::make_unique<Project>(std::move(copy));
    previewSeqId_ = seqId;
    return json;
}

std::string Session::useIdea(const std::string& key) {
    auto it = offered_.find(key);
    if (it == offered_.end()) return errJson("Idea not found");
    ProjectState before = history_.state(project_);
    std::string err;
    const Id seqId = proposal::apply(project_, it->second.plan, &err);
    if (!seqId) return errJson(err.empty() ? "Could not apply idea" : err);
    project_.activeSequence = seqId;
    const ideas::Material mat = ideas::materialOf(project_, project_.activeSequence);
    generator_->used(mat, it->second);
    prefs_.learnUsed(it->second, project_);
    history_.push("Use idea", std::move(before));
    return sequence();
}

std::string Session::dismissIdea(const std::string& key, int reasons) {
    auto it = offered_.find(key);
    if (it == offered_.end()) return errJson("Idea not found");
    const ideas::Idea idea = it->second;
    const ideas::Material mat = ideas::materialOf(project_, project_.activeSequence);
    generator_->dismiss(mat, idea, unsigned(std::max(0, reasons)));
    prefs_.learnDismissed(idea, unsigned(std::max(0, reasons)), project_);
    const std::string title = idea.recipeName.empty() ? idea.plan.title : idea.recipeName;
    proposal::dismiss(idea.key, title);
    if (idea.fingerprint != idea.key) proposal::dismiss(idea.fingerprint, title);
    auto addUnique = [&](const std::string& fp) {
        for (const auto& d : dismissed_)
            if (d.fingerprint == fp) return;
        dismissed_.push_back(proposal::Dismissed{fp, title});
    };
    addUnique(idea.key);
    if (!idea.fingerprint.empty() && idea.fingerprint != idea.key) addUnique(idea.fingerprint);
    offered_.erase(it);
    return toJsonString(QJsonObject{{"ok", true}});
}

std::string Session::adjustIdea(const std::string& key, const std::string& settingsJson) {
    auto it = offered_.find(key);
    if (it == offered_.end()) return errJson("Idea not found");
    QJsonObject o;
    std::string err;
    if (!parseObj(settingsJson, o, &err)) return errJson(err);
    ideas::Settings s = ideas::settingsFromJson(o);
    const ideas::Material mat = ideas::materialOf(project_, project_.activeSequence);
    const auto got = generator_->adjusted(mat, it->second, s);
    if (!got) return errJson("Could not adjust idea");
    return rememberIdea(*got);
}

std::string Session::edit(const std::string& actionJson) {
    QJsonObject o;
    std::string err;
    if (!parseObj(actionJson, o, &err)) return errJson(err);
    Sequence* seq = project_.active();
    if (!seq) return errJson("No active sequence");
    const QString op = o.value("op").toString();

    ProjectState before = history_.state(project_);
    edit::Result r = edit::Result::fail("Unknown edit operation");

    if (op == QLatin1String("add")) {
        r = simple::addToStory(project_, *seq, Id(o.value("media").toDouble()), o.value("index").toInt(-1));
    } else if (op == QLatin1String("addMusic")) {
        r = simple::addMusic(project_, *seq, Id(o.value("media").toDouble()), FrameTime(o.value("at").toDouble(0)));
    } else if (op == QLatin1String("addVoice")) {
        r = simple::addVoice(project_, *seq, Id(o.value("media").toDouble()), FrameTime(o.value("at").toDouble(0)));
    } else if (op == QLatin1String("addTitle")) {
        r = simple::addTitle(project_, *seq, FrameTime(o.value("at").toDouble(0)), o.value("text").toString().toStdString());
    } else if (op == QLatin1String("move")) {
        r = simple::moveInStory(project_, *seq, Id(o.value("clip").toDouble()), o.value("index").toInt(0));
    } else if (op == QLatin1String("trim")) {
        r = simple::trimClip(project_, *seq, Id(o.value("clip").toDouble()), parseEdge(o.value("edge").toString()),
                             FrameTime(o.value("delta").toDouble(0)));
    } else if (op == QLatin1String("split")) {
        r = simple::splitAt(project_, *seq, FrameTime(o.value("frame").toDouble(0)));
    } else if (op == QLatin1String("remove")) {
        r = simple::removeClip(project_, *seq, Id(o.value("clip").toDouble()));
    } else if (op == QLatin1String("moveOnRow")) {
        r = simple::moveOnRow(project_, *seq, Id(o.value("clip").toDouble()), FrameTime(o.value("delta").toDouble(0)));
    } else if (op == QLatin1String("swapOnRow")) {
        r = simple::swapOnRow(project_, *seq, Id(o.value("clip").toDouble()), Id(o.value("other").toDouble()));
    } else if (op == QLatin1String("setVolume")) {
        r = simple::setVolume(project_, *seq, Id(o.value("clip").toDouble()), o.value("db").toDouble(0));
    } else if (op == QLatin1String("setSpeed")) {
        r = simple::setSpeed(project_, *seq, Id(o.value("clip").toDouble()), o.value("speed").toDouble(1.0));
    } else if (op == QLatin1String("setFill")) {
        r = simple::setFill(project_, *seq, Id(o.value("clip").toDouble()), o.value("fill").toBool(false));
    } else if (op == QLatin1String("setText")) {
        r = simple::setText(project_, *seq, Id(o.value("clip").toDouble()), o.value("text").toString().toStdString());
    } else if (op == QLatin1String("setFade")) {
        r = simple::setFade(project_, *seq, Id(o.value("clip").toDouble()), parseEdge(o.value("edge").toString()),
                            o.value("on").toBool(false));
    } else if (op == QLatin1String("setDissolveAfter")) {
        r = simple::setDissolveAfter(project_, *seq, Id(o.value("clip").toDouble()), o.value("on").toBool(false));
    } else if (op == QLatin1String("setLook")) {
        r = simple::setLook(project_, *seq, Id(o.value("clip").toDouble()), o.value("look").toString().toStdString());
    } else if (op == QLatin1String("addStarterTitle")) {
        r = simple::addTitle(project_, *seq, FrameTime(o.value("at").toDouble(0)), {});
        if (r.ok && !r.created.empty()) {
            if (Clip* c = edit::clipById(*seq, r.created.front())) {
                starter::TitleStyle style;
                style.id = o.value("id").toString();
                style.name = o.value("name").toString();
                const QJsonObject pObj = o.value("params").toObject();
                for (auto it = pObj.begin(); it != pObj.end(); ++it) {
                    style.params[it.key().toStdString()] = it.value().toDouble();
                }
                const QJsonObject sObj = o.value("strings").toObject();
                for (auto it = sObj.begin(); it != sObj.end(); ++it) {
                    style.strings[it.key().toStdString()] = it.value().toString().toStdString();
                }
                c->generator = starter::titleEffect(style, c->generator.id);
            }
        }
    }

    if (!r.ok) return errJson(r.error.empty() ? "Edit refused" : r.error);
    history_.push(op.toStdString(), std::move(before));
    return sequence();
}

std::string Session::undo() {
    history_.undo(project_);
    return sequence();
}

std::string Session::redo() {
    history_.redo(project_);
    return sequence();
}

std::string Session::sequenceOf(const Project& p, const Sequence& s) const {
    const simple::Story st = simple::storyOf(p, s);
    auto rowToJson = [&](const std::vector<simple::RowClip>& row) {
        QJsonArray arr;
        for (const simple::RowClip& rc : row) {
            const auto loc = edit::locate(s, rc.clip);
            if (!loc) continue;
            const Track* tr = trackAt(s, loc->track);
            if (!tr || loc->index >= tr->clips.size()) continue;
            const Clip& c = tr->clips[loc->index];
            const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
            QJsonObject o;
            o.insert("id", double(c.id));
            o.insert("soundId", double(rc.sound));
            o.insert("mediaId", double(c.mediaId));
            o.insert("name", QString::fromStdString(m ? m->name : std::string{}));
            o.insert("path", QString::fromStdString(m ? m->path : std::string{}));
            o.insert("start", double(rc.start));
            o.insert("frames", double(rc.duration));
            o.insert("in", c.sourceIn);
            o.insert("speed", c.speed);
            o.insert("volumeDb", simple::volumeOf(s, rc.clip));
            o.insert("fill", simple::fillOf(s, rc.clip));
            o.insert("look", QString::fromStdString(simple::lookOf(s, rc.clip)));
            o.insert("openIn", simple::openEdge(s, rc.clip, edit::Edge::In));
            o.insert("openOut", simple::openEdge(s, rc.clip, edit::Edge::Out));
            o.insert("fadeIn", simple::fadeOf(s, rc.clip, edit::Edge::In));
            o.insert("fadeOut", simple::fadeOf(s, rc.clip, edit::Edge::Out));
            o.insert("dissolveAfter", simple::dissolveAfter(s, rc.clip));
            o.insert("text", QString::fromStdString(clipText(c)));
            const bool hasAnimIn = c.isGenerator() && c.generator.p("anim_in", 0, 0) > 0;
            const bool hasAnimOut = c.isGenerator() && c.generator.p("anim_out", 0, 0) > 0;
            const bool hasTextAnim = c.isGenerator() && c.generator.p("text_anim", 0, 0) > 0;
            const bool hasTextAnimOut = c.isGenerator() && c.generator.p("text_anim_out", 0, 0) > 0;
            o.insert("animIn", hasAnimIn || hasTextAnim);
            o.insert("animOut", hasAnimOut || hasTextAnimOut);
            o.insert("kinetic", hasTextAnim);
            o.insert("animInSec", std::max(hasAnimIn ? c.generator.p("anim_in_dur", 0, 0.5) : 0.0,
                                           hasTextAnim ? c.generator.p("text_anim_dur", 0, 1.0) : 0.0));
            o.insert("animOutSec", std::max(hasAnimOut ? c.generator.p("anim_out_dur", 0, 0.5) : 0.0,
                                            hasTextAnimOut ? c.generator.p("text_anim_out_dur", 0, 0.6) : 0.0));
            o.insert("fullModeWork", rc.fullModeWork);
            arr.append(o);
        }
        return arr;
    };
    QJsonObject rows;
    rows.insert("story", rowToJson(st.story));
    rows.insert("titles", rowToJson(st.titles));
    rows.insert("music", rowToJson(st.music));
    rows.insert("voice", rowToJson(st.voice));

    QJsonObject out;
    out.insert("ok", true);
    out.insert("fps", s.fps.toDouble());
    out.insert("width", s.width);
    out.insert("height", s.height);
    out.insert("frames", double(s.duration()));
    out.insert("canUndo", history_.canUndo());
    out.insert("canRedo", history_.canRedo());
    out.insert("rows", rows);
    return toJsonString(out);
}

std::string Session::sequence() const {
    const Sequence* s = project_.active();
    if (!s) return errJson("No active sequence");
    return sequenceOf(project_, *s);
}

std::string Session::looks() const {
    QJsonArray arr;
    for (const simple::Look& l : simple::looks()) {
        arr.append(QJsonObject{{"id", QString::fromStdString(l.id)}, {"name", QString::fromStdString(l.name)}});
    }
    return toJsonString(arr);
}

std::string Session::exportProject() const {
    Project copy = project_;
    for (MediaItem& m : copy.media) {
        if (m.path.empty()) continue;
        const size_t slash = m.path.rfind('/');
        if (slash != std::string::npos && slash + 1 < m.path.size()) {
            m.path = m.path.substr(slash + 1);
        }
    }
    return montage::projectToJson(copy);
}

std::vector<uint8_t> Session::titleImage(double clipIdVal, int w, int h, double frame) const {
    if (w <= 0 || h <= 0) return {};
    const Id clipId = Id(clipIdVal);
    auto findClip = [&](const Sequence* seq) -> const Clip* {
        if (!seq) return nullptr;
        const auto loc = edit::locate(*seq, clipId);
        if (!loc) return nullptr;
        const Track* tr = trackAt(*seq, loc->track);
        if (!tr || loc->index >= tr->clips.size()) return nullptr;
        return &tr->clips[loc->index];
    };
    const Sequence* seq = project_.active();
    const Clip* c = findClip(seq);
    if (!c && previewProject_) {
        seq = previewProject_->findSequence(previewSeqId_);
        c = findClip(seq);
    }
    if (!c || !seq || c->generator.type != "title") return {};

    ensureHeadlessGui();
    const double scale = double(h) / double(std::max(1, seq->height));
    const FrameTime atFrame = frame < 0 ? std::max<FrameTime>(0, c->duration / 2) : FrameTime(std::llround(frame));
    const Image img = montage::renderTitle(
        c->generator, atFrame, w, h, scale, c->duration, seq->fps.toDouble());
    std::vector<uint8_t> out(size_t(w) * size_t(h) * 4, 0);
    if (img.width != w || img.height != h) return out;
    for (size_t i = 0; i < size_t(w) * size_t(h); ++i) {
        const float r = img.px[i * 4 + 0];
        const float g = img.px[i * 4 + 1];
        const float b = img.px[i * 4 + 2];
        const float a = std::clamp(img.px[i * 4 + 3], 0.0f, 1.0f);
        if (a <= 1e-6f) continue;
        const float inv = 1.0f / a;
        out[i * 4 + 0] = static_cast<uint8_t>(std::lround(std::clamp(r * inv, 0.0f, 1.0f) * 255.0f));
        out[i * 4 + 1] = static_cast<uint8_t>(std::lround(std::clamp(g * inv, 0.0f, 1.0f) * 255.0f));
        out[i * 4 + 2] = static_cast<uint8_t>(std::lround(std::clamp(b * inv, 0.0f, 1.0f) * 255.0f));
        out[i * 4 + 3] = static_cast<uint8_t>(std::lround(a * 255.0f));
    }
    return out;
}

std::string Session::reframe(double clipIdVal, const std::string& shape) const {
    (void)shape;
    const Id clipId = Id(clipIdVal);
    const Sequence* seq = project_.active();
    double from = 0.0;
    auto fallback = [&]() {
        QJsonArray arr;
        arr.append(QJsonObject{{"t", from}, {"x", 0.5}, {"y", 0.5}, {"weight", 0.0}});
        return toJsonString(arr);
    };
    if (!seq) return fallback();
    const auto loc = edit::locate(*seq, clipId);
    if (!loc) return fallback();
    const Track* tr = trackAt(*seq, loc->track);
    if (!tr || loc->index >= tr->clips.size()) return fallback();
    const Clip& c = tr->clips[loc->index];
    const MediaItem* m = c.mediaId ? project_.findMedia(c.mediaId) : nullptr;
    const double fps = seq->fps.toDouble() > 0 ? seq->fps.toDouble() : 30.0;
    from = c.sourceIn / fps;
    const double to = (c.sourceIn + double(c.duration) * (c.speed > 0 ? c.speed : 1.0)) / fps;
    if (!m || m->kind != MediaKind::Video || !findPictures(m->path)) return fallback();

    std::string err;
    const std::vector<SubjectPoint> raw = montage::findSubject(m->path, from, to, 0.5, {}, nullptr, &err);
    const std::vector<SubjectPoint> pts = montage::smoothSubjectPath(raw, 1.5);
    if (pts.empty()) return fallback();
    QJsonArray arr;
    for (const SubjectPoint& pt : pts) {
        arr.append(QJsonObject{{"t", pt.t}, {"x", pt.x}, {"y", pt.y}, {"weight", pt.weight}});
    }
    return toJsonString(arr);
}

std::string Session::measureLoudness(const std::vector<float>& stereo48k) const {
    if (stereo48k.size() < 2) return toJsonString(QJsonObject{{"integrated", -70.0}, {"truePeakDb", -96.0}, {"valid", false}});
    const double weights[2] = {1.0, 1.0};
    const LoudnessResult r = montage::measureLoudness(stereo48k.data(), int64_t(stereo48k.size() / 2), 2, weights, kSoundRate);
    return toJsonString(QJsonObject{{"integrated", r.integrated}, {"truePeakDb", r.truePeakDb}, {"valid", r.valid}});
}

std::string Session::preferences() const {
    QJsonArray d;
    for (const auto& item : dismissed_) {
        d.append(QJsonObject{{"fingerprint", QString::fromStdString(item.fingerprint)},
                             {"title", QString::fromStdString(item.title)}});
    }
    return toJsonString(QJsonObject{{"prefs", prefs_.toJson()}, {"dismissed", d}});
}

std::string Session::setPreferences(const std::string& json) {
    QJsonObject o;
    std::string err;
    if (!parseObj(json, o, &err)) return errJson(err);
    if (o.contains("prefs") && o.value("prefs").isObject()) {
        prefs_ = ideas::IdeaPreferences::fromJson(o.value("prefs").toObject());
    }
    proposal::clearDismissed();
    dismissed_.clear();
    if (o.contains("dismissed") && o.value("dismissed").isArray()) {
        for (const auto& v : o.value("dismissed").toArray()) {
            const QJsonObject d = v.toObject();
            const std::string fp = d.value("fingerprint").toString().toStdString();
            const std::string title = d.value("title").toString().toStdString();
            if (!fp.empty()) {
                proposal::dismiss(fp, title);
                dismissed_.push_back(proposal::Dismissed{fp, title});
            }
        }
    }
    generator_->setPreferences(prefs_, false);
    return toJsonString(QJsonObject{{"ok", true}});
}

std::string Session::forgetPreferences() {
    prefs_ = ideas::IdeaPreferences{};
    dismissed_.clear();
    proposal::clearDismissed();
    generator_->setPreferences(prefs_, false);
    return toJsonString(QJsonObject{{"ok", true}});
}

double Session::bytesHeld() const {
    return double(montage::web::bytesHeld());
}

}  // namespace montage::web
