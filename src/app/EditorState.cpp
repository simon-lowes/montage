#include "EditorState.h"
#include "core/ProjectCompat.h"

#include "core/TrackGroups.h"
#include "core/Expression.h"
#include "core/WorkCount.h"
#include "core/CompositeGraph.h"
#include "core/GradeGraph.h"
#include "render/ClipAnalysis.h"
#include "render/LearnFromClip.h"

#include <QCoreApplication>
#include <QDir>
#include <QPointer>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QDirIterator>
#include <QDateTime>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <cmath>
#include <QSet>
#include <QTimer>
#include <QStandardPaths>
#include <QtConcurrent>
#include <algorithm>
#include <limits>
#include <set>
#include <utility>

#include "audio/AraHost.h"
#include "core/Ambisonics.h"
#include "core/FilmCount.h"
#include "core/Interpretation.h"
#include "core/MediaLog.h"
#include "core/ProjectIO.h"
#include "core/ProjectLock.h"
#include "core/ScriptCut.h"
#include "media/AutoDuck.h"
#include "media/ContentCredentials.h"
#include "media/Decoder.h"
#include "media/MediaPool.h"
#include "media/Proxy.h"
#include "media/ImageSequence.h"
#include "media/Relink.h"
#include "media/VectorLayers.h"
#include "render/ColorSpace.h"
#include "render/VfxShots.h"
#include "Language.h"
#include "ProjectWriter.h"
#include "Settings.h"
#include "ThumbnailCache.h"
#include "WorkThreads.h"
#include "core/Preferences.h"

namespace montage {

namespace {
// The editor states alive on the window's thread, oldest first. Expressions evaluated there outside a render, and
// media decoded in the background, belong to the newest; when it goes (one made for a while, as a test's is), they go
// back to the one before it, so the window keeps them.
std::vector<EditorState*>& liveStates() {
    static std::vector<EditorState*> states;
    return states;
}

// Closes the ARA documents of effects in no live editor state's project (audio/AraHost.h): another state's change or
// going leaves the others' open.
void dropUnusedAraSessions() {
    std::vector<const Project*> kept;
    for (const EditorState* e : liveStates()) kept.push_back(&e->project());
    ara::dropSessionsNotIn(kept);
}
}  // namespace

EditorState::EditorState(QObject* parent) : QObject(parent), writer_(std::make_shared<ProjectWriter>()), project_(makeDefaultProject()) {
    // The Source monitor's marks, before anything else looks at them.
    connect(this, &EditorState::sequenceSwitched, this, &EditorState::followSourceRate);
    connect(this, &EditorState::projectChanged, this, &EditorState::followSourceRate);
    // Clips playing chosen channels of a file need those decoded too (the whole file is decoded on import).
    connect(this, &EditorState::projectChanged, this, &EditorState::startClipAudioDecodes);
    // ARA documents of effects no longer in the project (a clip deleted, an undo) close (audio/AraHost.h).
    connect(this, &EditorState::projectChanged, this, [] { dropUnusedAraSessions(); });
    liveStates().push_back(this);
    // Expressions evaluated on this (the window's) thread outside a render belong to the open project (core/Expression.h).
    setExpressionFallback([]() -> ExpressionContext {
        if (liveStates().empty()) return {};
        EditorState* s = liveStates().back();
        return {&s->project_, s->sequence()};
    });
    // Decodes finish on worker threads, possibly after the state is gone:
    // hop to the application object and look for it there before emitting.
    MediaPool::instance().setReadyCallback([](const std::string& path) {
        QCoreApplication* app = QCoreApplication::instance();
        if (!app) return;
        QString p = QString::fromStdString(path);
        QMetaObject::invokeMethod(app, [p] {
            if (!liveStates().empty()) emit liveStates().back()->mediaReady(p);
        }, Qt::QueuedConnection);
    });
    savedRevision_ = history_.revision();
    // Changed media files are reloaded once they have been quiet for a moment (editors save in several writes).
    watcher_ = new QFileSystemWatcher(this);
    reloadTimer_ = new QTimer(this);
    reloadTimer_->setSingleShot(true);
    reloadTimer_->setInterval(400);
    connect(watcher_, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
        if (!changedFiles_.contains(path)) changedFiles_ << path;
        reloadTimer_->start();
        noteMediaFileWritten(path);
    });
    connect(reloadTimer_, &QTimer::timeout, this, [this] {
        // (A file still growing is followed by checkGrowingMedia, and reloaded once it stops.)
        QStringList paths = std::exchange(changedFiles_, {});
        paths.removeIf([this](const QString& p) { return growth_.count(p) && growth_.at(p).growing; });
        reloadChangedMedia(paths);
    });
    // Growing media: files being written looked at every second.
    clock_ = [] { return QDateTime::currentMSecsSinceEpoch(); };
    growingRefreshMs_ = growingRefreshMs();
    growthTimer_ = new QTimer(this);
    growthTimer_->setInterval(1000);
    connect(growthTimer_, &QTimer::timeout, this, &EditorState::checkGrowingMedia);
    connect(this, &EditorState::projectChanged, this, &EditorState::watchMediaFiles);
    // Shared projects: the lock renewed, and a read-only project followed, every few seconds.
    lockTimer_ = new QTimer(this);
    lockTimer_->setInterval(3000);
    connect(lockTimer_, &QTimer::timeout, this, [this] { checkSharedState(); });
    lockTimer_->start();
    // Watch folders: a scan a moment after anything in them changes.
    folderWatcher_ = new QFileSystemWatcher(this);
    folderTimer_ = new QTimer(this);
    folderTimer_->setSingleShot(true);
    folderTimer_->setInterval(1100);
    connect(folderWatcher_, &QFileSystemWatcher::directoryChanged, this, [this] { folderTimer_->start(); });
    connect(folderTimer_, &QTimer::timeout, this, [this] { scanWatchFolders(); });
    connect(this, &EditorState::projectChanged, this, &EditorState::watchFoldersChanged);
    // VFX returns: looked through once a new version's frames have been quiet for a moment.
    vfxWatcher_ = new QFileSystemWatcher(this);
    vfxTimer_ = new QTimer(this);
    vfxTimer_->setSingleShot(true);
    vfxTimer_->setInterval(2000);
    connect(vfxWatcher_, &QFileSystemWatcher::directoryChanged, this, [this] { vfxTimer_->start(); });
    connect(vfxTimer_, &QTimer::timeout, this, [this] {
        if (inGesture()) {  // (not in the middle of a drag: once it is over)
            vfxTimer_->start();
            return;
        }
        std::vector<std::string> problems;
        const std::vector<std::string> added = scanVfxReturnsNow(&problems);
        if (!added.empty()) {
            QStringList names;
            for (const std::string& n : added) names << QString::fromStdString(n);
            message(tr("New VFX versions: %1").arg(names.join(QStringLiteral(", "))), 8000);
        }
    });
    connect(this, &EditorState::projectChanged, this, [this] { watchVfxReturns(); });
}

EditorState::~EditorState() {
    // A save under way: its file is written, and its lock settled, before the lock is let go. (Nobody is told: the
    // window may be going too.)
    closing_ = true;
    blockSignals(true);
    stopFootageScan();
    waitForWriter = nullptr;
    if (saving()) finishSaving();
    // (versions alone, and saves a later one took the place of, are not waited for once they are held up)
    setWriterAside(std::make_shared<ProjectWriter>());
    for (const Aside& a : aside_) {
        a.writer->finish(a.writer->untilHeldUp(), [] { return false; });
        ProjectWriter::leave(a.writer);
    }
    releaseLock();
    for (const auto& [file, beat] : beats_) ProjectWriter::leave(beat);
    std::erase(liveStates(), this);
    if (liveStates().empty()) {
        MediaPool::instance().setReadyCallback(nullptr);
        ara::dropAllSessions();  // plug-ins closed while the application is still there
    } else {
        dropUnusedAraSessions();  // (this one's; an older state's are kept when it is not the last)
    }
}

namespace {
Counter& counterSetting() {
    static Counter c = [] {
        const QString v = appSettings().value(QStringLiteral("view/counter")).toString();
        return v == QLatin1String("feet") ? Counter::Feet : v == QLatin1String("feetFromPicture") ? Counter::FeetFromPicture : Counter::Timecode;
    }();
    return c;
}

const FilmGauge& counterGauge(const Sequence& s) { return filmGauge(s.filmGauge); }

// Where 0+00 is: the first picture, or the timeline's first frame.
FrameTime counterZero(const Sequence& s) {
    if (counterSetting() != Counter::FeetFromPicture) return 0;
    FrameTime first = -1;
    for (const Track& t : s.videoTracks)
        for (const Clip& c : t.clips)
            if (first < 0 || c.start < first) first = c.start;
    return std::max<FrameTime>(0, first);
}
}  // namespace

Counter counterDisplay() { return counterSetting(); }

void setCounterDisplay(Counter c) {
    counterSetting() = c;
    appSettings().setValue(QStringLiteral("view/counter"), c == Counter::Feet ? QStringLiteral("feet")
                                                           : c == Counter::FeetFromPicture ? QStringLiteral("feetFromPicture")
                                                                                           : QStringLiteral("timecode"));
}

QString timecodeString(const Sequence* s, FrameTime t) {
    if (s && counterSetting() != Counter::Timecode)
        return QString::fromStdString(formatFeetFrames(t - counterZero(*s), counterGauge(*s)));
    return QString::fromStdString(formatTimecode(t, s ? s->fps : Rational{30, 1}));
}

QString durationString(const Sequence* s, FrameTime d) {
    if (s && counterSetting() != Counter::Timecode) return QString::fromStdString(formatFeetFrames(d, counterGauge(*s)));
    return QString::fromStdString(formatTimecode(d, s ? s->fps : Rational{30, 1}));
}

bool parseCounterString(const Sequence* s, const QString& text, FrameTime& t, bool duration) {
    if (!s) return false;
    const QString v = text.trimmed();
    if (counterSetting() != Counter::Timecode && v.mid(1).contains('+')) {
        int64_t f = 0;
        if (!parseFeetFrames(v.toStdString(), counterGauge(*s), f)) return false;
        t = duration ? f : f + counterZero(*s);
        return true;
    }
    return parseTimecode(v.toStdString(), s->fps, t);
}

// ---------------------------------------------------------------------------
// Editing

namespace {
// Where a file is, or will be once it is written, however it was reached (a link, a mapped drive and its network path).
// Two files are told apart by it, found once for each: telling one from another whose drive has stopped answering does
// not wait for that drive.
QString askRealPath(const QString& path) {
    if (path.isEmpty()) return {};
    const QFileInfo fi(path);
    if (fi.exists()) return fi.canonicalFilePath();
    const QString folder = QFileInfo(fi.absolutePath()).canonicalFilePath();
    return folder.isEmpty() ? fi.absoluteFilePath() : QDir(folder).filePath(fi.fileName());
}
}  // namespace

bool EditorState::refuseReadOnly() {
    if (!readOnly_) return false;
    if (newer_) {
        message(tr("A newer version of Montage saved this project: Save As to edit a copy in this version's format"), 5000);
        return true;
    }
    message(lockHolder_.isEmpty() ? tr("This project is open read-only (File › Edit Project to make changes)")
                                  : tr("Read-only: %1 is editing this project").arg(lockHolder_),
            5000);
    return true;
}

bool EditorState::edit(const QString& label, const std::function<bool(Project&, Sequence&)>& fn,
                       const QString& mergeKey) {
    if (refuseReadOnly()) return false;
    if (gesture_) endGesture(true);
    Sequence* s = project_.active();
    if (!s) return false;
    // (the undo step: what the edit leaves as it is it shares with the one before, so only what changes is copied)
    ProjectState before = history_.state(project_);
    if (!fn(project_, *project_.active())) {
        before.restore(project_);
        return false;
    }
    Project was;  // (made only where ducks are followed)
    followDucks([&](Id id) { return was = before.project(), was.findSequence(id); }, true);
    followScript(before);
    work::add(work::Kind::ProjectCompares);
    if (before.same(project_)) return true;
    QDateTime now = QDateTime::currentDateTimeUtc();
    bool merge = !mergeKey.isEmpty() && mergeKey == lastMergeKey_ && history_.canUndo() &&
                 (mergeKey == undoGroup_ || (lastMergeTime_.isValid() && lastMergeTime_.msecsTo(now) < 1500));
    if (merge) history_.touch();
    else history_.push(label.toStdString(), std::move(before));
    lastMergeKey_ = mergeKey;
    lastMergeTime_ = now;
    pruneSelection();
    emit projectChanged();
    emit historyChanged();
    emit edited(label);
    emit fileStateChanged();
    return true;
}

bool EditorState::amend(const std::function<bool(Project&, Sequence&)>& fn) {
    if (readOnly_) return false;
    if (gesture_) endGesture(true);
    Sequence* s = project_.active();
    if (!s) return false;
    const ProjectState before = history_.state(project_);
    if (!fn(project_, *project_.active())) {
        before.restore(project_);
        return false;
    }
    followScript(before);
    work::add(work::Kind::ProjectCompares);
    if (before.same(project_)) return true;
    history_.touch();
    emit projectChanged();
    emit fileStateChanged();
    return true;
}

bool EditorState::amendFacts(const std::function<bool(Project&)>& fn) {
    // (as applyProbedFacts: undoing an edit made before the facts were found must not take them away)
    const bool changed = fn(project_);
    bool any = changed;
    history_.forEachState([&](Project& p) { any = fn(p) || any; }, gesture_ ? &gesture_->origin : nullptr);
    if (gesture_) gesture_->base.reset();
    if (!any) return false;
    // (only states undo can bring back changed: the project as it would be saved did not, so it is not modified)
    if (!readOnly_ && changed) history_.touch();
    if (changed) emit projectChanged();
    emit fileStateChanged();
    return changed;
}

bool EditorState::apply(const QString& label, const std::function<edit::Result(Project&, Sequence&)>& fn) {
    QString err;
    bool ok = edit(label, [&](Project& p, Sequence& s) {
        edit::Result r = fn(p, s);
        if (!r.ok) err = QString::fromStdString(r.error);
        return r.ok;
    });
    if (!ok && !err.isEmpty()) message(err);
    return ok;
}

void EditorState::beginGesture(const QString& label) {
    if (refuseReadOnly()) return;  // no gesture: its updates change nothing
    if (gesture_) endGesture(true);
    const Sequence* s = project_.active();
    gesture_ = Gesture{label, history_.state(project_), s ? s->id : 0, std::nullopt, false};
    lastMergeKey_.clear();
}

const Sequence* EditorState::ensureGestureBase() const {
    if (!gesture_ || !gesture_->sequenceId) return nullptr;
    if (!gesture_->base) {
        Project p = gesture_->origin.project();
        Sequence* s = p.findSequence(gesture_->sequenceId);
        if (!s) return nullptr;
        int64_t n = 0;
        for (const Track& t : s->videoTracks) n += int64_t(t.clips.size());
        for (const Track& t : s->audioTracks) n += int64_t(t.clips.size());
        if (n) work::add(work::Kind::ClipsKept, n);
        gesture_->base = std::move(*s);
    }
    return &*gesture_->base;
}

void EditorState::updateGesture(const std::function<void(Project&, Sequence&)>& fn) {
    if (!gesture_) return;
    gesture_->origin.restore(project_);
    if (Sequence* s = project_.active()) fn(project_, *s);
    followDucks([this](Id id) -> const Sequence* {
        const Sequence* b = ensureGestureBase();
        return b && b->id == id ? b : nullptr;
    }, false);
    work::add(work::Kind::ProjectCompares);
    gesture_->changed = !gesture_->origin.same(project_);
    emit projectChanged();
}

void EditorState::followScript(const ProjectState& before) {
    if (project_.script.text.empty()) return;
    Project was;
    was.media = before.files()->media;
    if (const std::vector<Id> changed = transcriptsChanged(was, project_); !changed.empty()) findScriptTakesIn(project_, changed);
}

void EditorState::followDucks(const std::function<const Sequence*(Id)>& before, bool say) {
    Sequence* s = project_.active();
    if (!s || !hasKeptDucks(*s)) return;
    const DuckRefresh r = refreshKeptDucks(project_, *s, before(s->id));
    if (say && r.clips && r.kept) message(tr("Auto Duck was made again and kept %n keyframe(s) moved by hand", "", r.kept), 5000);
    if (r.unheard) emit ducksUnheard();
}

void EditorState::endGesture(bool commit) {
    if (!gesture_) return;
    Gesture g = std::move(*gesture_);
    gesture_.reset();
    if (commit && g.changed) {
        history_.push(g.label.toStdString(), std::move(g.origin));
        pruneSelection();
        emit historyChanged();
        emit edited(g.label);
        emit fileStateChanged();
    } else if (!commit) {
        g.origin.restore(project_);
    }
    emit projectChanged();
}

void EditorState::undo() {
    if (refuseReadOnly()) return;
    if (gesture_) endGesture(false);
    FrameTime ph = playhead();
    if (!history_.undo(project_)) return;
    if (Sequence* s = project_.active()) s->playhead = ph;
    lastMergeKey_.clear();
    pruneSelection();
    emit projectChanged();
    emit historyChanged();
    emit edited(tr("Undo %1").arg(redoText()));
    emit fileStateChanged();
    emit sourceChanged();
}

void EditorState::redo() {
    if (refuseReadOnly()) return;
    if (gesture_) endGesture(false);
    FrameTime ph = playhead();
    if (!history_.redo(project_)) return;
    if (Sequence* s = project_.active()) s->playhead = ph;
    lastMergeKey_.clear();
    pruneSelection();
    emit projectChanged();
    emit historyChanged();
    emit edited(tr("Redo %1").arg(undoText()));
    emit fileStateChanged();
}

// ---------------------------------------------------------------------------
// Selection

void EditorState::syncSelectionSet() {
    selectionSet_.clear();
    selectionSet_.reserve(selection_.size());
    selectionSet_.insert(selection_.begin(), selection_.end());
}

bool EditorState::isSelected(Id clip) const {
    return selectionSet_.count(clip) != 0;
}

std::vector<const Clip*> EditorState::selectedVideoClipsAt(FrameTime frame) const {
    std::vector<const Clip*> out;
    const Sequence* s = sequence();
    if (!s || selection_.empty()) return out;
    if (selection_.size() <= 8) {
        for (Id id : selection_) {
            const auto loc = edit::locate(*s, id);
            if (!loc || loc->track.kind != TrackKind::Video) continue;
            const Clip& c = trackAt(*s, loc->track)->clips[loc->index];
            if (c.contains(frame)) out.push_back(&c);
        }
        return out;
    }
    std::unordered_map<Id, const Clip*> hits;
    for (int vi = 0; vi < int(s->videoTracks.size()); ++vi) {
        const Clip* c = edit::clipAt(*s, {TrackKind::Video, vi}, frame);
        if (c && isSelected(c->id)) hits.emplace(c->id, c);
    }
    if (hits.empty()) return out;
    out.reserve(hits.size());
    for (Id id : selection_) {
        if (const auto it = hits.find(id); it != hits.end()) out.push_back(it->second);
    }
    return out;
}

void EditorState::setSelection(std::vector<Id> clips, bool expandLinked) {
    primary_ = clips.empty() ? 0 : clips.front();
    // With the clips linked to them and, through a track group's editing switch, those over the same time on its tracks.
    if (expandLinked && sequence()) clips = edit::expandGroups(*sequence(), clips);
    if (clips == selection_ && selectedTransition_ == 0 && (clips.empty() || !inspectedChain_)) return;
    selection_ = std::move(clips);
    syncSelectionSet();
    selectedTransition_ = 0;
    if (!selection_.empty()) inspectedChain_ = 0;
    emit selectionChanged();
}

Id EditorState::focusClip() const {
    if (primary_ && isSelected(primary_)) return primary_;
    return selection_.empty() ? 0 : selection_.front();
}

void EditorState::clearSelection() {
    if (selection_.empty() && selectedTransition_ == 0) return;
    selection_.clear();
    selectionSet_.clear();
    selectedTransition_ = 0;
    emit selectionChanged();
}

void EditorState::selectTransition(Id id) {
    selection_.clear();
    selectionSet_.clear();
    selectedTransition_ = id;
    inspectedChain_ = 0;
    emit selectionChanged();
}

void EditorState::inspectChain(Id owner) {
    selection_.clear();
    selectionSet_.clear();
    selectedTransition_ = 0;
    inspectedChain_ = owner;
    emit selectionChanged();
}

int EditorState::maskObject(const Effect& e) const {
    auto it = maskObjects_.find(e.id);
    return currentObject(e, it == maskObjects_.end() ? 0 : it->second);
}

void EditorState::setMaskObject(Id effect, int which) {
    auto [it, added] = maskObjects_.try_emplace(effect, which);
    if (!added && it->second == which) return;
    it->second = which;
    emit maskObjectChanged();
}

std::string EditorState::shapeItem(Id clip) const {
    auto it = shapeItems_.find(clip);
    return it == shapeItems_.end() ? std::string() : it->second;
}

void EditorState::setShapeItem(Id clip, const std::string& item) {
    auto [it, added] = shapeItems_.try_emplace(clip, item);
    if (!added && it->second == item) return;
    it->second = item;
    emit maskObjectChanged();
}

void EditorState::setPaintEffect(Id effect) {
    if (paintEffect_ == effect) return;
    paintEffect_ = effect;
    emit paintEffectChanged();
}

int EditorState::selectedGradeNode() const {
    const Clip* c = primaryClip();
    return c && c->id == gradeNodeClip_ && findGradeNode(c->grade, gradeNodeKey_) ? gradeNodeKey_ : 0;
}

int EditorState::selectedCompositeNode() const {
    const Clip* c = primaryClip();
    return c && c->id == compositeNodeClip_ && findCompositeNode(c->composite, compositeNodeKey_) ? compositeNodeKey_ : 0;
}

void EditorState::selectCompositeNode(int key) {
    const Clip* c = primaryClip();
    const Id clip = c && key ? c->id : 0;
    if (clip == compositeNodeClip_ && (clip ? key : 0) == compositeNodeKey_) return;
    compositeNodeClip_ = clip;
    compositeNodeKey_ = clip ? key : 0;
    emit compositeNodeSelected();
}

void EditorState::selectGradeNode(int key) {
    const Clip* c = primaryClip();
    const Id clip = c && key ? c->id : 0;
    if (clip == gradeNodeClip_ && (clip ? key : 0) == gradeNodeKey_) return;
    gradeNodeClip_ = clip;
    gradeNodeKey_ = clip ? key : 0;
    emit gradeNodeSelected();
}

const Clip* EditorState::primaryClip() const {
    const Sequence* s = sequence();
    if (!s || selection_.empty()) return nullptr;
    // Prefer a video clip when a linked A/V pair is selected.
    if (selection_.size() > 8) {
        std::unordered_map<Id, std::pair<TrackKind, const Clip*>> byId;
        byId.reserve(selection_.size());
        for (TrackRef r : allTracks(*s))
            for (const Clip& c : trackAt(*s, r)->clips)
                if (selectionSet_.count(c.id)) byId.emplace(c.id, std::pair<TrackKind, const Clip*>{r.kind, &c});
        const Clip* first = nullptr;
        for (Id id : selection_) {
            const auto it = byId.find(id);
            if (it == byId.end()) continue;
            if (it->second.first == TrackKind::Video) return it->second.second;
            if (!first) first = it->second.second;
        }
        return first;
    }
    const Clip* first = nullptr;
    for (Id id : selection_) {
        auto loc = edit::locate(*s, id);
        if (!loc) continue;
        const Clip* c = &trackAt(*s, loc->track)->clips[loc->index];
        if (loc->track.kind == TrackKind::Video) return c;
        if (!first) first = c;
    }
    return first;
}

void EditorState::pruneSelection() {
    const Sequence* s = sequence();
    size_t before = selection_.size();
    Id tr = selectedTransition_;
    if (!s) {
        selection_.clear();
        selectionSet_.clear();
        selectedTransition_ = 0;
    } else {
        if (selection_.size() > 8) {
            std::unordered_set<Id> live;
            for (TrackRef r : allTracks(*s))
                for (const Clip& c : trackAt(*s, r)->clips)
                    if (selectionSet_.count(c.id)) live.insert(c.id);
            selection_.erase(std::remove_if(selection_.begin(), selection_.end(),
                                            [&](Id id) { return !live.count(id); }),
                             selection_.end());
        } else {
            selection_.erase(std::remove_if(selection_.begin(), selection_.end(),
                                            [&](Id id) { return !edit::clipById(*s, id); }),
                             selection_.end());
        }
        if (selection_.size() != before) syncSelectionSet();
        if (selectedTransition_ && !edit::transitionById(const_cast<Sequence&>(*s), selectedTransition_))
            selectedTransition_ = 0;
    }
    const Id chain = inspectedChain_;
    if (inspectedChain_ && (!s || !edit::effectChain(const_cast<Sequence&>(*s), inspectedChain_))) inspectedChain_ = 0;
    if (selection_.size() != before || tr != selectedTransition_ || chain != inspectedChain_) emit selectionChanged();
}

// ---------------------------------------------------------------------------
// Playhead & marks

FrameTime EditorState::playhead() const {
    const Sequence* s = sequence();
    return s ? s->playhead : 0;
}

void EditorState::setPlayhead(FrameTime t) {
    Sequence* s = project_.active();
    if (!s) return;
    t = std::max<FrameTime>(0, t);
    if (s->playhead == t) return;
    s->playhead = t;
    emit playheadChanged(t);
}

void EditorState::setInPoint(FrameTime t) {
    Sequence* s = project_.active();
    if (!s) return;
    s->inPoint = t;
    if (t >= 0 && s->outPoint >= 0 && s->outPoint <= t) s->outPoint = -1;
    if (!readOnly_) history_.touch();  // marks on a read-only project are not changes to keep
    emit projectChanged();
    emit fileStateChanged();
}

void EditorState::setOutPoint(FrameTime t) {
    Sequence* s = project_.active();
    if (!s) return;
    s->outPoint = t;
    if (t >= 0 && s->inPoint >= 0 && s->inPoint >= t) s->inPoint = -1;
    if (!readOnly_) history_.touch();
    emit projectChanged();
    emit fileStateChanged();
}

void EditorState::setTargetVideoTrack(int i) {
    targetVideo_ = std::max(0, i);
    emit projectChanged();
}

void EditorState::setTargetAudioTrack(int i) {
    targetAudio_ = std::max(0, i);
    emit projectChanged();
}

void EditorState::setSnapping(bool on) {
    snapping_ = on;
    message(on ? tr("Snapping on") : tr("Snapping off"), 1500);
}

// ---------------------------------------------------------------------------
// Media

void EditorState::watchMediaFiles() {
    // Decoders stay open only on this project's files (and proxies); a closed project's files are let go.
    std::set<std::string> open;
    for (const MediaItem& m : project_.media) {
        if (!m.path.empty()) open.insert(m.path);
        if (!m.proxyPath.empty()) open.insert(m.proxyPath);
    }
    MediaPool::instance().setOpenFiles(std::move(open));
    QStringList wanted;
    for (const MediaItem& m : project_.media)
        if (!m.path.empty() && m.kind != MediaKind::Sequence && !m.subclipOf) {
            const QString p = QString::fromStdString(mediaFileOnDisk(m.path));  // a Photoshop layer's file, a sequence's first frame
            if (!wanted.contains(p) && QFileInfo::exists(p)) wanted << p;
        }
    const QStringList watched = watcher_->files();
    QStringList gone, added;
    for (const QString& p : watched)
        if (!wanted.contains(p)) gone << p;
    for (const QString& p : wanted)
        if (!watched.contains(p)) added << p;
    if (!gone.isEmpty()) watcher_->removePaths(gone);
    if (!added.isEmpty()) watcher_->addPaths(added);
    // Files no media uses any more (removed, relinked, another project open) are no longer followed as they grow.
    for (auto it = growth_.begin(); it != growth_.end();) it = wanted.contains(it->first) ? std::next(it) : growth_.erase(it);
    if (growth_.empty()) growthTimer_->stop();
}

void EditorState::reloadChangedMedia(const QStringList& paths) {
    QStringList names;
    std::vector<Id> reloaded;
    for (const QString& path : paths) {
        if (!QFileInfo::exists(path)) continue;  // gone (or being replaced): offline until it is back
        // The media in that file: the file itself, or each of its layers.
        std::set<std::string> mediaPaths;
        for (const MediaItem& m : project_.media)
            if (!m.path.empty() && m.kind != MediaKind::Sequence && mediaFileOnDisk(m.path) == path.toStdString()) mediaPaths.insert(m.path);
        if (mediaPaths.empty()) continue;  // (no media of this project's in it)
        if (!watcher_->files().contains(path)) watcher_->addPath(path);  // replaced by a new file: watch that
        ++reloads_[path];
        for (const std::string& p : mediaPaths) {
            MediaPool::instance().forget(p);
            ThumbnailCache::instance().forget(QString::fromStdString(p));
            MediaItem fresh;
            HeaderFacts header;
            if (!probeMedia(p, fresh, nullptr, &header)) continue;
            applyProbedFacts(p, fresh, header);
            for (const MediaItem& m : project_.media) {
                if (m.path != p) continue;
                if (!m.subclipOf) names << QString::fromStdString(m.name);
                reloaded.push_back(m.id);
            }
            for (const MediaItem& m : project_.media)
                if (m.path == p && !m.subclipOf) startAudioDecode(m), startCredentialRead(m);
            for (auto it = clipAudioRequested_.begin(); it != clipAudioRequested_.end();)
                it = audioKeyFile(it->first) == p ? clipAudioRequested_.erase(it) : std::next(it);
        }
    }
    offlineChecked_.clear();
    if (reloaded.empty()) return;
    for (Id id : reloaded) emit mediaFileChanged(id);
    emit projectChanged();
    message(tr("Reloaded %1, changed on disk").arg(names.join(QStringLiteral(", "))), 4000);
}

namespace {
constexpr qint64 kGrowingAfterMs = 2000;  // written for this long...
constexpr qint64 kPauseMs = 1500;         // ...without a pause this long: growing
constexpr qint64 kStoppedMs = 3000;       // and once not written for this long, it has stopped
}  // namespace

void EditorState::noteMediaFileWritten(const QString& path) {
    const qint64 now = clock_();
    Growth& g = growth_[path];
    if (!g.first || now - g.last > kPauseMs) g.first = now;  // (a fresh run of writes)
    g.last = now;
    if (!growthTimer_->isActive()) growthTimer_->start();
}

void EditorState::setClock(std::function<qint64()> clock) {
    clock_ = clock ? std::move(clock) : std::function<qint64()>([] { return QDateTime::currentMSecsSinceEpoch(); });
}

bool EditorState::applyProbedFacts(const std::string& path, const MediaItem& fresh, const HeaderFacts& header) {
    auto apply = [&](Project& p) {
        bool changed = false;
        for (MediaItem& m : p.media) {
            if (m.path != path) continue;
            MediaItem now = fresh;
            keepReading(now, m, header);
            if (!sameProbedFacts(m, now, !m.subclipOf)) {
                copyProbedFacts(m, now, !m.subclipOf);  // (a subclip's range is its own)
                changed = true;
            }
        }
        return changed;
    };
    const bool changed = apply(project_);
    history_.forEachState(apply, gesture_ ? &gesture_->origin : nullptr);
    if (gesture_) gesture_->base.reset();
    if (changed) history_.touch();  // (saved, or the next open would have the old length)
    return changed;
}

void EditorState::checkGrowingMedia() {
    growingRefreshMs_ = growingRefreshMs();  // (changed in the Preferences window since the last look, perhaps)
    const qint64 now = clock_();
    QStringList refresh, finished, started;
    for (auto it = growth_.begin(); it != growth_.end();) {
        Growth& g = it->second;
        if (g.growing) {
            if (now - g.last >= kStoppedMs) {
                finished << it->first;
                it = growth_.erase(it);
                continue;
            }
            if (growingRefreshMs_ > 0 && now - g.refreshed >= growingRefreshMs_) refresh << it->first, g.refreshed = now;
        } else if (now - g.last >= kPauseMs) {
            it = growth_.erase(it);  // a save in a few writes, reloaded once quiet as any change
            continue;
        } else if (g.last - g.first >= kGrowingAfterMs) {
            g.growing = true;
            g.refreshed = now;
            if (growingRefreshMs_ > 0) refresh << it->first;  // (else only read once it stops)
            started << it->first;
        }
        ++it;
    }
    if (growth_.empty()) growthTimer_->stop();
    if (!refresh.isEmpty()) refreshLengths(refresh);
    if (!started.isEmpty()) emit projectChanged();  // (the bin shows them as growing)
    if (!started.isEmpty()) {
        QStringList names;
        for (const QString& p : started) names << QFileInfo(p).fileName();
        message(growingRefreshMs_ > 0 ? tr("%1 is still being written: followed as it grows").arg(names.join(QStringLiteral(", ")))
                                      : tr("%1 is still being written: reloaded once it stops").arg(names.join(QStringLiteral(", "))),
                5000);
    }
    if (!finished.isEmpty()) reloadChangedMedia(finished);  // in full now: thumbnails, sound
}

void EditorState::refreshLengths(const QStringList& paths) {
    // The media in those files (each layer of a layered file), read on a worker: a recording on slow shared storage can
    // take a while to open, and the window stays responsive.
    std::vector<std::string> mediaPaths;
    QStringList files;
    std::map<QString, int> reloads;
    for (const QString& path : paths) {
        if (probing_.count(path)) continue;  // (still being read from last time)
        std::set<std::string> in;
        for (const MediaItem& m : project_.media)
            if (!m.path.empty() && m.kind != MediaKind::Sequence && mediaFileOnDisk(m.path) == path.toStdString()) in.insert(m.path);
        if (in.empty()) continue;
        probing_.insert(path);
        files << path;
        reloads[path] = reloads_[path];
        mediaPaths.insert(mediaPaths.end(), in.begin(), in.end());
    }
    if (files.isEmpty()) {
        QMetaObject::invokeMethod(this, [this] { emit growingRefreshed(false); }, Qt::QueuedConnection);
        return;
    }
    QPointer<EditorState> self(this);
    const uint64_t generation = projectGeneration_;
    (void)QtConcurrent::run([self, mediaPaths, files, reloads, generation] {
        struct Read {
            std::string path;
            MediaItem fresh;
            HeaderFacts header;
        };
        std::vector<Read> read;
        for (const std::string& p : mediaPaths) {
            Read r{p, {}, {}};
            if (probeMedia(p, r.fresh, nullptr, &r.header)) read.push_back(std::move(r));  // (unreadable mid-write: tried again next time)
        }
        QCoreApplication* app = QCoreApplication::instance();
        if (!app) return;
        QMetaObject::invokeMethod(app, [self, read, files, reloads, generation] {
            if (!self) return;
            for (const QString& f : files) self->probing_.erase(f);
            bool changed = false;
            if (generation == self->projectGeneration_) {
                for (const auto& [p, fresh, header] : read) {
                    const QString file = QString::fromStdString(mediaFileOnDisk(p));
                    if (reloads.count(file) && self->reloads_[file] != reloads.at(file)) continue;  // (reloaded since: that read is newer)
                    if (!self->applyProbedFacts(p, fresh, header)) continue;
                    changed = true;
                    // Pictures decoded again to see the new end; the sound read again on a worker, the last read
                    // playing until then.
                    MediaPool::instance().forget(p, false);
                    const Sequence* s = self->sequence();
                    const int rate = s ? s->sampleRate : 48000;
                    if (fresh.hasAudio)
                        (void)QtConcurrent::run(fileWork(), [p, rate] {
                            if (!MediaPool::instance().refreshAudio(p)) MediaPool::instance().audio(p, rate);
                        });
                }
            }
            if (changed) emit self->projectChanged();
            emit self->growingRefreshed(changed);
        }, Qt::QueuedConnection);
    });
}

bool EditorState::noteRecordedLength(Id media, double seconds) {
    const MediaItem* m = media ? project_.findMedia(media) : nullptr;
    if (!m || m->path.empty() || m->subclipOf || m->kind == MediaKind::Sequence || seconds <= m->duration) return false;
    const std::string path = m->path;
    auto apply = [&](Project& p) {
        bool changed = false;
        for (MediaItem& x : p.media)
            if (x.path == path && !x.subclipOf && x.duration < seconds) x.duration = seconds, changed = true;
        return changed;
    };
    apply(project_);
    history_.forEachState(apply, gesture_ ? &gesture_->origin : nullptr);
    if (gesture_) gesture_->base.reset();
    history_.touch();
    // (its pictures read again from the file as it is now: the new end decoded once it is written)
    MediaPool::instance().forget(path, false);
    emit projectChanged();
    return true;
}

QStringList EditorState::growingFiles() const {
    QStringList out;
    for (const auto& [path, g] : growth_)
        if (g.growing) out << path;
    return out;
}

bool EditorState::isMediaGrowing(Id media) const {
    const MediaItem* m = media ? project_.findMedia(media) : nullptr;
    if (!m || m->path.empty() || m->kind == MediaKind::Sequence) return false;
    const auto it = growth_.find(QString::fromStdString(mediaFileOnDisk(m->path)));
    return it != growth_.end() && it->second.growing;
}

int EditorState::growingRefreshMs() const { return std::max(0, prefs::whole(QStringLiteral("media/growingRefreshMs"))); }

void EditorState::setGrowingRefreshMs(int ms) {
    QString why;
    if (!prefs::set(QStringLiteral("media/growingRefreshMs"), std::max(0, ms), &why)) message(why, 5000);
    growingRefreshMs_ = growingRefreshMs();
}

void EditorState::refreshGrowingMedia() {
    QStringList paths;
    for (auto& [path, g] : growth_)
        if (g.growing) paths << path, g.refreshed = clock_();
    if (paths.isEmpty())
        for (const MediaItem& m : project_.media)
            if (!m.path.empty() && m.kind != MediaKind::Sequence && !m.subclipOf && m.kind != MediaKind::Image) {
                const QString f = QString::fromStdString(mediaFileOnDisk(m.path));
                if (!paths.contains(f) && QFileInfo::exists(f)) paths << f;
            }
    refreshLengths(paths);
}

bool EditorState::isMediaOffline(Id media) const {
    const MediaItem* m = media ? project_.findMedia(media) : nullptr;
    if (!m || m->kind == MediaKind::Sequence || m->path.empty()) return false;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    auto& [offline, when] = offlineChecked_[m->path];
    if (when == 0 || now - when > 2000) {
        offline = isOffline(*m);
        when = now;
    }
    return offline;
}

void EditorState::startClipAudioDecodes() {
    const Sequence* s = sequence();
    const int rate = s ? s->sampleRate : 48000;
    for (const Sequence& seq : project_.sequences)
        for (const Track& t : seq.audioTracks)
            for (const Clip& c : t.clips) {
                const MediaItem* m = project_.findMedia(c.mediaId);
                if (!m || !m->hasAudio || m->path.empty()) continue;
                // An ambisonic file's field (core/Ambisonics.h), or the channels a clip picked.
                // (at the order the mixer asks for: no higher than the file's channels hold)
                const int order = c.channels.empty() ? playedAmbisonicOrder(m->ambisonic, m->channels) : 0;
                if (c.channels.empty() && !order) continue;
                std::string key = order ? ambisonicAudioKey(m->path, order, m->ambisonicNorm) : audioKey(m->path, c.channels);
                if (!clipAudioRequested_.insert({key, rate}).second) continue;
                (void)QtConcurrent::run(fileWork(), [key, rate] { MediaPool::instance().audio(key, rate); });
            }
}

void EditorState::startAudioDecode(const MediaItem& m) {
    if (!m.hasAudio || m.path.empty() || m.kind == MediaKind::Image) return;
    const Sequence* s = sequence();
    int rate = s ? s->sampleRate : 48000;
    std::string path = soundSource(m, true);  // (an offline file's proxy, when it carries sound)
    (void)QtConcurrent::run(fileWork(), [path, rate] { MediaPool::instance().audio(path, rate); });
}

void EditorState::startCredentialRead(const MediaItem& m) {
    if (m.path.empty() || m.subclipOf || m.kind == MediaKind::Sequence || !contentCredentialsAvailable()) return;
    const std::string path = m.path;
    // (credentials in the file, or in a manifest beside it, its sequence's frames or its package)
    const std::string file = contentCredentialsFormat(mediaFileOnDisk(path)) ? mediaFileOnDisk(path) : path;
    if (!contentCredentialsFormat(file) && !hasCredentialSidecar(file)) return;
    QPointer<EditorState> self(this);
    const uint64_t generation = projectGeneration_;
    const int read = ++credentialReads_[path];
    (void)QtConcurrent::run(fileWork(), [self, path, file, generation, read] {
        CredentialSummary c;
        if (!readContentCredentials(file, c)) return;  // (unreadable: what it said before stays)
        const std::string label = c.present ? credentialsLabel(c) : std::string();
        QCoreApplication* app = QCoreApplication::instance();
        if (!app) return;
        QMetaObject::invokeMethod(app, [self, path, label, generation, read] {
            if (!self || generation != self->projectGeneration_ || self->credentialReads_[path] != read) return;  // (read again since)
            // As probed facts: in the project and every state undo, redo or a gesture's start can bring back.
            auto apply = [&](Project& p) {
                bool changed = false;
                for (MediaItem& m : p.media) {
                    if (m.path != path) continue;
                    const auto it = m.metadata.find("c2pa");
                    if (label.empty() ? it == m.metadata.end() : it != m.metadata.end() && it->second == label) continue;
                    if (label.empty()) m.metadata.erase(it);
                    else m.metadata["c2pa"] = label;
                    changed = true;
                }
                return changed;
            };
            const bool changed = apply(self->project_);
            self->history_.forEachState(apply, self->gesture_ ? &self->gesture_->origin : nullptr);
            if (self->gesture_) self->gesture_->base.reset();
            if (!changed) return;
            self->history_.touch();
            emit self->projectChanged();
        }, Qt::QueuedConnection);
    });
}

Id EditorState::importImageSequence(const QString& frame, Rational fps, QString* error) {
    ImageSequence seq;
    if (!detectImageSequence(frame.toStdString(), seq)) {
        if (error) *error = tr("%1 is not part of a numbered sequence").arg(QFileInfo(frame).fileName());
        return 0;
    }
    seq.fps = fps.valid() ? fps : Rational{24, 1};
    MediaItem m;
    std::string err;
    if (!probeMedia(imageSequencePath(seq), m, &err)) {
        if (error) *error = QString::fromStdString(err);
        return 0;
    }
    Id id = 0;
    edit(tr("Import %1").arg(QString::fromStdString(m.name)), [&](Project& p, Sequence&) {
        m.id = id = p.newId();
        p.media.push_back(m);
        return true;
    });
    return id;
}

namespace {

bool importableMedia(const QString& file) {
    static const QStringList exts = {"mp4", "mov", "mkv",  "avi",  "webm", "m4v", "mxf", "apv", "mts", "m2ts", "ts",  "mpg", "mpeg", "wmv",
                                     "flv", "gif", "wav",  "mp3",  "aac",  "m4a", "flac", "ogg", "opus", "aif", "aiff", "png", "jpg",
                                     "jpeg", "tif", "tiff", "bmp", "webp", "exr", "dpx", "svg", "pdf", "lottie", "psd",  "psb", "heic", "heif", "hif", "avif", "jxl", "dng", "cr2",
                                     "cr3", "nef", "arw",  "raf",  "rw2",  "orf",  "mlv"};
    return exts.contains(QFileInfo(file).suffix().toLower());
}

}  // namespace

void EditorState::watchFoldersChanged() {
    QStringList wanted;
    for (const std::string& f : project_.watchFolders) {
        // The folder and its subfolders, so files landing anywhere in it are noticed.
        const QString root = QString::fromStdString(f);
        if (!QFileInfo(root).isDir()) continue;
        wanted << root;
        QDirIterator it(root, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) wanted << it.next();
    }
    const QStringList watched = folderWatcher_->directories();
    QStringList gone, added;
    for (const QString& d : watched)
        if (!wanted.contains(d)) gone << d;
    for (const QString& d : wanted)
        if (!watched.contains(d)) added << d;
    if (!gone.isEmpty()) folderWatcher_->removePaths(gone);
    if (!added.isEmpty()) folderWatcher_->addPaths(added);
}

void EditorState::watchVfxReturns(bool again) {
    const Sequence* s = sequence();
    const QString root = s && !s->vfxShots.empty() ? QString::fromStdString(s->vfxReturns) : QString();
    if (root == vfxRoot_ && !again) return;
    vfxRoot_ = root;
    QStringList wanted;
    if (!root.isEmpty() && QFileInfo(root).isDir()) {
        wanted << root;
        QDirIterator it(root, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext() && wanted.size() < 4000) wanted << it.next();
    }
    const QStringList watchedList = vfxWatcher_->directories();
    const QSet<QString> watched(watchedList.begin(), watchedList.end()), want(wanted.begin(), wanted.end());
    QStringList gone, added;
    for (const QString& d : watchedList)
        if (!want.contains(d)) gone << d;
    for (const QString& d : wanted)
        if (!watched.contains(d)) added << d;
    if (!gone.isEmpty()) vfxWatcher_->removePaths(gone);
    if (!added.isEmpty()) vfxWatcher_->addPaths(added);
}

QStringList EditorState::vfxWatchedFolders() const { return vfxWatcher_->directories(); }

std::vector<std::string> EditorState::scanVfxReturnsNow(std::vector<std::string>* problems) {
    VfxScan scan;
    const Sequence* seq = sequence();
    if (!seq || seq->vfxShots.empty() || seq->vfxReturns.empty() || readOnly() || inGesture()) return {};
    edit(tr("New VFX Versions"), [&](Project& p, Sequence& s) {
        const std::vector<VfxShotRecord> before = s.vfxShots;
        const std::vector<MediaItem> media = p.media;
        if (!scanVfxReturns(p, s, s.vfxReturns, "", &scan)) return false;
        return s.vfxShots != before || !(p.media == media);
    });
    watchVfxReturns(true);
    if (problems) *problems = scan.problems;
    return scan.added;
}

bool EditorState::addWatchFolder(const QString& folder) {
    const QFileInfo fi(folder);
    if (!fi.isDir()) return false;
    const std::string path = QDir::cleanPath(fi.absoluteFilePath()).toStdString();
    if (std::find(project_.watchFolders.begin(), project_.watchFolders.end(), path) != project_.watchFolders.end()) return false;
    if (!edit(tr("Watch Folder"), [&](Project& p, Sequence&) {
            p.watchFolders.push_back(path);
            return true;
        }))
        return false;
    scanWatchFolders();
    return true;
}

bool EditorState::removeWatchFolder(const QString& folder) {
    const std::string path = QDir::cleanPath(QFileInfo(folder).absoluteFilePath()).toStdString();
    return edit(tr("Stop Watching Folder"), [&](Project& p, Sequence&) {
        const auto before = p.watchFolders.size();
        std::erase(p.watchFolders, path);
        return p.watchFolders.size() != before;
    });
}

std::vector<Id> EditorState::scanWatchFolders() {
    if (readOnly_) return {};  // looked at again once it can be edited
    std::vector<Id> ids;
    // What the project already has: files, image sequences' runs, Photoshop layers' files.
    std::set<std::string> have, runs;
    for (const MediaItem& m : project_.media) {
        if (m.path.empty()) continue;
        have.insert(m.path);
        have.insert(mediaFileOnDisk(m.path));
        if (ImageSequence seq; parseImageSequencePath(m.path, seq)) runs.insert(seq.pattern);
    }
    bool waiting = false;
    const QDateTime now = QDateTime::currentDateTime();
    for (const std::string& folder : std::vector<std::string>(project_.watchFolders)) {
        QStringList fresh;
        QDirIterator it(QString::fromStdString(folder), QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QFileInfo fi(it.next());
            if (fi.fileName().startsWith(QLatin1Char('.')) || !importableMedia(fi.fileName())) continue;
            const std::string abs = QDir::cleanPath(fi.absoluteFilePath()).toStdString();
            if (have.count(abs) || watchSkipped_.count(abs)) continue;
            if (ImageSequence seq; isFrameFormat(abs) && detectImageSequence(abs, seq) && runs.count(seq.pattern)) continue;
            if (fi.lastModified().msecsTo(now) < 1000) {  // still being written
                waiting = true;
                continue;
            }
            fresh << fi.absoluteFilePath();
        }
        if (fresh.isEmpty()) continue;
        fresh.sort();
        const QString bin = tr("Watch Folder - %1").arg(QFileInfo(QString::fromStdString(folder)).fileName());
        QStringList errors;
        const std::vector<Id> got = importFiles(fresh, &errors, bin);
        ids.insert(ids.end(), got.begin(), got.end());
        // Files that did not come in are not tried again.
        std::set<std::string> now2;
        for (const MediaItem& m : project_.media) now2.insert(mediaFileOnDisk(m.path));
        for (const QString& f : fresh)
            if (!now2.count(f.toStdString())) watchSkipped_.insert(f.toStdString());
    }
    if (waiting) folderTimer_->start();
    if (!ids.empty()) message(tr("Imported %n file(s) from a watch folder", "", int(ids.size())), 5000);
    return ids;
}

std::vector<Id> EditorState::importPsd(const QString& path, PsdImport mode, QString* error) {
    std::vector<Id> ids;
    std::string err;
    const std::string file = QFileInfo(path).absoluteFilePath().toStdString();
    const bool ok = edit(tr("Import %1").arg(QFileInfo(path).fileName()), [&](Project& p, Sequence&) {
        ids = montage::importPsd(p, file, mode, 5, &err);
        return !ids.empty();
    });
    if (!ok) {
        if (error) *error = QString::fromStdString(err.empty() ? "The Photoshop file could not be read" : err);
        return {};
    }
    return ids;
}

std::vector<Id> EditorState::importVectorLayers(const QString& path, QString* error) {
    std::vector<Id> ids;
    std::string err;
    const std::string file = QFileInfo(path).absoluteFilePath().toStdString();
    const bool ok = edit(tr("Import %1").arg(QFileInfo(path).fileName()), [&](Project& p, Sequence&) {
        ids = montage::importVectorLayers(p, file, 5, &err);
        return !ids.empty();
    });
    if (!ok) {
        if (error) *error = QString::fromStdString(err.empty() ? "The drawing's layers could not be read" : err);
        return {};
    }
    return ids;
}

std::vector<Id> EditorState::importFiles(const QStringList& paths, QStringList* errors, const QString& bin) {
    if (refuseReadOnly()) return {};
    std::vector<MediaItem> items;
    // Numbered frames in render formats, two or more of a run chosen: one image sequence each.
    std::map<std::string, std::pair<ImageSequence, int>> runs;
    if (prefs::toggle(QStringLiteral("import/imageSequences")))
        for (const QString& path : paths)
            if (ImageSequence seq; isFrameFormat(path.toStdString()) && detectImageSequence(QFileInfo(path).absoluteFilePath().toStdString(), seq)) {
                auto& run = runs[seq.pattern];
                run.first = seq;
                ++run.second;
            }
    std::set<std::string> made;
    std::vector<Id> fromFolders;  // what folders brought in, each a step of its own
    const Rational rate = sequence() && sequence()->fps.valid() ? sequence()->fps : Rational{24, 1};
    for (const QString& path : paths) {
        QFileInfo fi(path);
        if (ImageSequence seq; !fi.isDir() && isFrameFormat(path.toStdString()) &&
                               detectImageSequence(fi.absoluteFilePath().toStdString(), seq) && runs.count(seq.pattern) &&
                               runs[seq.pattern].second >= 2) {
            if (!made.insert(seq.pattern).second) continue;  // already made from another of its frames
            double dngRate = 0;
            seq.fps = cinemaDng(path.toStdString(), &dngRate) && dngRate > 0 ? rateFor(dngRate) : rate;  // CinemaDNG says its rate
            MediaItem m;
            std::string err;
            if (!probeMedia(imageSequencePath(seq), m, &err)) {
                if (errors) *errors << QString::fromStdString(err);
                continue;
            }
            m.bin = bin.toStdString();
            items.push_back(m);
            continue;
        }
        // A layered Photoshop file, in layers or as a sequence when so preferred (a step of its own).
        if (const QString how = prefs::text(QStringLiteral("import/psd"));
            !fi.isDir() && isPsdFile(path.toStdString()) && how != QLatin1String("merged")) {
            QString err;
            const auto layers = importPsd(path, how == QLatin1String("sequence") ? PsdImport::Sequence : PsdImport::Layers, &err);
            if (layers.empty() && errors) *errors << err;
            fromFolders.insert(fromFolders.end(), layers.begin(), layers.end());
            continue;
        }
        if (fi.isDir()) {
            QStringList children;
            for (const QFileInfo& c : QDir(path).entryInfoList(QDir::Files, QDir::Name)) children << c.absoluteFilePath();
            const auto inFolder = importFiles(children, errors, bin.isEmpty() ? fi.fileName() : bin + "/" + fi.fileName());
            fromFolders.insert(fromFolders.end(), inFolder.begin(), inFolder.end());
            continue;
        }
        MediaItem m;
        std::string err;
        if (!probeMedia(fi.absoluteFilePath().toStdString(), m, &err)) {
            if (errors) *errors << QString::fromStdString(err);
            continue;
        }
        m.bin = bin.toStdString();
        items.push_back(m);
    }
    std::vector<Id> ids = fromFolders;
    if (items.empty()) return ids;
    edit(items.size() == 1 ? tr("Import %1").arg(QString::fromStdString(items[0].name)) : tr("Import %n Files", "", int(items.size())),
         [&](Project& p, Sequence&) {
             for (auto& m : items) {
                 m.id = p.newId();
                 ids.push_back(m.id);
                 p.media.push_back(m);
             }
             return true;
         });
    for (const auto& m : items) startAudioDecode(m), startCredentialRead(m);
    return ids;
}

bool EditorState::removeMedia(Id id, QString* error) {
    const MediaItem* m = project_.findMedia(id);
    if (!m) return false;
    if (m->kind == MediaKind::Sequence && m->sequenceId == project_.activeSequence) {
        if (error) *error = tr("Cannot remove the open sequence");
        return false;
    }
    QString name = QString::fromStdString(m->name);
    const Id removedSource = sourceMedia_;
    bool ok = edit(tr("Remove %1").arg(name), [id](Project& p, Sequence&) {
        // (it and its subclips)
        std::set<Id> gone{id};
        for (const MediaItem& x : p.media)
            if (x.subclipOf == id) gone.insert(x.id);
        for (auto& s : p.sequences) {
            std::vector<Id> uses;
            for (auto* list : {&s.videoTracks, &s.audioTracks})
                for (auto& t : *list) {
                    for (auto& c : t.clips)
                        if (gone.count(c.mediaId)) uses.push_back(c.id);
                    // Its takes, and its clips in the track's versions not shown, go too.
                    std::erase_if(t.lanes, [&](const TakeLane& l) { return gone.count(l.mediaId) > 0; });
                    std::erase_if(t.sampler.passes, [&](const SamplerPass& ps) {
                        return std::none_of(t.lanes.begin(), t.lanes.end(), [&](const TakeLane& l) { return l.id == ps.lane; });
                    });
                    for (TrackVersion& v : t.versions) {
                        std::set<Id> removed;
                        for (const Clip& c : v.clips)
                            if (gone.count(c.mediaId)) removed.insert(c.id);
                        if (removed.empty()) continue;
                        std::erase_if(v.clips, [&](const Clip& c) { return removed.count(c.id) > 0; });
                        std::erase_if(v.transitions, [&](const Transition& tr) { return removed.count(tr.clipA) || removed.count(tr.clipB); });
                    }
                }
            if (!uses.empty()) edit::removeClips(p, s, uses, false);
        }
        const MediaItem* mi = p.findMedia(id);
        if (mi && mi->kind == MediaKind::Sequence) {
            Id sid = mi->sequenceId;
            p.sequences.erase(std::remove_if(p.sequences.begin(), p.sequences.end(),
                                             [sid](const Sequence& s) { return s.id == sid; }),
                              p.sequences.end());
        }
        // Its subclips go with it.
        p.media.erase(std::remove_if(p.media.begin(), p.media.end(), [id](const MediaItem& x) { return x.id == id || x.subclipOf == id; }),
                      p.media.end());
        return true;
    });
    if (ok && removedSource == id) setSourceMedia(0);
    return ok;
}

void EditorState::setSourceMedia(Id id) {
    sourceMedia_ = id;
    sourceIn_ = sourceOut_ = -1;
    if (const MediaItem* m = project_.findMedia(id); m && m->subclipOf && project_.findMedia(m->subclipOf)) {
        const double fps = sequence() ? sequence()->fpsValue() : 30.0;
        sourceMedia_ = m->subclipOf;
        sourceIn_ = FrameTime(std::floor(m->subclipIn * fps + 1e-6));
        sourceOut_ = std::max(sourceIn_, FrameTime(std::ceil(m->subclipOut * fps - 1e-6)) - 1);
    }
    sourceMarked();
    emit sourceChanged();
}

Id EditorState::makeSubclip(Id media, FrameTime in, FrameTime out, const QString& name) {
    const double fps = sequence() ? sequence()->fpsValue() : 30.0;
    auto sub = montage::makeSubclip(project_, media, double(in) / fps, double(out + 1) / fps, name.toStdString());
    if (!sub) return 0;
    Id id = 0;
    edit(tr("Make Subclip"), [&](Project& p, Sequence&) {
        sub->id = id = p.newId();
        p.media.push_back(*sub);
        return true;
    });
    return id;
}

std::vector<Id> EditorState::placeSound(const QString& path, int64_t first, int64_t count, int rate, FrameTime at, int track,
                                        bool insertMode, QString* error) {
    if (!sequence()) {
        if (error) *error = tr("No sequence is open");
        return {};
    }
    QString file = QFileInfo(path).absoluteFilePath();
    if (prefs::toggle(QStringLiteral("soundLibrary/copyToProject")) && !path_.isEmpty()) {
        // Into the project's folder, once: a file of that name there with the same bytes is this one.
        const QDir dir(QFileInfo(path_).absolutePath() + QStringLiteral("/Sound Effects"));
        dir.mkpath(QStringLiteral("."));
        const QFileInfo from(file);
        const auto same = [&](const QString& other) {
            if (QFileInfo(other).size() != from.size()) return false;
            QFile a(file), b(other);
            if (!a.open(QIODevice::ReadOnly) || !b.open(QIODevice::ReadOnly)) return false;
            while (!a.atEnd())
                if (a.read(1 << 20) != b.read(1 << 20)) return false;
            return true;
        };
        QString to = dir.filePath(from.fileName());
        for (int n = 2; QFileInfo::exists(to) && !same(to); ++n)
            to = dir.filePath(QStringLiteral("%1 %2.%3").arg(from.completeBaseName()).arg(n).arg(from.suffix()));
        if (!QFileInfo::exists(to) && !QFile::copy(file, to)) {
            if (error) *error = tr("Could not copy %1 into the project's folder").arg(from.fileName());
            return {};
        }
        file = QFileInfo(to).absoluteFilePath();
    }
    Id media = 0;
    for (const MediaItem& m : project_.media)
        if (!m.subclipOf && QString::fromStdString(m.path) == file) media = m.id;
    if (!media) {
        QStringList errors;
        const std::vector<Id> ids = importFiles({file}, &errors, tr("Sound Effects"));
        if (ids.empty()) {
            if (error) *error = errors.isEmpty() ? tr("Could not import %1").arg(file) : errors.join('\n');
            return {};
        }
        media = ids.front();
    }
    std::vector<Id> created;
    const int audioTrack = track >= 0 ? track : targetAudio_;
    apply(tr("Place Sound"), [&](Project& p, Sequence& s) {
        if (s.audioTracks.empty()) return edit::Result::fail("The sequence has no audio track");
        const edit::Result r = edit::placeSoundRange(p, s, media, at, first, count, rate,
                                                     {TrackKind::Audio, std::min(audioTrack, int(s.audioTracks.size()) - 1)}, insertMode);
        created = r.created;
        return r;
    });
    if (created.empty() && error) *error = tr("The sound could not be placed");
    if (!created.empty()) setSelection(created);
    return created;
}

void EditorState::setSourceIn(FrameTime t) {
    sourceIn_ = t;
    if (t >= 0 && sourceOut_ >= 0 && sourceOut_ <= t) sourceOut_ = -1;
    sourceMarked();
    emit sourceChanged();
}

void EditorState::setSourceOut(FrameTime t) {
    sourceOut_ = t;
    if (t >= 0 && sourceIn_ >= 0 && sourceIn_ >= t) sourceIn_ = -1;
    sourceMarked();
    emit sourceChanged();
}

void EditorState::sourceMarked() {
    markedIn_ = sourceIn_, markedOut_ = sourceOut_;
    markedFps_ = sequence() ? sequence()->fpsValue() : 0;
}

void EditorState::followSourceRate() {
    if (sourceIn_ < 0 && sourceOut_ < 0) return;
    const double fps = sequence() ? sequence()->fpsValue() : 0;
    if (fps <= 0 || markedFps_ <= 0) return;
    const double rate = fps / markedFps_;
    const FrameTime in = markedIn_ < 0 ? -1 : FrameTime(std::llround(double(markedIn_) * rate));
    const FrameTime out = markedOut_ < 0 ? -1 : std::max(in, FrameTime(std::llround(double(markedOut_ + 1) * rate)) - 1);
    if (in == sourceIn_ && out == sourceOut_) return;
    sourceIn_ = in, sourceOut_ = out;
    emit sourceChanged();
}

void EditorState::setSequencesAsClips(bool on) {
    if (sequencesAsClips_ == on) return;
    sequencesAsClips_ = on;
    emit sequencesAsClipsChanged(on);
}

void EditorState::setSourceKinds(bool video, bool audio) {
    if (!video && !audio) video = audio = true;
    if (video == sourceVideo_ && audio == sourceAudio_) return;
    sourceVideo_ = video;
    sourceAudio_ = audio;
    emit sourceKindsChanged();
}

QString EditorState::matchedText(const QString& clip, const std::string& space) {
    const ColorSpace* cs = space.empty() ? nullptr : findColorSpace(space);
    return cs ? tr("Sequence settings changed to match %1, its colour space to %2").arg(clip, language::engine(cs->label))
              : tr("Sequence settings changed to match %1").arg(clip);
}

bool EditorState::insertFromSource(bool overwriteMode) { return sourceEdit(overwriteMode ? SourceEdit::Overwrite : SourceEdit::Insert); }

bool EditorState::sourceEdit(SourceEdit mode) {
    const MediaItem* m = project_.findMedia(sourceMedia_);
    const Sequence* s = sequence();
    if (!m || !s) {
        message(tr("Load a clip in the Source monitor first"));
        return false;
    }
    if (m->kind == MediaKind::Sequence && m->sequenceId == s->id) {
        message(tr("A sequence cannot be edited into itself"));
        return false;
    }
    FrameTime at = s->inPoint >= 0 ? s->inPoint : s->playhead;
    double in = sourceIn_ >= 0 ? double(sourceIn_) : 0.0;
    double out = sourceOut_ >= 0 ? double(sourceOut_ + 1) : -1.0;
    TrackRef vt{TrackKind::Video, std::min(targetVideo_, int(s->videoTracks.size()) - 1)};
    TrackRef at_{TrackKind::Audio, std::min(targetAudio_, int(s->audioTracks.size()) - 1)};
    const bool insertMode = mode == SourceEdit::Insert || mode == SourceEdit::SmartInsert;
    // Ripple Overwrite replaces the clip under the playhead on the target video track (else the audio one).
    Id replaced = 0;
    if (mode == SourceEdit::RippleOverwrite) {
        const Clip* c = edit::clipAt(*s, vt, s->playhead);
        if (!c) c = edit::clipAt(*s, at_, s->playhead);
        if (!c) {
            message(tr("Put the playhead over the clip to replace"));
            return false;
        }
        replaced = c->id;
    } else if (mode == SourceEdit::SmartInsert) {
        at = edit::nearestEdit(*s, vt, s->playhead);
    } else if (mode == SourceEdit::Append) {
        at = s->duration();
    }
    std::vector<Id> created;
    bool matched = false;
    std::string space;  // (the colour space the sequence took from the clip)
    const QString label = mode == SourceEdit::Overwrite         ? tr("Overwrite")
                          : mode == SourceEdit::Append          ? tr("Append at End")
                          : mode == SourceEdit::PlaceOnTop      ? tr("Place on Top")
                          : mode == SourceEdit::RippleOverwrite ? tr("Ripple Overwrite")
                          : mode == SourceEdit::SmartInsert     ? tr("Smart Insert")
                                                                : tr("Insert");
    // A sequence as its own clips (insert, overwrite, append, smart insert), at the same frame rate; else nested.
    const bool asClips = sequencesAsClips_ && m->kind == MediaKind::Sequence && mode != SourceEdit::PlaceOnTop &&
                         mode != SourceEdit::RippleOverwrite;
    bool nestedInstead = false;
    FrameTime placedEnd = -1;  // where the sequence's clips end (the first created is not the last)
    bool ok = apply(label, [&](Project& p, Sequence& sq) {
        const double was = sq.fpsValue();
        const std::string spaceWas = sq.colorSpace;
        matched = edit::matchSequenceToMedia(sq, *m);
        if (sq.colorSpace != spaceWas) space = sq.colorSpace;
        // (what was marked, and where it goes, were counted at the rate the sequence had)
        if (const double rate = sq.fpsValue() / was; rate != 1) {
            in *= rate;
            if (out >= 0) out *= rate;
            at = FrameTime(std::llround(double(at) * rate));
        }
        if (asClips) {
            const Sequence* src = p.findSequence(m->sequenceId);
            if (src && src->fps == sq.fps) {
                edit::Result r = edit::placeSequenceClips(p, sq, m->sequenceId, FrameTime(in), out < 0 ? -1 : FrameTime(out), at, vt.index,
                                                          at_.index, insertMode, sourceVideo_, sourceAudio_);
                const FrameTime end = out < 0 ? src->duration() : std::min(FrameTime(out), src->duration());
                placedEnd = at + std::max<FrameTime>(0, end - FrameTime(in));
                created = r.created;
                return r;
            }
            nestedInstead = true;
        }
        edit::Result r = mode == SourceEdit::PlaceOnTop ? edit::placeOnTop(p, sq, m->id, at, in, out, vt, at_, sourceVideo_, sourceAudio_)
                         : mode == SourceEdit::RippleOverwrite
                             ? edit::rippleOverwrite(p, sq, replaced, m->id, in, out, vt, at_, sourceVideo_, sourceAudio_)
                             : edit::placeMedia(p, sq, m->id, at, in, out, vt, at_, insertMode, sourceVideo_, sourceAudio_);
        created = r.created;
        return r;
    });
    if (ok && nestedInstead) message(tr("%1 runs at another frame rate, so it went in nested").arg(QString::fromStdString(m->name)), 6000);
    if (ok && !created.empty()) {
        if (placedEnd >= 0) setPlayhead(placedEnd);
        else if (const Clip* c = edit::clipById(*sequence(), created.front())) setPlayhead(c->end());
        setSelection(created);
        if (matched) message(matchedText(QString::fromStdString(m->name), space), 6000);
    }
    return ok;
}

// ---------------------------------------------------------------------------
// Sequences

void EditorState::followProject(Project p) {
    if (saving()) finishSaving();
    leaveSaves();
    if (gesture_) gesture_.reset();
    // The first one, also for an untitled project: another project from here on (what was offered for this one, by
    // its ids, is withdrawn).
    const bool first = !followed_ || !path_.isEmpty() || readOnly_;
    followed_ = true;
    if (first) {
        // (no longer this file's project: saving it asks where, so the colourist's never lands on the file this was)
        releaseLock();
        path_.clear();
        realPath_.clear();
        readOnly_ = false;
        lockHolder_.clear();
        lockFree_ = false;
        newer_ = false;
        ++projectGeneration_;
        stopFootageScan();
        maskObjects_.clear();
        paintEffect_ = 0;
        emit lockStateChanged();
    }
    const Id was = project_.activeSequence;
    std::set<std::string> known;
    for (const MediaItem& m : project_.media) known.insert(m.path);
    project_ = std::move(p);
    if (!project_.findSequence(project_.activeSequence) && !project_.sequences.empty()) project_.activeSequence = project_.sequences.front().id;
    history_.clear();
    bool added = false;
    for (const MediaItem& m : project_.media)
        if (!known.count(m.path)) {
            startAudioDecode(m);
            added = true;
        }
    if (added) offlineChecked_.clear();
    pruneSelection();
    if (was != project_.activeSequence) emit sequenceSwitched();
    emit projectChanged();
    emit historyChanged();
    if (first) emit fileStateChanged();
}

void EditorState::setActiveSequence(Id id) {
    if (!project_.findSequence(id) || id == project_.activeSequence) return;
    if (gesture_) endGesture(true);
    project_.activeSequence = id;
    selection_.clear();
    selectionSet_.clear();
    selectedTransition_ = 0;
    inspectedChain_ = 0;
    history_.touch();
    emit sequenceSwitched();
    emit selectionChanged();
    emit projectChanged();
}

Id EditorState::newSequence(const QString& name, int w, int h, Rational fps) {
    Id sid = 0;
    edit(tr("New Sequence"), [&](Project& p, Sequence&) {
        Sequence s = makeSequence(p, name.toStdString(), w, h, fps);
        sid = s.id;
        p.sequences.push_back(s);
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Sequence;
        m.name = name.toStdString();
        m.sequenceId = sid;
        m.hasVideo = m.hasAudio = true;
        m.width = w;
        m.height = h;
        m.fps = fps;
        p.media.push_back(m);
        return true;
    });
    if (sid) setActiveSequence(sid);
    return sid;
}

// ---------------------------------------------------------------------------
// Files

struct EditorState::Save {
    QString path, real;                      // (realPath)
    std::weak_ptr<ProjectWriter> writer;     // what writes it
    std::shared_ptr<const Project> project;  // (as it was written, once it is)
    std::promise<void> written;              // it is, or could not be
    std::string nameWas;               // the project's name when it was asked for
    uint64_t revision = 0;             // and its revision
    QDateTime asked;                   // when that was,
    QElapsedTimer since;               // and how long ago (whatever becomes of the clock)
    bool locked = false;               // it holds the file's lock: written only while it still does
    QDateTime diskWas;                 // the file's time as last read or written, when that is known
    // What became of it.
    bool saved = false, lost = false;
    QString error, holder;             // (who has taken it over)
    bool gaveUp = false;               // what asked for it waited, and no longer does
    std::map<std::string, std::string> networks;
    QDateTime diskTime;
};

namespace {
bool runsLearnedNetwork(const Project& p) {
    for (const Sequence& s : p.sequences)
        for (const Track& t : s.videoTracks)
            for (const Clip& c : t.clips)
                for (const Effect& e : c.effects)
                    if (e.type == "learned_effect") return true;
    return false;
}

// Renews the lock this process holds of a project's file: false when someone else took it over, and who (nobody's name when
// they have let go of it again). Let go of again with the file as it was (`diskWas`, when that is known), nothing was done
// to it, and it is taken back.
bool keepLock(const std::string& file, bool again, const QDateTime& diskWas, QString& holder) {
    if (refreshProjectLockState(file, again) != RefreshResult::Lost) return true;
    const LockStatus st = projectLockStatus(file);
    // (this editor's after all: the look before it failed as the drive came back, or another thread here has taken it back)
    if (st.state == LockState::Mine) return true;
    if (st.state == LockState::Free && diskWas.isValid() && QFileInfo(QString::fromStdString(file)).lastModified() == diskWas &&
        acquireProjectLock(file) == LockResult::Acquired)
        return true;
    holder = QString::fromStdString(st.owner.describe());
    return false;
}
}  // namespace

QString EditorState::realPath(const QString& path) const {
    if (path.isEmpty()) return {};
    const auto named = [clean = QDir::cleanPath(QFileInfo(path).absoluteFilePath())](const QString& known) {
        return !known.isEmpty() && QDir::cleanPath(QFileInfo(known).absoluteFilePath()) == clean;
    };
    if (named(path_)) return realPath_;
    for (const auto* list : {&saves_, &behind_})
        for (auto s = list->rbegin(); s != list->rend(); ++s)
            if (named((*s)->path)) return (*s)->real;
    return askRealPath(path);
}

bool EditorState::filesPending() const {
    return !saves_.empty() || !behind_.empty() || writer_->heldUp() ||
           std::any_of(aside_.begin(), aside_.end(), [](const Aside& a) { return a.writer->busy(); }) ||
           std::any_of(beats_.begin(), beats_.end(), [](const auto& b) { return b.second->heldUp(); });
}

bool EditorState::heldUpIn(const QString& folder) const {
    // (the open project's: wherever it is asked about, as its history is beside it)
    const auto overdue = [](const auto& s) { return s->since.elapsed() >= ProjectWriter::overdueMs(); };
    if (writer_->heldUp() || std::any_of(saves_.begin(), saves_.end(), overdue)) return true;
    const auto here = [in = QDir::cleanPath(folder)](const QString& file) { return QFileInfo(file).absolutePath() == in; };
    return std::any_of(behind_.begin(), behind_.end(), [&](const auto& s) { return overdue(s) && here(s->path); }) ||
           std::any_of(aside_.begin(), aside_.end(), [&](const Aside& a) { return a.folder == QDir::cleanPath(folder) && a.writer->heldUp(); }) ||
           std::any_of(beats_.begin(), beats_.end(), [&](const auto& b) { return here(b.first) && b.second->heldUp(); });
}

std::shared_ptr<EditorState::Save> EditorState::pendingSave(const QString& real) const {
    for (const auto* list : {&saves_, &behind_})
        for (auto s = list->rbegin(); s != list->rend(); ++s)
            if ((*s)->real == real) return *s;
    return nullptr;
}

void EditorState::chooseWriter(const QString& real) {
    // After a save of the same file still waiting, so that the file ends as the later. Any other goes to a new one when
    // this one is held up: a copy saved to a drive that works does not wait for one that does not.
    std::shared_ptr<ProjectWriter> to;
    if (const auto before = pendingSave(real)) to = before->writer.lock();
    if (!to && writer_->heldUp()) to = std::make_shared<ProjectWriter>();
    if (to && to != writer_) setWriterAside(std::move(to));
}

void EditorState::setWriterAside(std::shared_ptr<ProjectWriter> next) {
    std::erase_if(aside_, [&](const Aside& a) { return a.writer == next || !a.writer->busy(); });
    aside_.push_back({std::exchange(writer_, std::move(next)), path_.isEmpty() ? QString() : QFileInfo(path_).absolutePath()});
}

std::shared_ptr<EditorState::Save> EditorState::beginSave(const QString& path, SaveTold told, QString* error) {
    if (gesture_) endGesture(true);
    const QString real = realPath(path);
    const bool sameFile = !path_.isEmpty() && real == realPath_;
    if (sameFile && readOnly_) {
        if (error)
            *error = lockHolder_.isEmpty() ? tr("The project is open read-only: use Edit Project, or Save As to keep a copy of your own")
                                           : tr("%1 is editing this project: Save As to keep a copy of your own").arg(lockHolder_);
        return nullptr;
    }
    auto save = std::make_shared<Save>();
    save->path = path;
    save->real = real;
    const std::shared_ptr<Save> before = pendingSave(real);
    save->locked = (sameFile && holdsLock_) || (before && before->locked);
    if (sameFile && !before) save->diskWas = diskTime_;
    if (!sameFile && !save->locked) {
        LockOwner holder;
        const LockResult r = acquireProjectLock(path.toStdString(), &holder);
        if (r == LockResult::HeldByOther) {
            if (error) *error = tr("%1 is editing %2").arg(QString::fromStdString(holder.describe()), QFileInfo(path).fileName());
            return nullptr;
        }
        save->locked = r == LockResult::Acquired;
    }
    const auto project = std::make_shared<Project>(project_);
    work::add(work::Kind::ProjectCopies);
    save->nameWas = project_.name;
    save->revision = history_.revision();
    save->asked = QDateTime::currentDateTime();
    save->since.start();
    if (save->nameWas.empty() || save->nameWas == "Untitled") project->name = QFileInfo(path).completeBaseName().toStdString();
    save->project = project;
    chooseWriter(real);
    save->writer = writer_;
    saves_.push_back(save);
    const std::shared_future<void> written = save->written.get_future().share();
    writer_->add(
        QStringLiteral("save"),
        [save] {
            const auto done = qScopeGuard([&save] { save->written.set_value(); });
            const std::string file = save->path.toStdString();
            // (Learned networks trained before the project had a file are kept beside it, not left in the temporary
            // folder: in a copy of its own, as a recovery copy may be written of this one meanwhile.)
            if (runsLearnedNetwork(*save->project)) {
                auto own = std::make_shared<Project>(*save->project);
                save->networks = keepLearnedNetworks(*own, file);
                if (!save->networks.empty()) save->project = std::move(own);
            }
            std::string err;
            // Taken over while this machine slept or lost the drive: the other editor's work is not overwritten, also when
            // they are done with it. Asked when the file is about to be replaced, however long writing it took.
            const auto ours = [&] {
                save->lost = save->locked && !keepLock(file, true, save->diskWas, save->holder);
                return !save->lost;
            };
            save->saved = saveProject(*save->project, file, &err, ours);
            save->error = QString::fromStdString(err);
            if (!save->saved) return;
            save->diskTime = QFileInfo(save->path).lastModified();
            QFile::remove(save->path + ".autosave");
        },
        [state = QPointer<EditorState>(this), save, told = std::move(told)] {
            if (state) state->settleSave(save, told);
        });
    emit savingBegun(project, written);
    return save;
}

bool EditorState::startSave(const QString& path, SaveTold told, QString* error) { return beginSave(path, std::move(told), error) != nullptr; }

bool EditorState::save(const QString& path, QString* error) {
    const std::shared_ptr<Save> save = beginSave(path, {}, error);
    if (!save) return false;
    if (!finishSaving()) {
        save->gaveUp = true;
        if (error) *error = stillSaving(path);
        return false;
    }
    if (!save->saved && error) *error = save->error;
    return save->saved;
}

void EditorState::settleSave(const std::shared_ptr<Save>& save, const SaveTold& told) {
    const auto at = std::find(saves_.begin(), saves_.end(), save);
    const bool behind = at == saves_.end();
    if (behind) {
        std::erase(behind_, save);
    } else {
        // (those asked for before it that are still held up are behind it now: the project is no longer theirs)
        if (save->saved) behind_.insert(behind_.end(), saves_.begin(), at);
        saves_.erase(save->saved ? saves_.begin() : at, at + 1);
    }
    // (saved again since, to the same file: that one says how it went)
    const bool again = pendingSave(save->real) != nullptr;
    const bool sameFile = !path_.isEmpty() && save->real == realPath_;
    if (save->lost) save->error = tr("%1 took over this project: Save As to keep your changes").arg(save->holder);
    if (behind || !save->saved) {
        if (save->lost && sameFile && holdsLock_ && !behind) {
            holdsLock_ = false;
            readOnly_ = true;
            lockHolder_ = save->holder;
            emit lockStateChanged();
        } else if (save->locked && !save->lost && !sameFile && !again) {
            // (the lock taken for it, or kept for it when the project moved to another file meanwhile)
            letGoOf(save->path);
        }
        // (one behind that was written is of no more interest; one that was not is told of, and which file it is, as the
        // project is another by now)
        if (save->saved || again || closing_) return;
        const QString file = QDir::toNativeSeparators(save->path);
        if (told) told(false, behind ? file + QStringLiteral("\n\n") + save->error : save->error);
        else if (save->gaveUp) message(file + QStringLiteral(": ") + save->error, 15000);
        return;
    }
    if (!sameFile) {
        releaseLock();  // the file it was let go of
        holdsLock_ = save->locked;
        newer_ = false;
        newerLosses_.clear();
        if (readOnly_ || !lockHolder_.isEmpty()) {
            readOnly_ = false;
            lockHolder_.clear();
            emit lockStateChanged();
        }
    }
    if (project_.name == save->nameWas) project_.name = save->project->name;  // (unless it was named meanwhile)
    if (!save->networks.empty()) repointLearnedNetworks(project_, save->networks);
    path_ = save->path;
    realPath_ = save->real;
    savedRevision_ = save->revision;
    diskTime_ = save->diskTime;
    lastRefresh_ = QDateTime::currentDateTimeUtc();
    const QPointer<EditorState> alive(this);
    emit fileStateChanged();
    if (alive) emit projectSaved(save->project, save->asked);
    if (told && !again && !closing_ && alive) told(true, {});
}

QString EditorState::savingTo() const { return saves_.empty() ? path_ : saves_.back()->path; }

bool EditorState::savingAsItIs() const { return !saves_.empty() && saves_.back()->revision == history_.revision(); }

qint64 EditorState::savingFor() const { return saves_.empty() ? 0 : saves_.back()->since.elapsed(); }

bool EditorState::finishWriter(const std::shared_ptr<ProjectWriter>& writer, const QString& file) {
    return writer->finish(0, [&] {
        if (asking_) return false;  // (asked by what runs while it is waited for already)
        if (!waitForWriter) {
            writer->wait();
            return true;
        }
        const QScopedValueRollback<bool> asking(asking_, true);
        const QScopedValueRollback<QString> its(waitedFor_, file);
        return waitForWriter(*writer);
    });
}

void EditorState::finishBehind() {
    std::set<std::shared_ptr<ProjectWriter>> waited;
    for (const std::shared_ptr<Save>& save : std::vector(behind_)) {
        const std::shared_ptr<ProjectWriter> writer = save->writer.lock();
        if (writer && waited.insert(writer).second) finishWriter(writer, save->path);
    }
}

bool EditorState::finishSaving() {
    for (;;) {
        // (what was asked for last first: once that is written, one before it that is held up may no longer matter)
        const std::shared_ptr<ProjectWriter> writer = writer_->busy() || saves_.empty() ? writer_ : saves_.back()->writer.lock();
        if (!writer) return true;
        if (!finishWriter(writer)) return false;
        if (saves_.empty() && !writer_->busy()) return true;
    }
}

QString EditorState::stillSaving(const QString& path) const {
    const QString file = QFileInfo(!path.isEmpty() ? path : waitedFor_.isEmpty() ? savingTo() : waitedFor_).fileName();
    return tr("%1 is still being saved").arg(!file.isEmpty() ? file : project_.name.empty() ? QStringLiteral("Untitled") : QString::fromStdString(project_.name));
}

void EditorState::leaveSaves() {
    // (a version being written that is not held up is waited for as ever, on the same writer)
    const bool leave = saves_.empty() ? writer_->heldUp() : writer_->busy();
    behind_.insert(behind_.end(), saves_.begin(), saves_.end());
    saves_.clear();
    if (leave) setWriterAside(std::make_shared<ProjectWriter>());
}

void EditorState::releaseLock() {
    // (one that a save not yet written needs is let go of when that is: Save As, and to the first file again)
    if (holdsLock_ && !path_.isEmpty())
        if (const auto pending = pendingSave(realPath_); !pending || !pending->locked) letGoOf(path_);
    holdsLock_ = false;
}

QString leftOutText(const ProjectOrigin& origin) {
    const QString what = QString::fromStdString(unknownText(origin));
    return what.isEmpty() ? QStringLiteral(".") : QStringLiteral(": ") + what;
}

QString newerProjectNote(const QString& file) {
    if (!projectFileIsNewer(file.toStdString())) return {};
    return EditorState::tr("A newer version of Montage saved %1. What this version does not know of it is left out%2")
        .arg(QFileInfo(file).fileName(), leftOutText(projectFileOrigin(file.toStdString())));
}

void EditorState::sayNewer() {
    message(newerLosses_.isEmpty()
                ? tr("Opened read-only: a newer version of Montage saved this project. Save As keeps a copy in this version's format.")
                : tr("Opened read-only: a newer version of Montage saved this project, and saving it here would lose what this "
                     "version does not know (%1). Save As keeps a copy without it.")
                      .arg(newerLosses_.join(QStringLiteral(", "))),
            15000);
}

namespace {
// Whether a newer Montage saved the file, and what this one would leave out of it.
struct Origin {
    bool newer = false;
    QStringList losses;
};
Origin originOf(const QString& path) {
    Origin o;
    o.newer = projectFileIsNewer(path.toStdString());
    if (o.newer)
        for (const std::string& u : projectFileOrigin(path.toStdString()).unknown) o.losses << QString::fromStdString(u);
    return o;
}
}  // namespace

bool EditorState::readOrigin(const QString& path) {
    Origin o = originOf(path);
    newer_ = o.newer;
    newerLosses_ = std::move(o.losses);
    return newer_;
}

bool EditorState::open(const QString& path, QString* error, Access access) {
    const QString real = askRealPath(path);
    // (this project's, perhaps to the file opened)
    bool saved = !saving() || finishSaving();
    while (saved && pendingSave(real)) {
        const std::shared_ptr<ProjectWriter> writer = pendingSave(real)->writer.lock();
        saved = writer && finishWriter(writer, path);
    }
    if (!saved) {
        if (error) *error = stillSaving(saving() ? QString() : path);
        return false;
    }
    Project p;
    std::string err;
    if (!loadProject(path.toStdString(), p, &err, NewerProject::Read)) {
        if (error) *error = QString::fromStdString(err);
        return false;
    }
    checkStereoMedia(p);
    // A newer Montage's project: read-only, its lock left alone (core/ProjectCompat.h). (Said of the open project only once
    // this one takes its place: it may yet be refused.)
    Origin origin = originOf(path);
    if (origin.newer) access = Access::ReadOnly;
    const bool sameFile = !path_.isEmpty() && real == realPath_;
    LockResult lock = LockResult::Unavailable;
    LockOwner holder;
    if (access != Access::ReadOnly) {
        lock = acquireProjectLock(path.toStdString(), &holder);
        if (lock == LockResult::HeldByOther && access == Access::Edit) {
            if (error) *error = tr("%1 is editing this project").arg(QString::fromStdString(holder.describe()));
            return false;
        }
    } else {
        const LockStatus st = projectLockStatus(path.toStdString());
        if (st.state == LockState::Theirs) holder = st.owner;
        if (sameFile && st.state == LockState::Mine) letGoOf(path);
    }
    leaveSaves();
    if (!sameFile) releaseLock();
    holdsLock_ = lock == LockResult::Acquired;
    readOnly_ = access == Access::ReadOnly || lock == LockResult::HeldByOther;
    lockHolder_ = readOnly_ && !holder.host.empty() ? QString::fromStdString(holder.describe()) : QString();
    newer_ = origin.newer;
    newerLosses_ = std::move(origin.losses);
    lockFree_ = readOnly_ && lockHolder_.isEmpty() && !newer_;
    diskTime_ = QFileInfo(path).lastModified();
    lastRefresh_ = QDateTime::currentDateTimeUtc();
    if (gesture_) gesture_.reset();
    ++projectGeneration_;
    stopFootageScan();
    followed_ = false;
    maskObjects_.clear();
    paintEffect_ = 0;
    project_ = std::move(p);
    // The last project's files are let go (idle decoders keep them open, which on Windows stops their folder being
    // moved or renamed, as when a card is relinked).
    MediaPool::instance().clear();
    history_.clear();
    savedRevision_ = history_.revision();
    path_ = path;
    realPath_ = real;
    selection_.clear();
    selectionSet_.clear();
    selectedTransition_ = 0;
    inspectedChain_ = 0;
    sourceMedia_ = 0;
    sourceIn_ = sourceOut_ = -1;
    targetVideo_ = targetAudio_ = 0;
    offlineChecked_.clear();
    for (const auto& m : project_.media) startAudioDecode(m);
    emit sequenceSwitched();
    emit selectionChanged();
    emit sourceChanged();
    emit projectChanged();
    emit historyChanged();
    emit fileStateChanged();
    emit lockStateChanged();
    if (newer_) sayNewer();
    lookAtOldFootage();
    return true;
}

namespace {
// The first few of the names, and how many more there are.
QString someNames(const QStringList& names) {
    constexpr int kNamed = 3;
    const QString named = names.mid(0, kNamed).join(QStringLiteral(", "));
    return names.size() <= kNamed ? named : EditorState::tr("%1 and %n more", "", int(names.size()) - kNamed).arg(named);
}
}  // namespace

void EditorState::stopFootageScan() {
    if (footageScan_) *footageScan_ = true;
    footageScan_.reset();
}

void EditorState::lookAtOldFootage() {
    stopFootageScan();
    std::vector<OldFootage> look;
    for (const MediaItem& m : project_.media) {
        if (!project_.footageToLookAt.count(m.id) || !QFileInfo::exists(QString::fromStdString(mediaFileOnDisk(m.path)))) continue;
        const Interpretation in = interpretationOf(m);
        look.push_back({m.id, m.path, !in.orientation.empty(), !in.sound.empty()});
    }
    if (look.empty()) return;
    const auto cancel = footageScan_ = std::make_shared<std::atomic<bool>>(false);
    QPointer<EditorState> self(this);
    (void)QtConcurrent::run(longWork(), [self, look, cancel]() mutable {
        auto say = [&](bool sound) {
            if (QCoreApplication* app = QCoreApplication::instance())
                QMetaObject::invokeMethod(app, [self, look, cancel, sound] {
                    if (self && !*cancel) self->footageScanned(look, sound);
                }, Qt::QueuedConnection);
        };
        for (OldFootage& f : look) {
            if (*cancel) return;
            bool opened = false;
            const bool mirrored = f.turned && askedMirrored(f.path, &opened);
            f.found = mirrored ? SoundPlacing::Differs : opened || !f.turned ? SoundPlacing::Same : SoundPlacing::Unknown;
            f.unread = f.found == SoundPlacing::Unknown;
        }
        say(false);
        for (OldFootage& f : look) {
            if (*cancel) return;
            f.found = f.joined ? soundPlacing(f.path, false, cancel.get()) : SoundPlacing::Same;
        }
        say(true);
    });
}

void EditorState::footageScanned(const std::vector<OldFootage>& found, bool sound) {
    if (sound) footageScan_.reset();
    QStringList names;
    bool changed = false;
    // (in every state undo can bring back too; nothing to save)
    auto everywhere = [&](const std::function<bool(Project&)>& f) {
        const bool here = f(project_);
        history_.forEachState(f, gesture_ ? &gesture_->origin : nullptr);
        if (gesture_) gesture_->base.reset();
        return here;
    };
    for (const OldFootage& o : found) {
        const MediaItem* item = project_.findMedia(o.id);
        // (one its editor has interpreted meanwhile, or linked to another file, is as they said)
        if (!item || !project_.footageToLookAt.count(o.id) || uninterpretedPath(item->path) != uninterpretedPath(o.path)) continue;
        const bool marked = sound ? o.joined : o.turned;
        if (marked && o.found == SoundPlacing::Differs) names << QString::fromStdString(item->name);
        if (marked && o.found == SoundPlacing::Same) {
            // Seen or heard the same either way: read as any other file.
            const std::string was = item->path, file = uninterpretedPath(was);
            everywhere([&](Project& p) {
                bool any = false;
                for (MediaItem& m : p.media) {
                    if ((m.id != o.id && m.subclipOf != o.id) || uninterpretedPath(m.path) != file) continue;
                    Interpretation in = interpretationOf(m);
                    (sound ? in.sound : in.orientation).clear();
                    m.path = interpretedPath(m.path, in);
                    any = true;
                }
                return any;
            });
            changed = true;
            MediaPool::instance().forget(was);
            for (const MediaItem& m : project_.media)
                if (!m.subclipOf && uninterpretedPath(m.path) == file) startAudioDecode(m);
        }
        // (what could not be read stays to be looked at another time)
        if (o.found != SoundPlacing::Unknown && !o.unread && (sound || !o.joined))
            everywhere([&](Project& p) { return p.footageToLookAt.erase(o.id) > 0; });
    }
    if (changed) emit projectChanged();
    names.removeDuplicates();
    if (names.isEmpty()) return;
    message((sound ? tr("Heard as this project had them, their sound end to end and not at the times their files give: %1. Interpret Footage changes it.")
                   : tr("Shown as this project had them, not mirrored as their files ask: %1. Interpret Footage changes it."))
                .arg(someNames(names)),
            15000);
}

bool EditorState::canTakeEdit() const {
    if (!readOnly_ || path_.isEmpty() || newer_) return false;
    const LockState s = projectLockStatus(path_.toStdString()).state;
    return s == LockState::Free || s == LockState::Stale || s == LockState::Mine;
}

bool EditorState::takeEdit(QString* error, bool discardChanges) {
    if (saving() && !finishSaving()) {
        if (error) *error = stillSaving();
        return false;
    }
    if (!readOnly_) return true;
    if (path_.isEmpty()) return false;
    if (newer_) {
        if (error) *error = tr("A newer version of Montage saved this project: Save As to edit a copy in this version's format");
        return false;
    }
    if (isModified() && !discardChanges) {
        if (error) *error = tr("Your changes here are not saved: Save As to keep them, or discard them to edit the saved project");
        return false;
    }
    LockOwner holder;
    const LockResult r = acquireProjectLock(path_.toStdString(), &holder);
    if (r == LockResult::HeldByOther) {
        lockHolder_ = QString::fromStdString(holder.describe());
        if (error) *error = tr("%1 is editing this project").arg(lockHolder_);
        emit lockStateChanged();
        return false;
    }
    if (r == LockResult::Unavailable) {
        if (error) *error = tr("The project's folder cannot be written to");
        return false;
    }
    holdsLock_ = true;
    if (!reloadFromDisk()) {  // the latest saved version, not what was on screen when its editor last saved
        releaseLock();
        if (error) *error = tr("The project could not be read again");
        return false;
    }
    if (newer_) {  // (saved by a newer Montage since it was opened)
        releaseLock();
        if (error) *error = tr("A newer version of Montage saved this project: Save As to edit a copy in this version's format");
        return false;
    }
    readOnly_ = false;
    lockHolder_.clear();
    lockFree_ = false;
    lastRefresh_ = QDateTime::currentDateTimeUtc();
    emit lockStateChanged();
    emit fileStateChanged();
    message(tr("You are editing %1").arg(QFileInfo(path_).fileName()), 4000);
    return true;
}

bool EditorState::reloadFromDisk() {
    Project p;
    if (!loadProject(path_.toStdString(), p, nullptr, NewerProject::Read)) return false;  // being written just now: tried again later
    // Whoever is editing it may have saved it with a newer Montage since, or with this one a copy of what was a newer one's.
    const bool wasNewer = newer_;
    if (readOrigin(path_)) lockFree_ = false;
    if (newer_ != wasNewer) emit lockStateChanged();
    checkStereoMedia(p);
    std::map<Id, FrameTime> heads;
    for (const Sequence& s : project_.sequences) heads[s.id] = s.playhead;
    for (Sequence& s : p.sequences)
        if (const auto it = heads.find(s.id); it != heads.end()) s.playhead = it->second;
    if (p.findSequence(project_.activeSequence)) p.activeSequence = project_.activeSequence;
    const bool switched = p.activeSequence != project_.activeSequence;
    if (gesture_) gesture_.reset();
    ++projectGeneration_;
    stopFootageScan();
    followed_ = false;
    maskObjects_.clear();
    paintEffect_ = 0;
    std::set<std::string> known;
    for (const MediaItem& m : project_.media) known.insert(m.path);
    project_ = std::move(p);
    history_.clear();
    savedRevision_ = history_.revision();
    diskTime_ = QFileInfo(path_).lastModified();
    offlineChecked_.clear();
    for (const MediaItem& m : project_.media)
        if (!known.count(m.path)) startAudioDecode(m);
    pruneSelection();
    if (switched) emit sequenceSwitched();
    emit projectChanged();
    emit historyChanged();
    emit fileStateChanged();
    lookAtOldFootage();
    return true;
}

ProjectWriter& EditorState::beatOf(const QString& file) {
    std::shared_ptr<ProjectWriter>& beat = beats_[file];
    if (!beat) beat = std::make_shared<ProjectWriter>();
    return *beat;
}

void EditorState::letGoOf(const QString& file) {
    // (after a renewal under way, which would write the lock again)
    ProjectWriter& beat = beatOf(file);
    beat.add(QStringLiteral("release"), [file = file.toStdString()] { releaseProjectLock(file); });
    beat.wait(beat.untilHeldUp());
}

void EditorState::checkSharedState(bool now) {
    std::erase_if(beats_, [this](const auto& b) { return b.first != path_ && !b.second->busy(); });
    if (saving() || (holdsLock_ && !path_.isEmpty())) {
        if (now || !lastRefresh_.isValid() || lastRefresh_.secsTo(QDateTime::currentDateTimeUtc()) >= renewSeconds_) renewLocks(now);
    } else if (readOnly_ && !path_.isEmpty()) {  // (else opened without a lock: its folder cannot be written to)
        lookAtShared(now);
    }
}

void EditorState::renewLocks(bool now) {
    // On other threads, one for each file: a drive that stopped answering would hold up the window too. During a save as
    // well, which renews its file's lock only as it takes the file's place: one longer than a lock lasts would let another
    // editor take it over. (One gone missing is left to the save then, which finds out whether it was taken over.)
    lastRefresh_ = QDateTime::currentDateTimeUtc();
    const bool again = !saving();
    QStringList files;
    if (holdsLock_ && !path_.isEmpty()) files << path_;
    for (const auto& s : saves_)
        if (s->locked) files << s->path;
    files.removeDuplicates();
    for (const QString& file : files) {
        ProjectWriter& beat = beatOf(file);
        if (now)
            beat.finish();
        else if (beat.busy())
            continue;
        struct Beat {
            bool lost = false;
            QString holder;
        };
        const auto found = std::make_shared<Beat>();
        beat.add(
            QStringLiteral("lock"), [file = file.toStdString(), again, diskWas = diskTime_, found] { found->lost = !keepLock(file, again, diskWas, found->holder); },
            [state = QPointer<EditorState>(this), file, project = projectGeneration_, found] {
                // (while it is being saved, the save finds out)
                if (state && found->lost && state->holdsLock_ && !state->saving() && state->projectGeneration_ == project && state->path_ == file)
                    state->lockLost(found->holder);
            });
        if (now) beat.finish();
    }
}

void EditorState::lockLost(const QString& holder) {
    holdsLock_ = false;
    readOnly_ = true;
    lockHolder_ = holder;
    message(tr("%1 took over this project: it is read-only now (Save As keeps your changes)").arg(lockHolder_), 8000);
    emit lockStateChanged();
}

struct EditorState::SharedFile {
    QDateTime saved;  // (not valid: it is not there)
    LockStatus lock;
};

void EditorState::lookAtShared(bool now) {
    ProjectWriter& beat = beatOf(path_);
    if (now)
        beat.finish();
    else if (beat.busy())
        return;
    const auto found = std::make_shared<SharedFile>();
    beat.add(
        QStringLiteral("look"),
        [path = path_, found] {
            found->saved = QFileInfo(path).lastModified();
            found->lock = projectLockStatus(path.toStdString());
        },
        [state = QPointer<EditorState>(this), path = path_, project = projectGeneration_, found] {
            if (state && state->readOnly_ && !state->saving() && state->projectGeneration_ == project && state->path_ == path) state->followShared(*found);
        });
    if (now) beat.finish();
}

void EditorState::followShared(const SharedFile& found) {
    // Saved by its editor: read again (never over changes of this editor's not yet saved: Save As keeps them).
    const QString name = QFileInfo(path_).fileName();
    const bool wasNewer = newer_;
    if (!isModified() && found.saved.isValid() && found.saved != diskTime_ && reloadFromDisk()) {
        if (newer_ && !wasNewer)
            sayNewer();
        else
            message(tr("%1 was saved by %2: showing the latest").arg(name, lockHolder_.isEmpty() ? tr("its editor") : lockHolder_), 4000);
    }
    if (newer_) return;  // (not this version's to edit, whoever holds its lock)
    // Let go, or taken by someone else?
    const bool free = found.lock.state != LockState::Theirs;
    const QString who = found.lock.state == LockState::Theirs ? QString::fromStdString(found.lock.owner.describe()) : QString();
    if (free != lockFree_ || who != lockHolder_) {
        lockFree_ = free;
        lockHolder_ = who;
        if (free) message(tr("%1 is free to edit: File › Edit Project").arg(name), 8000);
        emit lockStateChanged();
    }
}

void EditorState::newProject() { newProject(makeDefaultProject()); }

void EditorState::newProject(Project start) {
    if (saving()) finishSaving();
    leaveSaves();
    releaseLock();
    if (readOnly_ || !lockHolder_.isEmpty()) {
        readOnly_ = false;
        lockHolder_.clear();
        lockFree_ = false;
        newer_ = false;
        emit lockStateChanged();
    }
    if (gesture_) gesture_.reset();
    ++projectGeneration_;
    stopFootageScan();
    followed_ = false;
    maskObjects_.clear();
    paintEffect_ = 0;
    project_ = std::move(start);
    MediaPool::instance().clear();  // let the last project's files go
    history_.clear();
    savedRevision_ = history_.revision();
    path_.clear();
    realPath_.clear();
    selection_.clear();
    selectionSet_.clear();
    selectedTransition_ = 0;
    sourceMedia_ = 0;
    sourceIn_ = sourceOut_ = -1;
    targetVideo_ = targetAudio_ = 0;
    emit sequenceSwitched();
    emit selectionChanged();
    emit sourceChanged();
    emit projectChanged();
    emit historyChanged();
    emit fileStateChanged();
}

bool EditorState::recover(const QString& copy, const QString& originalPath, QString* error) {
    if (!open(copy, error, Access::ReadOnly)) return false;  // the recovery copy is never locked
    readOnly_ = newer_;  // (a newer Montage's copy: Save As keeps what this version knows of it)
    lockHolder_.clear();
    lockFree_ = false;
    path_ = originalPath;
    realPath_ = askRealPath(originalPath);
    if (newer_) {
        diskTime_ = QFileInfo(path_).lastModified();
    } else if (!path_.isEmpty()) {
        LockOwner holder;
        const LockResult r = acquireProjectLock(path_.toStdString(), &holder);
        holdsLock_ = r == LockResult::Acquired;
        if (r == LockResult::HeldByOther) {
            readOnly_ = true;  // someone else is editing the project meanwhile: Save As keeps what was recovered
            lockHolder_ = QString::fromStdString(holder.describe());
        }
        diskTime_ = QFileInfo(path_).lastModified();
    }
    savedRevision_ = ~uint64_t(0);  // never equal to a real revision: unsaved until saved
    emit fileStateChanged();
    emit lockStateChanged();
    return true;
}

}  // namespace montage
