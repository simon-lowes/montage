// Montage — the timeline: tracks, clips, transitions and the editing tools.
#pragma once

#include <QAbstractScrollArea>
#include <map>
#include <QElapsedTimer>
#include <QMenu>
#include <QList>
#include <optional>
#include <QRegion>
#include <set>
#include <vector>

#include "core/EditOps.h"
#include "core/Model.h"
#include "core/TakeLanes.h"

class QAction;
class QMimeData;

namespace montage {

class EditorState;
class PitchCurves;
struct LiveTake;

class TimelineWidget : public QAbstractScrollArea {
    Q_OBJECT
public:
    enum class Tool { Select, Razor, Ripple, Roll, Slip, Slide, Hand };
    Q_ENUM(Tool)

    explicit TimelineWidget(EditorState* state, QWidget* parent = nullptr);

    EditorState* state() const { return state_; }
    Tool tool() const { return tool_; }
    // A take being recorded (LiveTake.h), as it is drawn: where it lies on audio track `audioTrack` (empty when that
    // track is not shown), and its lowest and highest sample over the timeline frame `frame` on the take's `track`th
    // track.
    QRect liveTakeRectOn(const LiveTake& take, int audioTrack) const;
    std::pair<float, float> liveTakeLevelAt(const LiveTake& take, size_t track, double frame) const;
    void setTool(Tool t);

    void zoomIn();
    void zoomOut();
    void zoomToFit();
    // The zoom (pixels a frame), and the sequence time at a viewport x (in fractions of a frame).
    double pixelsPerFrame() const { return ppf_; }
    double frameAtViewportX(int x) const { return frameAtX(x); }
    // Keeps the playhead in view during playback (page-style scrolling).
    void followPlayhead(FrameTime t);

    // Actions shown in the clip context menu (owned by the main window).
    void setClipContextActions(const QList<QAction*>& actions) { clipActions_ = actions; }
    void setEmptyContextActions(const QList<QAction*>& actions) { emptyActions_ = actions; }
    // Where the last context menu was opened (for "Close Gap", "Paste" ...).
    FrameTime contextFrame() const { return contextFrame_; }
    std::optional<TrackRef> contextTrack() const { return contextTrack_; }

    QSize sizeHint() const override { return {900, 320}; }

    // Bakes an audio clip's effects into a new audio file and points the clip at it (undoable).
    // To ProRes 4444, or with `apv` to APV 4:4:4:4 12-bit (where FFmpeg has its encoder).
    bool renderAndReplace(montage::Id clip, QString* error = nullptr, bool apv = false);

    // Lines over clips for their volume (audio clips) and opacity (video clips),
    // with their keyframes: drag the line to change it, Ctrl/Cmd-click it to add
    // a keyframe, drag keyframes, Alt-click one to delete it.
    void setShowVolumeLines(bool on);
    bool showVolumeLines() const { return showVolume_; }
    // Audio rows show their track's volume automation (core/Automation.h) across the row instead of clip lines:
    // drag a key or the line, Ctrl/Cmd-click to add a key, Alt-click a key to delete it.
    // Trim mode's selected edit, drawn as brackets on the sides being trimmed (side 0 both, 1 outgoing, 2 incoming).
    void setTrimEdit(Id outgoing, Id incoming, int side);
    void clearTrimEdit();
    bool trimEditShown() const { return trimSide_ >= 0; }
    // Each clip's duration in its name strip.
    void setShowClipDurations(bool on);
    bool showClipDurations() const { return showDurations_; }
    // Resolve 21.1's independent waveform scaling: each audio clip's waveform drawn to the full height of the clip
    // from its own loudest point, so quiet sound is readable (the clip's level no longer scales it).
    void setNormalizeWaveforms(bool on);
    bool normalizeWaveforms() const { return normalizeWaves_; }
    // The factor a clip's samples are drawn at: its gain, or with normalising 1 / its peak (0 until peaks are read).
    double waveformScale(const Clip& c) const;
    // Pitch curves over audio clips with elastic audio or pitch edits, and selected ones (audio/ElasticAudio.h): the
    // pitch as heard before the edits, and as the edits make it.
    void setShowPitchCurves(bool on);
    bool showPitchCurves() const { return showPitch_; }
    PitchCurves* pitchCurves() const { return pitch_; }
    // Elastic audio on the timeline: where a group second of the clip's sound is drawn, and the reverse (x in
    // viewport pixels).
    double elasticSecondsAtX(const Clip& c, double x) const;
    double xForElasticSeconds(const Clip& c, double u) const;
    // Duplicate frame markers: a coloured stripe under video frames that another clip also shows.
    void setShowDuplicateFrames(bool on);
    bool showDuplicateFrames() const { return showDuplicates_; }
    const std::vector<edit::DuplicateSpan>& duplicateSpans(Id clip) const;  // as drawn
    // Track folders: where a folder's header is drawn (empty when not shown), and opening or closing it as its
    // arrow does.
    QRect folderHeaderRect(TrackKind kind, const QString& folder) const;
    void toggleFolder(TrackKind kind, const QString& folder);
    // Gaps: a click on the empty stretch between two clips selects it, and Delete closes
    // it, rippling what follows. The selected gap's track and frames [from, to), if any.
    struct Gap {
        TrackRef track;
        FrameTime from = 0, to = 0;
    };
    const std::optional<Gap>& selectedGap() const { return gap_; }
    bool selectGapAt(TrackRef track, FrameTime frame);  // false if there is no gap there
    void clearGap();
    // Whether a track's row is shown (not inside a collapsed folder).
    bool trackShown(TrackRef ref) const;
    // Pinned tracks: drawn, in their usual order, in a band under the ruler that stays put
    // while the other tracks scroll under it; saved with the sequence (Track::pinned). One undo step.
    void setTrackPinned(TrackRef ref, bool pinned);
    int pinnedHeight() const;  // the band's height (0 when nothing is pinned)
    QRect pinnedBand() const;  // where it is, in viewport pixels (empty when nothing is pinned)
    // Where a clip is drawn, in viewport pixels (empty when its row is not shown).
    QRect clipBounds(Id clip) const {
        QRect r;
        return clipRect(clip, r) ? r : QRect();
    }
    // The tracks whose rows are shown, top to bottom, and where frames [from, to) of one are drawn, in viewport pixels
    // (empty when its row is not shown): what its accessible table (app/Accessibility.h) reads.
    std::vector<TrackRef> shownTracks() const;
    QRect spanBounds(TrackRef track, FrameTime from, FrameTime to) const;
    // Where a take lane (or an audition take's lane: `lane` 0 and its clip and take) is drawn from frame `from` to
    // `to`, in viewport pixels (empty when its track's lanes are not shown).
    QRect takeLaneBounds(TrackRef track, Id lane, FrameTime from, FrameTime to, Id clip = 0, int take = -1) const;
    // Whether a through edit follows this clip (edit::throughEdits), as marked on the timeline.
    bool isThroughEdit(Id clip) const;
    // How many frames a linked clip is out of sync with its picture (edit::syncOffset), as its red badge shows; 0 in sync.
    double syncOffsetOf(Id clip) const;
    void setShowTrackAutomation(bool on);
    bool showTrackAutomation() const { return showTrackAuto_; }
    // Where audio track `index`'s automation line is at frame f, in viewport pixels (testing aid); (-1, -1) if hidden.
    QPoint trackLanePoint(int index, FrameTime f) const;
    void setShowOpacityLines(bool on);
    bool showOpacityLines() const { return showOpacity_; }
    // The render bar under the ruler: the frame ranges ([first, end)) whose
    // rendered previews are cached show green.
    void setRenderedRanges(std::vector<std::pair<FrameTime, FrameTime>> ranges);
    const std::vector<std::pair<FrameTime, FrameTime>>& renderedRanges() const { return rendered_; }
    // The intelligibility lane in the ruler: how well the dialogue can be followed over each stretch ([first, end),
    // status 0 green, 1 amber, 2 red), faded when the sequence has changed since it was measured.
    struct IntelligibilitySpan {
        FrameTime first = 0, end = 0;
        int status = 0;
        bool operator==(const IntelligibilitySpan&) const = default;
    };
    void setIntelligibilityLane(std::vector<IntelligibilitySpan> spans, bool stale);
    const std::vector<IntelligibilitySpan>& intelligibilityLane() const { return intelligibility_; }
    // The loudness lane above it, the same way: where a loudness report found the sound within its limits (0), its
    // short-term loudness over the target (1) or its true peak over the ceiling (2).
    void setLoudnessLane(std::vector<IntelligibilitySpan> spans, bool stale);
    const std::vector<IntelligibilitySpan>& loudnessLane() const { return loudnessLane_; }
    // The encode quality lane above them (Quality Check's Compare Encode): within the limits (0), the worst frames (1),
    // past a limit (2).
    void setQualityLane(std::vector<IntelligibilitySpan> spans, bool stale);
    const std::vector<IntelligibilitySpan>& qualityLane() const { return qualityLane_; }
    // Where a clip's line is drawn (widget coordinates), for tests; empty if it is not shown.
    QRect lineBand(montage::Id clip) const;
    // Where a caption is drawn on its lane (widget coordinates), for tests; empty if there is no such caption.
    QRect captionRect(montage::Id track, int index) const;
    int lineY(montage::Id clip, montage::FrameTime local) const;

signals:
    void toolChanged(montage::TimelineWidget::Tool tool);
    void clipActivated(montage::Id clip);  // double-click
    void captionActivated(montage::Id track, int index);  // double-click on a caption
    // While an edit is trimmed, rolled, slipped or slid: the frames either side of it
    // (timeline frames, -1 for none) and their labels, for a two-up view; then the end.
    void trimViewChanged(montage::FrameTime left, montage::FrameTime right, const QString& leftLabel, const QString& rightLabel);
    void trimViewEnded();
    // The header menu's Group › Track Groups... (MainWindow opens the dialog).
    void trackGroupsRequested();

protected:
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void scrollContentsBy(int dx, int dy) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    // Pinching on a trackpad or touch screen zooms about the fingers (the time under them stays), a pan or swipe
    // scrolls, and a smart zoom (double tap) fits the sequence.
    bool viewportEvent(QEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragMoveEvent(QDragMoveEvent* e) override;
    void dragLeaveEvent(QDragLeaveEvent* e) override;
    void dropEvent(QDropEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    void emitTrimView();
    struct Row {
        TrackRef ref;
        int y = 0;
        int h = 0;
        bool pinned = false;  // in the pinned band
    };
    // A track folder's header row (its tracks' rows follow unless it is collapsed).
    struct FolderRow {
        TrackKind kind = TrackKind::Audio;
        std::string name;
        int y = 0, h = 0;
        bool collapsed = false;
        std::vector<int> tracks;  // by index, in display order
    };
    // Lays out the track and folder rows top to bottom; where the video/audio divider and the last row end.
    void layoutRows(std::vector<Row>* rows, std::vector<FolderRow>* folders, int* divider, int* bottom) const;
    std::vector<FolderRow> folderRows() const;
    std::optional<FolderRow> folderRowAt(int y) const;
    void paintFolderRow(QPainter& p, const FolderRow& f, bool header);
    void folderMenu(QMenu& menu, TrackKind kind, const std::string& folder);
    enum class HitKind { None, Ruler, Header, Body, ClipBody, ClipIn, ClipOut, Transition, TransitionEdge, CaptionLane, Caption, CaptionIn, CaptionOut };
    enum class HeaderButton { None, Target, Visible, Lock, Mute, Solo, Name, Folder };
    struct Hit {
        HitKind kind = HitKind::None;
        std::optional<TrackRef> track;
        Id clip = 0;
        Id transition = 0;
        bool rightEdge = false;  // TransitionEdge: the transition's end rather than its start
        HeaderButton button = HeaderButton::None;
        FrameTime frame = 0;
        Id captionTrack = 0;
        int caption = -1;
        std::string folder;  // a track folder's header (with folderKind)
        TrackKind folderKind = TrackKind::Audio;
    };
    enum class DragKind { None, Scrub, Move, Trim, Roll, Slip, Slide, Rubber, Pan, CaptionMove, CaptionIn, CaptionOut, Line, LineKey, TrackLine, TrackKey, TransitionEdge, TakeComp, WarpMarker };
    struct DragState {
        DragKind kind = DragKind::None;
        QPoint pressPos;
        FrameTime pressFrame = 0;
        FrameTime origEdge = 0;  // trimmed edge position at press time
        std::optional<TrackRef> pressTrack;
        Id clip = 0;
        Id neighbor = 0;
        std::vector<Id> ids;
        edit::Edge edge = edit::Edge::In;
        bool started = false;
        bool insertMode = false;
        bool unlinked = false;
        int hOffsetAtPress = 0;
        int vOffsetAtPress = 0;
        QRect band;
        QString label;  // live readout (e.g. "+00:00:00:12")
        Id captionTrack = 0;
        int caption = -1;
        FrameTime key = -1;     // the keyframe dragged (clip-local frame)
        double lineAtPress = 0;  // the line's value under the press
        int track = -1;          // the audio track whose automation is dragged
        Id transition = 0;       // TransitionEdge: the transition resized (edge: In its start, Out its end)
        FrameTime compTo = 0;    // TakeComp: where the sweep across a take lane has reached
        FrameTime compFrom = 0, compEnd = 0;  // and the lane's span
        double warpFrom = 0;     // WarpMarker: where the marker played at the press (group seconds)
    };
    // A take lane under an audio track (core/TakeLanes.h), shown while the track's lanes are.
    struct TakeLaneRow {
        TrackRef ref;
        LaneView view;
        int y = 0;
        bool pinned = false;
    };
    std::vector<TakeLaneRow> takeLaneRows() const;
    std::optional<TakeLaneRow> takeLaneAt(const QPoint& pos) const;
    int takeLanesHeight(TrackRef ref, const Track& t) const;
    void paintTakeLanes(QPainter& p, bool header, bool band);  // the pinned band's lanes, or the others'
    void takeLaneMenu(QMenu& menu, const TakeLaneRow& lane);
    void trackVersionMenu(QMenu& menu, TrackRef ref);
    struct TrackLaneHit {
        int track = -1;       // audio track index
        FrameTime frame = 0;  // timeline frame under the pointer
        FrameTime key = -1;   // a key under the pointer
        bool onLine = false;
    };
    // A clip's line: which fixed parameter it shows and its range.
    struct Lane {
        Effect Clip::*fixed;
        const char* param;
        double def, lo, hi;
        bool gain;  // drawn on the volume scale (core/KeyframeEdit.h)
    };
    struct LaneHit {
        Id clip = 0;
        Lane lane{};
        FrameTime local = 0;  // clip-local frame under the pointer
        FrameTime key = -1;   // a keyframe under the pointer
        bool onLine = false;
    };
    struct Ghost {
        TrackRef track;
        FrameTime start = 0;
        FrameTime duration = 0;
    };

    int captionLanesHeight() const;
    void paintCaptionLanes(QPainter& p);
    std::vector<Row> rows() const;
    int contentHeight() const;
    int dividerY() const;
    std::optional<Row> rowAt(int y) const;
    int xForFrame(FrameTime f) const;
    double frameAtX(int x) const;  // fractional
    FrameTime frameRound(int x) const;
    Hit hitTest(const QPoint& pos) const;
    HeaderButton headerButtonAt(const Row& r, const QPoint& pos) const;
    QRect headerButtonRect(const Row& r, HeaderButton b) const;
    void updateScrollBars();
    void showBothSides();
    bool scrolledUpDown_ = false;  // the user has scrolled the tracks since the sequence was opened
    bool settlingScroll_ = false;
    void zoomAround(int x, double factor);
    FrameTime snapFrame(FrameTime f, const std::vector<Id>& exclude, bool* snapped = nullptr);
    FrameTime snapDelta(const std::vector<Id>& ids, FrameTime delta);

    void paintRuler(QPainter& p);
    QRegion playheadStrip(int x) const;
    void playheadMoved();
    void paintHeaders(QPainter& p, const std::vector<Row>& rs, bool band);
    void paintClip(QPainter& p, const Row& row, const Clip& c, const QRect& r);
    void paintWaveform(QPainter& p, const Clip& c, const QRect& r, const QColor& col);
    // A take being recorded (LiveTake.h) on one of its tracks: from where it began to where it has reached.
    void paintLiveTake(QPainter& p, const LiveTake& take, size_t track, const QRect& row);
    QRect liveTakeRect(const LiveTake& take, const QRect& row) const;
    // Warp markers (and the stretches between them tinted by how far they are slowed or sped up), the pitch curve.
    void paintElastic(QPainter& p, const Clip& c, const QRect& body);
    // The warp marker within a few pixels of x on the clip (group seconds), if any.
    std::optional<double> warpMarkerNear(const Clip& c, int x) const;
    void paintThumbnails(QPainter& p, const Clip& c, const QRect& r);
    std::optional<Lane> laneFor(const Clip& c, TrackKind kind) const;
    static QRect laneBand(const QRect& clipRect);
    static int laneY(const Lane& lane, const QRect& band, double v);
    static double laneValue(const Lane& lane, const QRect& band, int y);
    std::optional<LaneHit> laneHit(const QPoint& pos) const;
    static const Lane& trackVolumeLane();
    QRect trackLaneBand(const Row& row) const;
    std::optional<TrackLaneHit> trackLaneHit(const QPoint& pos) const;
    void paintTrackLane(QPainter& p, const Row& row, const Track& t);
    bool beginTrackLaneDrag(QMouseEvent* e, const TrackLaneHit& h);
    bool clipRect(Id clip, QRect& r, TrackKind* kind = nullptr, bool* pinned = nullptr) const;
    int scrollTop() const;         // where the scrolling content (caption lanes, then tracks) starts, scrolled
    int pinnedBandBottom() const;  // where the pinned band ends (kRulerH when nothing is pinned)
    bool laneOf(Id clip, Lane& lane, QRect& band) const;
    void paintLane(QPainter& p, const Clip& c, TrackKind kind, const QRect& r);
    bool beginLaneDrag(QMouseEvent* e, const LaneHit& h);
    void laneMenu(QMenu& menu, const LaneHit& h);

    void beginDrag(QMouseEvent* e, const Hit& hit);
    void updateDrag(QMouseEvent* e);
    void handleHeaderClick(const Hit& hit);
    std::vector<Ghost> ghostsFor(const QMimeData* mime, const QPoint& pos) const;
    void dropMedia(const QMimeData* mime, const QPoint& pos, bool insertMode);
    void dropSequencePart(const QMimeData* mime, const QPoint& pos, bool insertMode);  // clips or a range from a stacked timeline
    void dropEffect(const QString& type, const QPoint& pos);

    EditorState* state_;
    Tool tool_ = Tool::Select;
    double ppf_ = 3.0;  // pixels per frame
    DragState drag_;
    Id selectedCaptionTrack_ = 0;  // the caption last clicked
    int selectedCaption_ = -1;
    FrameTime snapIndicator_ = -1;
    std::vector<Ghost> ghosts_;
    QList<QAction*> clipActions_;
    QList<QAction*> emptyActions_;
    FrameTime contextFrame_ = 0;
    std::optional<TrackRef> contextTrack_;
    QPoint hoverPos_;
    bool showVolume_ = true;
    bool showTrackAuto_ = false;
    std::optional<Gap> gap_;
    bool showDuplicates_ = false;
    bool showDurations_ = false;
    bool normalizeWaves_ = false;
    bool showPitch_ = false;
    PitchCurves* pitch_ = nullptr;
    QRegion painting_;           // the part being drawn: what lies outside it is passed over
    int playheadDrawn_ = 0;      // where the playhead was drawn last
    QElapsedTimer drawnWhole_;   // since the whole timeline was drawn
    std::set<Id> offlineDrawn_;  // the files drawn as missing
    mutable std::map<Id, double> clipPeaks_;  // normalising: each audio clip's loudest sample, until the project changes
    mutable bool duplicatesDirty_ = true;
    mutable bool throughDirty_ = true;
    mutable std::vector<Id> through_;
    mutable bool syncDirty_ = true;
    bool shotsDirty_ = true;
    std::vector<FrameTime> shots_;  // the shot changes captions keep clear of
    mutable std::map<Id, double> sync_;
    mutable std::map<Id, std::vector<edit::DuplicateSpan>> duplicates_;
    Id trimOut_ = 0, trimIn_ = 0;
    int trimSide_ = -1;
    bool showOpacity_ = false;
    std::vector<std::pair<FrameTime, FrameTime>> rendered_;
    std::vector<IntelligibilitySpan> intelligibility_;
    bool intelligibilityStale_ = false;
    std::vector<IntelligibilitySpan> loudnessLane_;
    std::vector<IntelligibilitySpan> qualityLane_;
    bool qualityLaneStale_ = false;
    bool loudnessLaneStale_ = false;
};

}  // namespace montage
