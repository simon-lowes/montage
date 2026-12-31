// Montage — application state shared by every panel: the project, undo
// history, selection, playhead, source-monitor clip and track targeting.
#pragma once

#include <QDateTime>
#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/EditOps.h"
#include "core/History.h"
#include "media/Decoder.h"
#include "media/Psd.h"
#include "media/StereoAnalysis.h"
#include "core/Model.h"

class QFileSystemWatcher;
class QTimer;

namespace montage {

class ProjectWriter;
struct ProjectOrigin;

// What this version leaves out of a project a newer Montage saved, to end a message with: ": a, b and 3 more" ("." when it
// is not known what).
QString leftOutText(const ProjectOrigin& origin);
// The same of a project file, as a sentence for a dialog that goes on to use it ("" when it is not a newer Montage's).
QString newerProjectNote(const QString& file);

class EditorState : public QObject {
    Q_OBJECT
public:
    explicit EditorState(QObject* parent = nullptr);
    ~EditorState() override;

    // ---- Project access ---------------------------------------------------
    const Project& project() const { return project_; }
    const Sequence* sequence() const { return project_.active(); }
    // Mutable access for panels that call notifyChanged() themselves
    // (only inside an edit() callback or a gesture).
    Project& mutableProject() { return project_; }

    // Runs an undoable edit. `fn` mutates the project; return false to
    // abandon it (nothing is recorded). Edits sharing a non-empty mergeKey
    // within ~1.5 s collapse into one undo step (slider drags, typing).
    bool edit(const QString& label, const std::function<bool(Project&, Sequence&)>& fn,
              const QString& mergeKey = QString());
    // Edits with merge key `key` join one undo step however far apart they come (a script's run), until it is
    // cleared (""), the editor makes an edit of their own, or one is undone.
    void setUndoGroup(const QString& key) { undoGroup_ = key; }
    QString undoGroup() const { return undoGroup_; }
    // The merge key of the latest undo step's edits, while nothing else has been done since ("" otherwise).
    QString lastMergeKey() const { return lastMergeKey_; }
    // Changes the project without a new undo step, for results derived from the
    // latest edit (a segmentation that finished in the background): undoing
    // that edit takes them away with it.
    bool amend(const std::function<bool(Project&, Sequence&)>& fn);
    // Sets a fact about the media files (what an analysis found in them, not an edit) in the project and in every
    // state undo, redo or a gesture's start can bring back: `fn` is given each, and says whether it changed it. Saved
    // with the project (not in a read-only one, where it is kept for this session only). True when the project
    // itself changed.
    bool amendFacts(const std::function<bool(Project&)>& fn);
    // Convenience for EditOps that return a Result; reports errors to the status bar.
    bool apply(const QString& label, const std::function<edit::Result(Project&, Sequence&)>& fn);

    // Interactive gestures (drag to move / trim...). Every update re-applies
    // `fn` to the state captured at begin, so the result depends only on the
    // total drag distance. end(true) records one undo step if anything changed.
    // Pointers taken from project() or sequence() before an update don't outlive it.
    void beginGesture(const QString& label);
    void updateGesture(const std::function<void(Project&, Sequence&)>& fn);
    void endGesture(bool commit = true);
    bool inGesture() const { return gesture_.has_value(); }
    // Automation passes (MixerPanel): while the mixer records one, a move of an insert parameter on a track or bus it
    // writes (from the Inspector or a plugin's editor) is offered to it first. True if it took the move: the move then
    // plays, and is written into the parameter's keys when the pass ends, instead of changing the project now.
    struct ParameterMove {
        Id owner = 0, effect = 0;
        std::string param;
        double value = 0, before = 0;  // the new value, and the one shown before it
        double tolerance = 0.001;      // how far thinning may move the written keys
        bool toggle = false;           // a switch, a choice or a stepped parameter: its keys hold
        std::function<bool()> held;    // the control still held (a slider or a plugin's knob being dragged); may be empty
        bool whole = false;            // its values are whole numbers (an on/off or a choice index)
    };
    void setParameterCapture(std::function<bool(const ParameterMove&)> fn) { parameterCapture_ = std::move(fn); }
    bool captureParameter(const ParameterMove& move) const { return parameterCapture_ && parameterCapture_(move); }
    // The value a pass plays for an insert parameter it is writing (what its Inspector row and plugin editor show),
    // or none.
    using LiveParameter = std::function<std::optional<double>(Id owner, Id effect, const std::string& param)>;
    void setLiveParameter(LiveParameter fn) { liveParameter_ = std::move(fn); }
    std::optional<double> liveParameter(Id owner, Id effect, const std::string& param) const {
        return liveParameter_ ? liveParameter_(owner, effect, param) : std::nullopt;
    }
    // Momentary listening from a panel (the EQ display's Solo band, while it is held): laid over what the Program
    // monitor plays, the project untouched and no undo step made; empty: none. The window passes it on to playback.
    void setAudition(const std::function<void(Sequence&)>& fn) { emit auditionChanged(fn); }
    // What the Program monitor plays, analysed ten times a second while it plays (its spectrum, for the EQ display):
    // the window passes it on from playback.
    void noteHeardAnalysis(montage::AudioAnalysisPtr analysis) { emit heardAnalysis(analysis); }
    // Counts projects opened, reloaded or made new: what was taken from one project can tell it is gone.
    uint64_t projectGeneration() const { return projectGeneration_; }
    // The active sequence as it was when the current gesture began (or the
    // live one outside gestures): drag maths must be relative to this.
    const Sequence* gestureBase() const { return gesture_ ? ensureGestureBase() : sequence(); }

    void undo();
    void redo();
    bool canUndo() const { return history_.canUndo(); }
    const History& history() const { return history_; }
    bool canRedo() const { return history_.canRedo(); }
    QString undoText() const { return QString::fromStdString(history_.undoLabel()); }
    QString redoText() const { return QString::fromStdString(history_.redoLabel()); }

    // ---- Selection --------------------------------------------------------
    const std::vector<Id>& selectedClips() const { return selection_; }
    bool isSelected(Id clip) const;
    std::vector<const Clip*> selectedVideoClipsAt(FrameTime frame) const;
    void setSelection(std::vector<Id> clips, bool expandLinked = true);
    // The clip the selection was made from (the first given to setSelection, not a linked partner it brought along)
    // while it is still selected, else the first selected; 0 with none. What the keyboard and a screen reader are on.
    Id focusClip() const;
    void clearSelection();
    Id selectedTransition() const { return selectedTransition_; }
    void selectTransition(Id id);
    // An effect chain shown in the Inspector instead of a clip: an audio
    // track's inserts, a bus, or the master (the sequence's id); 0 = none.
    // Selecting clips or a transition clears it.
    Id inspectedChain() const { return inspectedChain_; }
    void inspectChain(Id owner);
    // The object being picked in an effect's object mask (0 the first), clamped to the objects it has. Which one is a
    // choice of what to work on, not a change to the project: it makes no undo step and works in a read-only project.
    int maskObject(const Effect& e) const;
    void setMaskObject(Id effect, int which);
    // The item picked in a shape layer's contents (the Inspector's Contents list; a path of it is edited on the
    // Program monitor with the mask tools), "" none. Not an edit either.
    std::string shapeItem(Id clip) const;
    void setShapeItem(Id clip, const std::string& item);
    // The Paint or Dust Spot Removal effect whose strokes or spots are being marked on the Program monitor (0: none). Also a
    // choice of what to work on, not an edit.
    Id paintEffect() const { return paintEffect_; }
    void setPaintEffect(Id effect);
    // The kind of pin a click on the monitor places on an armed Mesh Warp (core/Effects.h meshPinKind's).
    int meshPinKind() const { return meshPinKind_; }
    void setMeshPinKind(int kind) { meshPinKind_ = kind; }
    // The single clip shown in the inspector (first selected), or nullptr.
    const Clip* primaryClip() const;
    // The colour node picked in the Nodes panel (core/GradeGraph.h): its key in the graph of the clip shown in the
    // Inspector, or 0 (none picked: the Inspector shows every node). A choice of what to work on, not an edit.
    int selectedGradeNode() const;
    void selectGradeNode(int key);
    // The compositing node picked in the Composite panel (core/CompositeGraph.h), likewise: the Inspector then shows its
    // settings and effects.
    int selectedCompositeNode() const;
    void selectCompositeNode(int key);

    // ---- Playhead (stored in the active sequence) ------------------------
    FrameTime playhead() const;
    void setPlayhead(FrameTime t);  // clamped at 0; does not create undo steps
    void setInPoint(FrameTime t);   // -1 clears
    void setOutPoint(FrameTime t);

    // ---- Track targeting for source edits ---------------------------------
    int targetVideoTrack() const { return targetVideo_; }
    int targetAudioTrack() const { return targetAudio_; }
    void setTargetVideoTrack(int i);
    void setTargetAudioTrack(int i);
    bool snapping() const { return snapping_; }
    void setSnapping(bool on);

    // ---- Media ------------------------------------------------------------
    // Probes and adds files; returns ids of the new media. Errors are
    // appended to `errors`. Starts background audio decoding for waveforms.
    std::vector<Id> importFiles(const QStringList& paths, QStringList* errors = nullptr, const QString& bin = QString());
    // A numbered image sequence (media/ImageSequence.h) from any of its frames, played at `fps`; one undo step.
    // Importing two or more frames of a run in a render format (EXR, DPX, PNG, TIFF...) with importFiles makes one
    // too, unless Preferences turn it off ("import/imageSequences").
    Id importImageSequence(const QString& frame, Rational fps, QString* error = nullptr);
    // A Photoshop file brought in merged (one still), as a still per layer, or as a sequence of its layers
    // (media/Psd.h), in one undo step: the ids made, the sequence's media item last; none with `error`. importFiles
    // brings PSDs in the way the "import/psd" preference says (merged, layers or sequence; merged by default).
    std::vector<Id> importPsd(const QString& path, PsdImport mode, QString* error = nullptr);
    // A layered SVG or PDF as a sequence of its layers, its text as titles (media/VectorLayers.h); one undo step.
    std::vector<Id> importVectorLayers(const QString& path, QString* error = nullptr);
    // Watch folders (for cards being offloaded or renders landing): media files that
    // arrive in them (subfolders too) are imported into a bin named for the folder once they have settled (not written
    // to for a second); what is there when a folder is added comes in too. Saved with the project; each change one undo
    // step, each import one too.
    bool addWatchFolder(const QString& folder);
    bool removeWatchFolder(const QString& folder);
    std::vector<Id> scanWatchFolders();  // imports what has arrived and settled; the ids
    // VFX returns (render/VfxShots.h): the open sequence's returns folder (and the folders in it) watched, and looked
    // through a moment after anything changes there; each scan that finds something new, or more frames of a
    // version, is one undo step. The versions it brought in ("<shot> v<n>"); `problems`: what is wrong with them.
    std::vector<std::string> scanVfxReturnsNow(std::vector<std::string>* problems = nullptr);
    QStringList vfxWatchedFolders() const;
    bool removeMedia(Id id, QString* error = nullptr);

    // The media item loaded in the source monitor and its marks
    // (frames at the active sequence's rate; -1 = unset).
    Id sourceMedia() const { return sourceMedia_; }
    // A subclip opens its media with In and Out around its range.
    void setSourceMedia(Id id);
    FrameTime sourceIn() const { return sourceIn_; }
    // Sequences inserted and overwritten as their own clips: a sequence edited from the Source monitor
    // or dropped on the timeline comes in as its own clips (edit::placeSequenceClips) rather than one nested clip.
    bool sequencesAsClips() const { return sequencesAsClips_; }
    void setSequencesAsClips(bool on);
    FrameTime sourceOut() const { return sourceOut_; }
    // (Whenever the active sequence's rate becomes another, by an edit, its undoing or another sequence shown, the marks
    // follow: they stay on the same pictures.)
    void setSourceIn(FrameTime t);
    void setSourceOut(FrameTime t);
    // What is said when an empty sequence took its first clip's settings; `space` is the colour space it took ("" none).
    static QString matchedText(const QString& clip, const std::string& space);
    // Three-point edits from the source monitor into the timeline at the
    // playhead (or the sequence In point), on the targeted tracks.
    bool insertFromSource(bool overwriteMode);
    // Source edits beyond insert and overwrite: the Source monitor's In to
    // Out appended at the end of the sequence, placed on top (the first free tracks above the targets at the
    // playhead), in place of the clip under the playhead with the difference rippled (Ripple Overwrite), or inserted
    // at the edit nearest the playhead (Smart Insert). Each one undo step.
    enum class SourceEdit { Insert, Overwrite, Append, PlaceOnTop, RippleOverwrite, SmartInsert };
    bool sourceEdit(SourceEdit mode);
    // Video Only and Audio Only: source edits (and sequences edited as their clips) bring only the picture
    // or only the sound. Both on is the usual; setting one alone turns the other off.
    bool sourceVideo() const { return sourceVideo_; }
    bool sourceAudio() const { return sourceAudio_; }
    void setSourceKinds(bool video, bool audio);
    // Saves a range of a media item (frames of the active sequence, Out
    // inclusive) as a subclip in the bin; returns its id, or 0.
    Id makeSubclip(Id media, FrameTime in, FrameTime out, const QString& name = QString());
    // A stretch of a sound library file ([first, first + count) samples at `rate`) on audio track `track` (-1: the
    // target) from frame `at`, to the sample (edit::placeSoundRange). The file comes into the "Sound Effects" bin
    // first (once); with the "soundLibrary/copyToProject" preference and a saved project, a copy of it in the "Sound
    // Effects" folder beside the project does. Returns the clips made (none on failure, with `error`).
    std::vector<Id> placeSound(const QString& path, int64_t first, int64_t count, int rate, FrameTime at, int track = -1,
                               bool insertMode = false, QString* error = nullptr);

    // ---- Sequences ----------------------------------------------------------
    void setActiveSequence(Id id);
    // A project as remote grading brings it from the colourist (render/RemoteGrade.h): in place of this one, not an
    // edit here (no undo step, and the undo history cleared: undoing would take the project from under the colourist).
    // The first one also lets go of this project's file (and its lock): saving asks where; it is another project from
    // then on (projectGeneration changes), an untitled one too.
    void followProject(Project p);
    Id newSequence(const QString& name, int w, int h, Rational fps);

    // ---- File -----------------------------------------------------------------
    QString filePath() const { return path_; }
    // Whether it has changes the file does not hold: also while a save of them is being written, until it has been.
    bool isModified() const { return history_.revision() != savedRevision_; }
    // Saving to the project's own path needs it not to be read-only (and the lock still to be this editor's); saving
    // to another path (Save As) takes that file's lock, so the copy is this editor's to edit. save() returns once the
    // file is written (and its version kept).
    bool save(const QString& path, QString* error = nullptr);
    // The same written on another thread (app/ProjectWriter.h) from the project as it is now, while editing goes on:
    // changes made meanwhile stay unsaved. The path, the modified mark and the read-only state change once the file
    // is written, and only if it was; then `told` is given whether it was, and why not (once for several saves of a
    // path asked for in a row: the last's). False, with `error`, when it is refused at once (nothing is told).
    using SaveTold = std::function<void(bool saved, const QString& error)>;
    bool startSave(const QString& path, SaveTold told = {}, QString* error = nullptr);
    // Whether a save is being written, and the file the last one asked for goes to (the project's own when none is).
    bool saving() const { return !saves_.empty(); }
    QString savingTo() const;
    // Whether any file is still to be written, also one a later save has taken the place of, or a drive may have stopped
    // answering (a version kept, or a lock renewed, is held up).
    bool filesPending() const;
    // Whether this folder may be on a drive that has stopped answering, as what is held up shows: not to be looked into here.
    bool heldUpIn(const QString& folder) const;
    // Where a file is, links followed: this project's, or one still being written, as it was found when it was named (its
    // drive is not asked again); any other is looked up now.
    QString realPath(const QString& path) const;
    // Whether what is being written is the project as it is now (nothing changed since the last save was asked for).
    bool savingAsItIs() const;
    // How long ago the last save still being written was asked for, in milliseconds (0 when none is).
    qint64 savingFor() const;
    // Waits for the saves being written (and versions) and tells what became of them. Opening or making another project
    // does by itself. False when the wait was given up (waitForWriter): they are written still, whenever that is.
    bool finishSaving();
    // Before Montage closes: waits once for each writer of a save that a later one, or another project, has taken the place
    // of. One whose wait is given up is not written, unless it still is while Montage closes.
    void finishBehind();
    // Waits for the writer: the window's, which says so, and once it is held up lets the wait be given up (false). It may
    // run events. Unset, it is waited for as long as it takes.
    std::function<bool(ProjectWriter&)> waitForWriter;
    // The file whose save that is waiting for ("" when it is for a version kept).
    QString waitedFor() const { return !waitedFor_.isEmpty() || saves_.empty() ? waitedFor_ : savingTo(); }
    // "reel.montage is still being saved": why what waited was not done, after that. (`path`: "" for the file being saved.)
    QString stillSaving(const QString& path = QString()) const;
    // Writes this project's files, one at a time (app/Recovery.h writes its versions through it too). Another one from
    // when a save is asked for, or another project taken up, while this one is held up by another file (its drive does not
    // answer): ask each time.
    const std::shared_ptr<ProjectWriter>& writer() const { return writer_; }
    // Shared projects (core/ProjectLock.h): Auto takes the project's lock, or opens it read-only when someone else is
    // editing it; Edit refuses then (a stale lock is taken over either way); ReadOnly opens it without the lock.
    enum class Access { Auto, Edit, ReadOnly };
    bool open(const QString& path, QString* error = nullptr, Access access = Access::Auto);
    void newProject();
    // A new, unsaved project that starts as `start` (a template's: core/ProjectTemplates.h), with no undo history.
    void newProject(Project start);
    // A project opened read-only: nothing can change it (edits are refused with a message saying who is editing it),
    // it reloads by itself when its editor saves, and once they let it go it can be taken to edit.
    bool readOnly() const { return readOnly_; }
    QString lockHolder() const { return lockHolder_; }  // who is editing a read-only project ("" once it is free)
    // Opened read-only because a newer version of Montage saved it (core/ProjectCompat.h), and what this version would
    // lose of it ("clips › depthLayers"), until Save As makes a copy of this version's own.
    bool fromNewerMontage() const { return newer_; }
    QStringList newerLosses() const { return newerLosses_; }
    // Asked before anything of the project is exported (ExportPath.h): false, and it is not. The window's question about
    // such a project; unset, exports go on.
    std::function<bool()> askBeforeExport;
    bool holdsLock() const { return holdsLock_; }
    bool canTakeEdit() const;
    // Takes the lock of a read-only project whose editor has let it go, reloading it from disk first. Changes made
    // here before it became read-only (taken over while this machine slept) are not thrown away unless asked.
    bool takeEdit(QString* error = nullptr, bool discardChanges = false);
    // Renews this editor's lock (every half minute); for a read-only project, reloads it when it was saved (unless
    // it holds changes of this editor's not yet saved) and notices when its lock is let go. Runs every few seconds, and
    // looks on another thread, as the project's drive may have stopped answering. (`now`, for tests: not on the half
    // minute, and what it finds is waited for.)
    void checkSharedState(bool now = false);
    void setLockRenewal(int seconds) { renewSeconds_ = seconds; }  // (for tests: the half minute)
    // Opens a recovered copy as if it were `originalPath` (empty = untitled),
    // marked modified so the user decides whether to save it.
    bool recover(const QString& copy, const QString& originalPath, QString* error = nullptr);

    // Emits projectChanged() after a direct mutation of mutableProject().
    void notifyChanged() { emit projectChanged(); }
    void message(const QString& text, int timeoutMs = 4000) { emit statusMessage(text, timeoutMs); }
    // Decodes the media's audio (and its waveform peaks) in the background; mediaReady follows.
    void startAudioDecode(const MediaItem& m);
    // Reads and checks the Content Credentials in the media's file (media/ContentCredentials.h) in the background,
    // setting its "c2pa" metadata to what they say ("" when it has none); projectChanged follows a change.
    void startCredentialRead(const MediaItem& m);
    // The same for the channels clips have chosen (Clip::channels), each once.
    void startClipAudioDecodes();
    // Whether the media's file is missing (media/Relink.h), each file checked at most every two seconds, since
    // painting asks often. Nested sequences and generators are never offline.
    bool isMediaOffline(Id media) const;
    void recheckOffline() { offlineChecked_.clear(); }  // after files moved or were relinked
    // Media files changed on disk (a still re-saved, a graphic re-rendered) are reloaded by themselves:
    // their cached frames, thumbnails and sound are dropped and their details re-read.
    void reloadChangedMedia(const QStringList& paths);
    // Growing media: a file that is still
    // being written (a recorder, a capture card, a render still going) is followed while it grows: its length,
    // pictures and sound are read again every growingRefreshMs (0: only once it stops), off the window's thread and
    // without waiting for it to go quiet, and it is reloaded in full (thumbnails too) once it has stopped growing. A
    // file counts as growing once written for over two seconds without a pause of a second and a half. What is read
    // is a fact about the file, not an edit: undo keeps it, and the project is marked changed.
    bool isMediaGrowing(Id media) const;
    QStringList growingFiles() const;  // the files followed as growing now
    // (the setting "media/growingRefreshMs" as it is now: set here, in the Preferences window, or by a facility's lock)
    int growingRefreshMs() const;
    void setGrowingRefreshMs(int ms);
    // Lengths read again now: of the growing files, or with none seen growing, of every media file (one written on a
    // network share from another computer is not noticed by itself). Done when growingRefreshed is emitted.
    void refreshGrowingMedia();
    // A media file written to (the watcher's notice; public for tests) and the growing files looked at (every second
    // while any file is being written), by the clock (setClock for tests; milliseconds).
    void noteMediaFileWritten(const QString& path);
    void checkGrowingMedia();
    // A recording's length as its recorder knows it (the frames written, ahead of what reading the file would find):
    // the media made at least that long, so a range marked live (MonitorPanel's live feed) can be cut in at once.
    // A fact about the file, as the growing files' lengths are; false when it changed nothing.
    bool noteRecordedLength(Id media, double seconds);
    void setClock(std::function<qint64()> clock);  // (empty: the real clock again)

signals:
    void projectChanged();            // anything in the project changed
    void selectionChanged();
    void maskObjectChanged();         // a different object chosen in an object mask
    void paintEffectChanged();        // painting on the monitor started, stopped or moved to another effect
    void gradeNodeSelected();         // a different colour node picked
    void compositeNodeSelected();     // a different compositing node picked
    void playheadChanged(montage::FrameTime t);
    void sequenceSwitched();          // a different sequence became active / project replaced
    void historyChanged();
    // An edit made, undone or redone: its name ("Insert", "Undo Insert", "Redo Insert"), to announce.
    void edited(const QString& what);
    // An Auto Duck kept up to date could not follow an edit: sound under it has not been heard yet (it is listened
    // to in the background, then the duck is made again).
    void ducksUnheard();
    void sourceChanged();             // source monitor media or marks changed
    void sequencesAsClipsChanged(bool on);
    void sourceKindsChanged();
    void mediaReady(const QString& path);  // audio peaks / thumbnails available
    void mediaFileChanged(montage::Id media);  // its file changed on disk and was reloaded
    void growingRefreshed(bool changed);       // lengths read again (refreshGrowingMedia, or a growing file's turn)
    void statusMessage(const QString& text, int timeoutMs);
    void fileStateChanged();          // path or modified flag changed
    // A save asked for: the project as it will be saved (nothing changes that any more), and ready once it is written, or
    // could not be.
    void savingBegun(const std::shared_ptr<const montage::Project>& project, const std::shared_future<void>& written);
    // Its file written: the project as it was saved (changed since, perhaps), and when that save was asked for.
    void projectSaved(const std::shared_ptr<const montage::Project>& project, const QDateTime& asked);
    void lockStateChanged();          // read-only, who holds the lock, or whether it is free changed
    void auditionChanged(const std::function<void(montage::Sequence&)>& apply);  // (setAudition)
    void heardAnalysis(montage::AudioAnalysisPtr analysis);                      // (noteHeardAnalysis)

private:
    std::function<bool(const ParameterMove&)> parameterCapture_;
    LiveParameter liveParameter_;
    uint64_t projectGeneration_ = 0;
    bool followed_ = false;  // the project is one remote grading brought (followProject), not opened or made here
    void pruneSelection();
    // Auto Ducks kept up to date are made again where the edit changed the dialogue under them (media/AutoDuck.h), so
    // that they are part of the edit's own undo step. `say`: tell of keyframes moved by hand that were kept.
    void followDucks(const std::function<const Sequence*(Id)>& before, bool say);
    // The script's lines looked for again in the takes whose transcripts the edit changed (core/ScriptCut.h
    // findScriptTakesIn), as part of the edit's own undo step.
    void followScript(const ProjectState& before);
    bool refuseReadOnly();     // true, with a message, when the project cannot be changed
    void releaseLock();        // lets go of the current project's lock, if held
    bool reloadFromDisk();     // a read-only project, read again (keeping what is shown)
    bool readOrigin(const QString& path);  // sets newer_ and newerLosses_ from the file; returns newer_
    void sayNewer();
    // A save being written, or waiting to be.
    struct Save;
    std::shared_ptr<Save> beginSave(const QString& path, SaveTold told, QString* error);
    void settleSave(const std::shared_ptr<Save>& save, const SaveTold& told);  // (what became of it, on this thread)
    bool finishWriter(const std::shared_ptr<ProjectWriter>& writer, const QString& file = QString());  // (file: waitedFor)
    // The writer a save of this file goes to made the current one.
    void chooseWriter(const QString& realPath);
    // The last asked for of the saves of this file not yet settled (null when there is none).
    std::shared_ptr<Save> pendingSave(const QString& realPath) const;
    void leaveSaves();       // another project is taken up: what is held up of this one is no longer waited for
    void setWriterAside(std::shared_ptr<ProjectWriter> next);
    // The locks held renewed, and a read-only project's file and lock looked at, on threads of their own.
    void renewLocks(bool now);
    void lookAtShared(bool now);
    struct SharedFile;
    void followShared(const SharedFile& found);
    void lockLost(const QString& holder);
    void letGoOf(const QString& file);  // of its lock, there too: not waited for once it is held up
    ProjectWriter& beatOf(const QString& file);
    std::shared_ptr<ProjectWriter> writer_;
    struct Aside {
        std::shared_ptr<ProjectWriter> writer;
        QString folder;  // of the project whose files it writes
    };
    std::vector<Aside> aside_;  // those held up before it
    std::vector<std::shared_ptr<Save>> saves_;   // in the order asked for
    std::vector<std::shared_ptr<Save>> behind_;  // held up, and a later one has been written or the project left
    std::map<QString, std::shared_ptr<ProjectWriter>> beats_;  // what reads and writes the locks, by project file
    bool asking_ = false;    // (in waitForWriter)
    QString waitedFor_;
    int renewSeconds_ = 30;
    bool closing_ = false;  // (being destroyed)
    bool readOnly_ = false;
    bool newer_ = false;
    QStringList newerLosses_;
    bool holdsLock_ = false;
    bool lockFree_ = false;     // a read-only project's lock has been let go
    QString lockHolder_;
    QDateTime diskTime_;        // the project file's time when last read or written
    QDateTime lastRefresh_;     // when the lock was last renewed
    QTimer* lockTimer_ = nullptr;
    void watchMediaFiles();  // keeps the watcher on the project's media files
    QFileSystemWatcher* watcher_ = nullptr;
    QFileSystemWatcher* folderWatcher_ = nullptr;  // the watch folders
    QTimer* folderTimer_ = nullptr;                 // a scan once things settle
    std::set<std::string> watchSkipped_;            // arrived but could not be imported: not tried again
    void watchFoldersChanged();
    QFileSystemWatcher* vfxWatcher_ = nullptr;  // the VFX returns
    QTimer* vfxTimer_ = nullptr;
    QString vfxRoot_;
    void watchVfxReturns(bool again = false);  // (again: its folders looked for anew, new ones having come)
    QTimer* reloadTimer_ = nullptr;
    QStringList changedFiles_;
    // Files being written (growing media): when writing began and was last seen, and whether it counts as growing.
    struct Growth {
        qint64 first = 0, last = 0, refreshed = 0;
        bool growing = false;
    };
    std::map<QString, Growth> growth_;
    QTimer* growthTimer_ = nullptr;
    int growingRefreshMs_ = 15000;
    std::function<qint64()> clock_;
    // Reads their media's length and streams again on a worker (paths already being read are skipped), then applies
    // what changed (no reload) and emits growingRefreshed.
    void refreshLengths(const QStringList& paths);
    // The media of a project saved before Montage read footage as it does now, marked to be read as they were and not
    // looked at since (Project::footageToLookAt; those whose files are away wait until they are back): their files are
    // read on a worker, those it makes no difference to lose the mark, and the rest are named.
    void lookAtOldFootage();
    std::shared_ptr<std::atomic<bool>> footageScan_;  // set to stop that
    void stopFootageScan();
    struct OldFootage {
        Id id = 0;
        std::string path;
        bool turned = false, joined = false;  // how it is marked
        bool unread = false;                  // whether it could not be asked how its picture is to be shown
        SoundPlacing found = SoundPlacing::Unknown;
    };
    void footageScanned(const std::vector<OldFootage>& found, bool sound);  // what of their pictures, then of their sound
    std::map<std::string, int> credentialReads_;  // per media path, credential reads begun (only the latest is applied)
    std::set<QString> probing_;
    std::map<QString, int> reloads_;  // per file, how often reloaded (a read begun before a reload is not applied)
    // Sets what probing `path` gave on its media, in the project and every state undo, redo or a gesture's start can
    // bring back, marking the project changed; whether the project changed.
    bool applyProbedFacts(const std::string& path, const MediaItem& fresh, const HeaderFacts& header);
    mutable std::map<std::string, std::pair<bool, qint64>> offlineChecked_;  // path -> offline, when checked (ms)
    std::set<std::pair<std::string, int>> clipAudioRequested_;  // audio keys and rates already decoding

    Project project_;
    History history_;
    uint64_t savedRevision_ = 0;
    QString path_;
    QString realPath_;  // where that is, links followed (found when it was named, not by asking its drive again)
    std::vector<Id> selection_;
    std::unordered_set<Id> selectionSet_;
    void syncSelectionSet();
    Id primary_ = 0;
    Id selectedTransition_ = 0;
    Id inspectedChain_ = 0;
    std::map<Id, int> maskObjects_;  // effect -> object being picked
    std::map<Id, std::string> shapeItems_;  // shape layer clip -> item picked
    Id paintEffect_ = 0;
    int meshPinKind_ = 0;
    Id gradeNodeClip_ = 0;           // the clip whose colour node is picked, and the node
    int gradeNodeKey_ = 0;
    Id compositeNodeClip_ = 0;       // likewise the compositing node
    int compositeNodeKey_ = 0;
    int targetVideo_ = 0;
    int targetAudio_ = 0;
    bool snapping_ = true;
    Id sourceMedia_ = 0;
    bool sequencesAsClips_ = false;
    bool sourceVideo_ = true, sourceAudio_ = true;
    FrameTime sourceIn_ = -1;
    FrameTime sourceOut_ = -1;
    // The marks as they were set, and the rate they were counted at then: those above are worked out from these.
    FrameTime markedIn_ = -1, markedOut_ = -1;
    double markedFps_ = 0;
    void sourceMarked();       // the marks were set, at the active sequence's rate
    void followSourceRate();   // that rate may have changed
    QString lastMergeKey_, undoGroup_;
    QDateTime lastMergeTime_;

    struct Gesture {
        QString label;
        ProjectState origin;
        Id sequenceId = 0;
        mutable std::optional<Sequence> base;  // made only when a drag asks for gestureBase() or Auto Duck
        bool changed = false;
    };
    const Sequence* ensureGestureBase() const;
    std::optional<Gesture> gesture_;
};

// What the timecode readouts show: timecode, or feet and frames (core/FilmCount.h; in the sequence's film gauge, 35 mm
// 4-perf where it has none) with 0+00 at the timeline's first frame or at its first picture (the earliest video clip,
// so a leader before it counts back from zero). Kept in the app's settings.
enum class Counter { Timecode, Feet, FeetFromPicture };
Counter counterDisplay();
void setCounterDisplay(Counter c);
// A frame of sequence `s` as the readouts show it.
QString timecodeString(const Sequence* s, FrameTime t);
// A length of time (feet and frames from zero whichever the counter).
QString durationString(const Sequence* s, FrameTime d);
// What a readout shows (feet and frames while the counter shows them; else timecode, frames or seconds as
// parseTimecode reads them), as a frame of the sequence, or a length where `duration`.
bool parseCounterString(const Sequence* s, const QString& text, FrameTime& t, bool duration = false);

}  // namespace montage
