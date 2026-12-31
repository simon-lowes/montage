#include "TimelineWidget.h"
#include "Language.h"

#include "EffectPresetStore.h"

#include <QApplication>
#include <QDir>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QDateTime>
#include <QColorDialog>
#include <QContextMenuEvent>
#include <QFileInfo>
#include <QInputDialog>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QToolTip>
#include <QUrl>
#include <algorithm>
#include <limits>
#include <cmath>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "Accessibility.h"
#include "EditorState.h"
#include "KeyframePanel.h"
#include "LiveTake.h"
#include "LensCorrectionDialog.h"
#include "ModelPacks.h"
#include "PitchCurves.h"
#include "Settings.h"
#include "StillEdit.h"
#include "SoundLibraryPanel.h"
#include "StackedTimelineWidget.h"
#include "render/Exporter.h"
#include "Theme.h"
#include "ThumbnailCache.h"
#include "audio/ElasticAudio.h"
#include "audio/PluginEffect.h"
#include "core/Effects.h"
#include "core/AudioChannels.h"
#include "core/Automation.h"
#include "core/WorkCount.h"
#include "core/CaptionTools.h"
#include "core/KeyframeEdit.h"
#include "core/Multicam.h"
#include "core/TrackGroups.h"
#include "media/MediaPool.h"
#include "render/ColorSpace.h"
#include "render/Ofx.h"

namespace montage {

namespace {

constexpr int kHeaderW = 176;
constexpr int kRulerH = 30;
constexpr int kDividerH = 8;
constexpr int kVideoH = 62;
constexpr int kAudioH = 52;
constexpr int kCaptionH = 24;
constexpr int kEdgeGrab = 6;
constexpr int kSnapPx = 9;
constexpr int kNameStrip = 16;
constexpr int kBtn = 20;
constexpr int kFolderH = 24;  // a track folder's header row
constexpr int kTakeLaneH = 22;  // a take lane under an audio track
constexpr int kPinGap = 4;      // the edge under the pinned band

// A clip's line parameter (generic over the timeline's private Lane type).
template <class L>
const Param* laneParam(const Clip& c, const L& lane) {
    const Effect& fx = c.*(lane.fixed);
    const auto it = fx.params.find(lane.param);
    return it == fx.params.end() ? nullptr : &it->second;
}
template <class L>
Param& laneParamRef(Clip& c, const L& lane) {
    Effect& fx = c.*(lane.fixed);
    auto it = fx.params.find(lane.param);
    if (it == fx.params.end()) it = fx.params.emplace(lane.param, Param(lane.def)).first;
    return it->second;
}
template <class L>
double laneAt(const Clip& c, const L& lane, FrameTime t) {
    const Param* p = laneParam(c, lane);
    return p ? p->at(t) : lane.def;
}
template <class L>
QString laneText(const L& lane, double v) {
    if (!lane.gain) return QObject::tr("Opacity %1 %").arg(v, 0, 'f', 0);
    if (v <= kGainLineMinDb) return QObject::tr("Volume -inf dB");
    return QObject::tr("Volume %1%2 dB").arg(v > 0.05 ? "+" : "").arg(v, 0, 'f', 1);
}

int trackHeight(const Track& t) { return t.height > 0 ? t.height : (t.kind == TrackKind::Video ? kVideoH : kAudioH); }

QColor clipColor(const Project& p, const Clip& c, TrackKind kind, const Track* track) {
    if (!c.enabled) return theme::kDisabledClip;
    QColor label = theme::labelColor(c.colorLabel);
    if (label.isValid()) return label;
    // A track's label colour on its clips, when it is set to colour them (core/TrackGroups.h).
    if (track && track->colorClips && !track->color.empty()) return QColor(QString::fromStdString(track->color));
    if (c.isGenerator()) return theme::kGeneratorClip;
    if (const MediaItem* m = p.findMedia(c.mediaId))
        if (m->kind == MediaKind::Sequence) return theme::kCompoundClip;
    return kind == TrackKind::Video ? theme::kVideoClip : theme::kAudioClip;
}

// Parses "id[:in:out],id..." from the media drag payload.
struct MediaRef {
    Id id = 0;
    FrameTime in = -1, out = -1;
    Id subclip = 0;  // the bin's subclip this range came from (its name names the clips)
};
std::vector<MediaRef> parseMediaMime(const QMimeData* mime) {
    std::vector<MediaRef> out;
    if (!mime->hasFormat("application/x-montage-media")) return out;
    for (const QString& part : QString::fromUtf8(mime->data("application/x-montage-media")).split(',', Qt::SkipEmptyParts)) {
        QStringList f = part.split(':');
        MediaRef r;
        r.id = f.value(0).toULongLong();
        if (f.size() >= 3) {
            r.in = f[1].toLongLong();
            r.out = f[2].toLongLong();
        }
        if (f.size() >= 4) r.subclip = f[3].toULongLong();
        if (r.id) out.push_back(r);
    }
    return out;
}

}  // namespace

TimelineWidget::TimelineWidget(EditorState* state, QWidget* parent) : QAbstractScrollArea(parent), state_(state) {
    setAcceptDrops(true);
    viewport()->setAcceptDrops(true);
    viewport()->setMouseTracking(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::StrongFocus);
    setAccessibleName(tr("Timeline"));
    pitch_ = new PitchCurves(this);
    connect(pitch_, &PitchCurves::ready, this, [this] { viewport()->update(); });
    connect(&LiveTakes::instance(), &LiveTakes::changed, this, [this] { viewport()->update(); });  // (a take being recorded)
    horizontalScrollBar()->setSingleStep(20);
    verticalScrollBar()->setSingleStep(20);
    connect(state_, &EditorState::projectChanged, this, [this] {
        duplicatesDirty_ = throughDirty_ = syncDirty_ = shotsDirty_ = true;
        clipPeaks_.clear();
        gap_.reset();
        updateScrollBars();
        viewport()->update();
        access::timelineChanged(this);
    });
    connect(state_, &EditorState::selectionChanged, this, [this] {
        if (!state_->selectedClips().empty()) gap_.reset();
        viewport()->update();
        access::timelineSelectionChanged(this);
    });
    connect(state_, &EditorState::playheadChanged, this, &TimelineWidget::playheadMoved);
    connect(state_, &EditorState::sequenceSwitched, this, [this] {
        duplicatesDirty_ = throughDirty_ = syncDirty_ = shotsDirty_ = true;
        horizontalScrollBar()->setValue(0);
        zoomToFit();
        scrolledUpDown_ = false;
        showBothSides();
        access::timelineChanged(this);
    });
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
        if (!settlingScroll_) scrolledUpDown_ = true;
    });
    connect(state_, &EditorState::mediaReady, viewport(), qOverload<>(&QWidget::update));
    connect(&ThumbnailCache::instance(), &ThumbnailCache::ready, viewport(), qOverload<>(&QWidget::update));
    updateScrollBars();
}

void TimelineWidget::setTool(Tool t) {
    if (tool_ == t) return;
    tool_ = t;
    switch (t) {
        case Tool::Razor: viewport()->setCursor(Qt::CrossCursor); break;
        case Tool::Hand: viewport()->setCursor(Qt::OpenHandCursor); break;
        case Tool::Slip:
        case Tool::Slide: viewport()->setCursor(Qt::SizeHorCursor); break;
        default: viewport()->unsetCursor(); break;
    }
    emit toolChanged(t);
}

// ---------------------------------------------------------------------------
// Geometry

int TimelineWidget::captionLanesHeight() const {
    const Sequence* s = state_->sequence();
    return s ? int(s->captionTracks.size()) * kCaptionH : 0;
}

void TimelineWidget::layoutRows(std::vector<Row>* rowsOut, std::vector<FolderRow>* foldersOut, int* divider, int* bottom) const {
    work::add(work::Kind::TimelineLayout);
    const Sequence* s = state_->sequence();
    int y = scrollTop() + captionLanesHeight();
    int pinnedY = kRulerH;  // the pinned band's rows, which do not scroll
    if (!s) {
        if (divider) *divider = y;
        if (bottom) *bottom = y + kDividerH;
        return;
    }
    // Video tracks top-down (V1 nearest the divider), audio tracks downwards; a run of tracks in one folder goes
    // under its header, hidden while the folder is collapsed. Pinned tracks are drawn in the band instead, in the same
    // order (the pinned video tracks above the pinned audio ones).
    auto pin = [&](TrackKind kind, const Track& t, int index) {
        if (rowsOut) rowsOut->push_back({{kind, index}, pinnedY, trackHeight(t), true});
        pinnedY += trackHeight(t) + takeLanesHeight({kind, index}, t);
    };
    auto lay = [&](TrackKind kind, const std::vector<Track>& tracks, bool topDown) {
        const int n = int(tracks.size());
        auto at = [&](int k) { return topDown ? n - 1 - k : k; };
        for (int k = 0; k < n;) {
            const Track& t = tracks[size_t(at(k))];
            if (t.pinned) {
                pin(kind, t, at(k));
                ++k;
                continue;
            }
            if (t.folder.empty()) {
                if (rowsOut) rowsOut->push_back({{kind, at(k)}, y, trackHeight(t)});
                y += trackHeight(t) + takeLanesHeight({kind, at(k)}, t);
                ++k;
                continue;
            }
            FolderRow f{kind, t.folder, y, kFolderH, edit::folderCollapsed(*s, kind, t.folder), {}};
            for (; k < n && tracks[size_t(at(k))].folder == t.folder; ++k) f.tracks.push_back(at(k));
            y += kFolderH;
            for (int i : f.tracks)
                if (tracks[size_t(i)].pinned) pin(kind, tracks[size_t(i)], i);
            if (!f.collapsed)
                for (int i : f.tracks) {
                    if (tracks[size_t(i)].pinned) continue;
                    if (rowsOut) rowsOut->push_back({{kind, i}, y, trackHeight(tracks[size_t(i)])});
                    y += trackHeight(tracks[size_t(i)]) + takeLanesHeight({kind, i}, tracks[size_t(i)]);
                }
            if (foldersOut) foldersOut->push_back(std::move(f));
        }
    };
    lay(TrackKind::Video, s->videoTracks, true);
    if (divider) *divider = y;
    y += kDividerH;
    lay(TrackKind::Audio, s->audioTracks, false);
    if (bottom) *bottom = y;
}

int TimelineWidget::takeLanesHeight(TrackRef ref, const Track& t) const {
    if (ref.kind != TrackKind::Audio || !t.lanesShown) return 0;
    const Sequence* s = state_->sequence();
    return s ? int(laneViews(state_->project(), *s, ref).size()) * kTakeLaneH : 0;
}

int TimelineWidget::pinnedHeight() const {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    int h = 0;
    for (TrackKind kind : {TrackKind::Video, TrackKind::Audio}) {
        const std::vector<Track>& tracks = kind == TrackKind::Video ? s->videoTracks : s->audioTracks;
        for (size_t i = 0; i < tracks.size(); ++i)
            if (tracks[i].pinned) h += trackHeight(tracks[i]) + takeLanesHeight({kind, int(i)}, tracks[i]);
    }
    return h ? h + kPinGap : 0;
}

int TimelineWidget::scrollTop() const { return kRulerH + pinnedHeight() - verticalScrollBar()->value(); }

int TimelineWidget::pinnedBandBottom() const { return kRulerH + pinnedHeight(); }

QRect TimelineWidget::pinnedBand() const {
    const int h = pinnedHeight();
    return h ? QRect(0, kRulerH, viewport()->width(), h) : QRect();
}

void TimelineWidget::setTrackPinned(TrackRef ref, bool pinned) {
    const Sequence* s = state_->sequence();
    const Track* t = s ? trackAt(*s, ref) : nullptr;
    if (!t || t->pinned == pinned) return;
    state_->edit(pinned ? tr("Pin Track") : tr("Unpin Track"), [ref, pinned](Project&, Sequence& sq) {
        trackAt(sq, ref)->pinned = pinned;
        return true;
    });
}

std::vector<TimelineWidget::TakeLaneRow> TimelineWidget::takeLaneRows() const {
    std::vector<TakeLaneRow> out;
    const Sequence* s = state_->sequence();
    if (!s) return out;
    for (const Row& r : rows()) {
        if (r.ref.kind != TrackKind::Audio || !trackAt(*s, r.ref)->lanesShown) continue;
        int y = r.y + r.h;
        for (LaneView& v : laneViews(state_->project(), *s, r.ref)) {
            out.push_back({r.ref, std::move(v), y, r.pinned});
            y += kTakeLaneH;
        }
    }
    return out;
}

QRect TimelineWidget::takeLaneBounds(TrackRef track, Id lane, FrameTime from, FrameTime to, Id clip, int take) const {
    for (const TakeLaneRow& l : takeLaneRows())
        if (l.ref == track && l.view.lane == lane && l.view.clip == clip && l.view.take == take)
            return QRect(QPoint(xForFrame(from), l.y), QPoint(xForFrame(to) - 1, l.y + kTakeLaneH - 1));
    return {};
}

std::optional<TimelineWidget::TakeLaneRow> TimelineWidget::takeLaneAt(const QPoint& pos) const {
    if (pos.y() < kRulerH) return std::nullopt;
    const bool inBand = pos.y() < pinnedBandBottom();
    for (TakeLaneRow& l : takeLaneRows())
        if (l.pinned == inBand && pos.y() >= l.y && pos.y() < l.y + kTakeLaneH) return std::move(l);
    return std::nullopt;
}

// The lanes under audio tracks: each take where it plays, the parts the comp uses bright, a sweep being made outlined;
// in the header column, each lane's name and rating.
void TimelineWidget::paintTakeLanes(QPainter& p, bool header, bool band) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    const int W = viewport()->width();
    for (const TakeLaneRow& l : takeLaneRows()) {
        if (l.pinned != band || l.y + kTakeLaneH < kRulerH || l.y > viewport()->height()) continue;
        const Track* t = trackAt(*s, l.ref);
        // A take's colour follows its number (core/TrackGroups.h takeColor): one take is one colour on every track.
        const TakeLane* lane = l.view.lane ? edit::findTakeLane(*t, l.view.lane) : nullptr;
        const QColor takeHue = lane && !takeColor(*lane).empty() ? QColor(QString::fromStdString(takeColor(*lane))) : QColor(0x3d, 0x6b, 0x66);
        if (header) {
            const QRect hr(0, l.y, kHeaderW, kTakeLaneH);
            p.fillRect(hr, theme::kPanel.darker(125));
            if (lane) p.fillRect(QRect(6, l.y + 4, 6, kTakeLaneH - 8), takeHue);
            p.setPen(l.view.lane ? theme::kText : theme::kTextDim);
            QString label = QString::fromStdString(l.view.name);
            if (l.view.rating > 0) label += QStringLiteral("  ") + QString(l.view.rating, QChar(0x2605));
            p.drawText(hr.adjusted(18, 0, -6, 0), Qt::AlignVCenter | Qt::AlignLeft, p.fontMetrics().elidedText(label, Qt::ElideRight, kHeaderW - 24));
            p.setPen(QColor(0, 0, 0, 90));
            p.drawLine(0, l.y + kTakeLaneH - 1, kHeaderW, l.y + kTakeLaneH - 1);
            continue;
        }
        p.fillRect(QRect(kHeaderW, l.y, W - kHeaderW, kTakeLaneH), theme::kPanel.darker(125));
        const int xs = xForFrame(l.view.start), xe = xForFrame(l.view.end);
        const QRect band(xs, l.y + 2, std::max(2, xe - xs), kTakeLaneH - 5);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(takeHue.darker(140).red(), takeHue.darker(140).green(), takeHue.darker(140).blue(), 170));
        p.drawRoundedRect(band, 3, 3);
        // What the comp takes from it.
        for (const Clip& c : t->clips) {
            const bool used = l.view.lane ? compLaneOf(*t, c) == l.view.lane : false;
            if (!used) continue;
            p.setBrush(QColor(takeHue.lighter(125).red(), takeHue.lighter(125).green(), takeHue.lighter(125).blue(), 230));
            p.drawRect(QRect(xForFrame(c.start), l.y + 2, std::max(1, xForFrame(c.end()) - xForFrame(c.start)), kTakeLaneH - 5));
        }
        p.setPen(theme::kText);
        p.drawText(band.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft,
                   p.fontMetrics().elidedText(QString::fromStdString(l.view.name), Qt::ElideRight, std::max(0, band.width() - 8)));
        if (drag_.kind == DragKind::TakeComp && drag_.started && drag_.clip == l.view.lane && drag_.pressTrack && *drag_.pressTrack == l.ref) {
            const FrameTime a = std::min(drag_.pressFrame, drag_.compTo), b = std::max(drag_.pressFrame, drag_.compTo);
            p.setPen(QPen(theme::kAccent, 2));
            p.setBrush(QColor(61, 139, 255, 60));
            p.drawRect(QRect(xForFrame(a), l.y + 1, std::max(2, xForFrame(b) - xForFrame(a)), kTakeLaneH - 3));
        }
        p.setPen(QColor(0, 0, 0, 90));
        p.drawLine(kHeaderW, l.y + kTakeLaneH - 1, W, l.y + kTakeLaneH - 1);
    }
}

void TimelineWidget::takeLaneMenu(QMenu& menu, const TakeLaneRow& lane) {
    const TrackRef ref = lane.ref;
    if (!lane.view.lane) {  // an audition's take: play it
        const Id clip = lane.view.clip;
        const int take = lane.view.take;
        menu.addAction(tr("Use This Take"), this, [this, clip, take] {
            state_->apply(tr("Pick Take"), [clip, take](Project& p, Sequence& s) { return edit::pickGroupTake(p, s, clip, take); });
        });
        return;
    }
    const Id id = lane.view.lane;
    const FrameTime from = lane.view.start, to = lane.view.end;
    menu.addAction(tr("Comp Whole Take"), this, [this, ref, id, from, to] {
        // (On every grouped track too: core/TrackGroups.h compGroup.)
        state_->apply(tr("Comp Take"), [=](Project& p, Sequence& s) { return edit::compGroup(p, s, ref, id, from, to); });
    });
    menu.addAction(tr("Rename Take..."), this, [this, ref, id, name = lane.view.name] {
        bool ok = false;
        const QString n = QInputDialog::getText(this, tr("Rename Take"), tr("Name:"), QLineEdit::Normal, QString::fromStdString(name), &ok);
        if (ok && !n.trimmed().isEmpty())
            state_->apply(tr("Rename Take"), [=](Project&, Sequence& s) { return edit::renameTakeLane(s, ref, id, n.trimmed().toStdString()); });
    });
    QMenu* rate = menu.addMenu(tr("Rate"));
    for (int k = 0; k <= 5; ++k)
        rate->addAction(k ? QString(k, QChar(0x2605)) : tr("None"), this, [this, ref, id, k] {
            state_->apply(tr("Rate Take"), [=](Project&, Sequence& s) { return edit::rateGroupLane(s, ref, id, k); });
        });
    menu.addAction(tr("Remove Take Lane"), this, [this, ref, id] {
        state_->apply(tr("Remove Take Lane"), [=](Project&, Sequence& s) { return edit::removeTakeLane(s, ref, id); });
    });
    menu.addSeparator();
    menu.addAction(tr("Hide Take Lanes"), this, [this, ref] {
        state_->apply(tr("Hide Take Lanes"), [=](Project&, Sequence& s) { return edit::showLanes(s, ref, false); });
    });
}

void TimelineWidget::trackVersionMenu(QMenu& menu, TrackRef ref) {
    const Sequence* s = state_->sequence();
    const Track* t = s ? trackAt(*s, ref) : nullptr;
    if (!t) return;
    if (ref.kind == TrackKind::Audio && (!t->lanes.empty() || std::any_of(t->clips.begin(), t->clips.end(), [](const Clip& c) { return c.takes.size() > 1; }))) {
        QAction* lanes = menu.addAction(tr("Show Take Lanes"));
        lanes->setCheckable(true);
        lanes->setChecked(t->lanesShown);
        connect(lanes, &QAction::toggled, this, [this, ref](bool on) {
            state_->apply(on ? tr("Show Take Lanes") : tr("Hide Take Lanes"), [=](Project&, Sequence& sq) { return edit::showLanes(sq, ref, on); });
        });
    }
    QMenu* versions = menu.addMenu(tr("Track Versions"));
    versions->setObjectName(QStringLiteral("trackVersionMenu"));
    for (size_t k = 0; k < t->versions.size(); ++k) {
        QAction* a = versions->addAction(QString::fromStdString(t->versions[k].name));
        a->setCheckable(true);
        a->setChecked(int(k) == t->version);
        const int index = int(k);
        connect(a, &QAction::triggered, this, [this, ref, index] {
            state_->apply(tr("Switch Track Version"), [=](Project&, Sequence& sq) { return edit::switchTrackVersion(sq, ref, index); });
        });
    }
    if (!t->versions.empty()) versions->addSeparator();
    versions->addAction(tr("Duplicate as New Version"), this, [this, ref] {
        state_->apply(tr("New Track Version"), [=](Project& p, Sequence& sq) { return edit::newTrackVersion(p, sq, ref, {}, true); });
    });
    versions->addAction(tr("New Empty Version"), this, [this, ref] {
        state_->apply(tr("New Track Version"), [=](Project& p, Sequence& sq) { return edit::newTrackVersion(p, sq, ref, {}, false); });
    });
    if (t->versions.size() > 1) {
        const int shown = t->version;
        versions->addAction(tr("Rename Version..."), this, [this, ref, shown, name = t->versions[size_t(shown)].name] {
            bool ok = false;
            const QString n = QInputDialog::getText(this, tr("Rename Version"), tr("Name:"), QLineEdit::Normal, QString::fromStdString(name), &ok);
            if (ok && !n.trimmed().isEmpty())
                state_->apply(tr("Rename Track Version"), [=](Project&, Sequence& sq) { return edit::renameTrackVersion(sq, ref, shown, n.trimmed().toStdString()); });
        });
        QMenu* del = versions->addMenu(tr("Delete Version"));
        for (size_t k = 0; k < t->versions.size(); ++k) {
            if (int(k) == shown) continue;
            const int index = int(k);
            del->addAction(QString::fromStdString(t->versions[k].name), this, [this, ref, index] {
                state_->apply(tr("Delete Track Version"), [=](Project&, Sequence& sq) { return edit::deleteTrackVersion(sq, ref, index); });
            });
        }
    }
}

std::vector<TimelineWidget::Row> TimelineWidget::rows() const {
    std::vector<Row> out;
    layoutRows(&out, nullptr, nullptr, nullptr);
    return out;
}

std::vector<TimelineWidget::FolderRow> TimelineWidget::folderRows() const {
    std::vector<FolderRow> out;
    layoutRows(nullptr, &out, nullptr, nullptr);
    return out;
}

std::optional<TimelineWidget::FolderRow> TimelineWidget::folderRowAt(int y) const {
    if (y < pinnedBandBottom()) return std::nullopt;  // (under the pinned band)
    for (const FolderRow& f : folderRows())
        if (y >= f.y && y < f.y + f.h) return f;
    return std::nullopt;
}

int TimelineWidget::contentHeight() const {
    if (!state_->sequence()) return 0;
    int bottom = 0;
    layoutRows(nullptr, nullptr, nullptr, &bottom);
    return bottom - scrollTop() + 40;
}

int TimelineWidget::dividerY() const {
    int y = 0;
    layoutRows(nullptr, nullptr, &y, nullptr);
    return y;
}

QRect TimelineWidget::folderHeaderRect(TrackKind kind, const QString& folder) const {
    for (const FolderRow& f : folderRows())
        if (f.kind == kind && f.name == folder.toStdString()) return QRect(0, f.y, kHeaderW, f.h);
    return {};
}

void TimelineWidget::toggleFolder(TrackKind kind, const QString& folder) {
    const std::string name = folder.toStdString();
    const Sequence* s = state_->sequence();
    if (!s || edit::folderTracks(*s, kind, name).empty()) return;
    const bool collapse = !edit::folderCollapsed(*s, kind, name);
    state_->edit(collapse ? tr("Collapse Folder") : tr("Expand Folder"), [kind, name, collapse](Project&, Sequence& sq) {
        edit::setFolderCollapsed(sq, kind, name, collapse);
        return true;
    });
}

bool TimelineWidget::selectGapAt(TrackRef track, FrameTime frame) {
    const Sequence* s = state_->sequence();
    const Track* t = s ? trackAt(*s, track) : nullptr;
    gap_.reset();
    if (!t || frame < 0) {
        viewport()->update();
        return false;
    }
    FrameTime from = 0;
    for (const Clip& c : t->clips) {
        if (c.contains(frame)) break;  // on a clip, not a gap
        if (c.start > frame) {
            if (c.start > from) gap_ = Gap{track, from, c.start};
            break;
        }
        from = c.end();
    }
    viewport()->update();
    return gap_.has_value();
}

void TimelineWidget::clearGap() {
    gap_.reset();
    viewport()->update();
}

bool TimelineWidget::trackShown(TrackRef ref) const {
    for (const Row& r : rows())
        if (r.ref == ref) return true;
    return false;
}

std::optional<TimelineWidget::Row> TimelineWidget::rowAt(int y) const {
    if (y < kRulerH) return std::nullopt;
    // In the pinned band only its rows; below it the rows scrolled there (not those scrolled under the band).
    const bool inBand = y < pinnedBandBottom();
    for (const Row& r : rows())
        if (r.pinned == inBand && y >= r.y && y < r.y + r.h) return r;
    return std::nullopt;
}

int TimelineWidget::xForFrame(FrameTime f) const {
    return kHeaderW + int(std::floor(double(f) * ppf_)) - horizontalScrollBar()->value();
}

double TimelineWidget::frameAtX(int x) const { return (double(x - kHeaderW + horizontalScrollBar()->value())) / ppf_; }

FrameTime TimelineWidget::frameRound(int x) const { return std::max<FrameTime>(0, FrameTime(std::llround(frameAtX(x)))); }

double TimelineWidget::elasticSecondsAtX(const Clip& c, double x) const {
    const Sequence* s = state_->sequence();
    const double fps = s ? s->fpsValue() : 25;
    const double f = (x - kHeaderW + horizontalScrollBar()->value()) / ppf_;
    return (c.sourceIn + (f - double(c.start))) / fps - elasticOffsetOf(c);
}

double TimelineWidget::xForElasticSeconds(const Clip& c, double u) const {
    const Sequence* s = state_->sequence();
    const double fps = s ? s->fpsValue() : 25;
    const double f = double(c.start) + (u + elasticOffsetOf(c)) * fps - c.sourceIn;
    return kHeaderW + f * ppf_ - horizontalScrollBar()->value();
}

std::optional<double> TimelineWidget::warpMarkerNear(const Clip& c, int x) const {
    const Effect* e = elasticEffectOf(c);
    if (!e) return std::nullopt;
    std::optional<double> best;
    double bestD = 6;
    for (const AlignPoint& pt : dialogueWarpFromString(e->s("points"))) {
        const double d = std::fabs(xForElasticSeconds(c, pt.u) - x);
        if (d <= bestD) bestD = d, best = pt.u;
    }
    return best;
}

void TimelineWidget::setShowPitchCurves(bool on) {
    showPitch_ = on;
    viewport()->update();
}

void TimelineWidget::updateScrollBars() {
    const Sequence* s = state_->sequence();
    FrameTime dur = s ? s->duration() : 0;
    double fps = s ? s->fpsValue() : 30;
    int vw = viewport()->width() - kHeaderW;
    int content = int((double(dur) + fps * 30) * ppf_);
    horizontalScrollBar()->setPageStep(std::max(1, vw));
    horizontalScrollBar()->setRange(0, std::max(0, content - vw / 2));
    int vh = viewport()->height() - pinnedBandBottom();
    verticalScrollBar()->setPageStep(std::max(1, vh));
    const QScopedValueRollback<bool> settling(settlingScroll_, true);
    verticalScrollBar()->setRange(0, std::max(0, contentHeight() - vh));
}

void TimelineWidget::resizeEvent(QResizeEvent* e) {
    QAbstractScrollArea::resizeEvent(e);
    updateScrollBars();
    if (!scrolledUpDown_) showBothSides();
}

// A timeline too short for its tracks opens on where V1 meets A1, rather than on empty tracks above them; it stays
// where it is once scrolled.
void TimelineWidget::showBothSides() {
    const Sequence* s = state_->sequence();
    if (!s || s->videoTracks.empty() || s->audioTracks.empty()) return;
    const int divider = dividerY() - scrollTop(), room = viewport()->height() - pinnedBandBottom();
    const QScopedValueRollback<bool> settling(settlingScroll_, true);
    verticalScrollBar()->setValue(divider - std::max(room / 2, trackHeight(s->videoTracks.front()) + 4));
}

void TimelineWidget::scrollContentsBy(int, int) { viewport()->update(); }

void TimelineWidget::zoomAround(int x, double factor) {
    double f = frameAtX(x);
    ppf_ = std::clamp(ppf_ * factor, 0.005, 80.0);
    updateScrollBars();
    horizontalScrollBar()->setValue(int(std::lround(f * ppf_ - (x - kHeaderW))));
    viewport()->update();
}

void TimelineWidget::zoomIn() { zoomAround(xForFrame(state_->playhead()), 1.5); }
void TimelineWidget::zoomOut() { zoomAround(xForFrame(state_->playhead()), 1 / 1.5); }

void TimelineWidget::zoomToFit() {
    const Sequence* s = state_->sequence();
    FrameTime dur = s ? std::max<FrameTime>(s->duration(), FrameTime(s->fpsValue() * 10)) : 300;
    int vw = std::max(100, viewport()->width() - kHeaderW - 30);
    ppf_ = std::clamp(double(vw) / double(dur), 0.005, 80.0);
    updateScrollBars();
    horizontalScrollBar()->setValue(0);
    viewport()->update();
}

void TimelineWidget::followPlayhead(FrameTime t) {
    int x = xForFrame(t);
    int right = viewport()->width() - 30;
    if (x > right || x < kHeaderW) horizontalScrollBar()->setValue(int(double(t) * ppf_) - (viewport()->width() - kHeaderW) / 10);
}

// ---------------------------------------------------------------------------
// Hit testing

QRect TimelineWidget::headerButtonRect(const Row& r, HeaderButton b) const {
    int y = r.y + std::min(6, r.h / 2 - kBtn / 2);
    switch (b) {
        case HeaderButton::Target: return {6, y, 30, kBtn};
        case HeaderButton::Lock: return {kHeaderW - 6 - kBtn, y, kBtn, kBtn};
        case HeaderButton::Visible:
        case HeaderButton::Solo: return {kHeaderW - 8 - 2 * kBtn, y, kBtn, kBtn};
        case HeaderButton::Mute: return {kHeaderW - 10 - 3 * kBtn, y, kBtn, kBtn};
        case HeaderButton::Name: return {40, y, kHeaderW - 50 - 3 * kBtn, kBtn};
        default: return {};
    }
}

TimelineWidget::HeaderButton TimelineWidget::headerButtonAt(const Row& r, const QPoint& pos) const {
    bool video = r.ref.kind == TrackKind::Video;
    for (HeaderButton b : {HeaderButton::Target, HeaderButton::Lock, HeaderButton::Name}) {
        if (headerButtonRect(r, b).contains(pos)) return b;
    }
    if (video && headerButtonRect(r, HeaderButton::Visible).contains(pos)) return HeaderButton::Visible;
    if (!video && headerButtonRect(r, HeaderButton::Solo).contains(pos)) return HeaderButton::Solo;
    if (!video && headerButtonRect(r, HeaderButton::Mute).contains(pos)) return HeaderButton::Mute;
    return HeaderButton::None;
}

TimelineWidget::Hit TimelineWidget::hitTest(const QPoint& pos) const {
    Hit h;
    h.frame = frameRound(pos.x());
    const Sequence* s = state_->sequence();
    if (!s) return h;
    if (pos.y() < kRulerH) {
        h.kind = pos.x() >= kHeaderW ? HitKind::Ruler : HitKind::None;
        return h;
    }
    // Caption lanes, above the video tracks (and below the pinned band).
    const int bandBottom = pinnedBandBottom();
    const int lanesTop = bandBottom - verticalScrollBar()->value();
    if (pos.y() >= bandBottom && pos.y() >= lanesTop && pos.y() < lanesTop + captionLanesHeight()) {
        const CaptionTrack& ct = s->captionTracks[size_t((pos.y() - lanesTop) / kCaptionH)];
        h.captionTrack = ct.id;
        if (pos.x() < kHeaderW) return h;
        h.kind = HitKind::CaptionLane;
        for (size_t i = 0; i < ct.captions.size(); ++i) {
            const int xs = xForFrame(ct.captions[i].start), xe = xForFrame(ct.captions[i].end);
            if (pos.x() < xs - 4 || pos.x() > xe + 4) continue;
            h.caption = int(i);
            h.kind = std::abs(pos.x() - xs) <= 4 && xe - xs > 12   ? HitKind::CaptionIn
                     : std::abs(pos.x() - xe) <= 4 && xe - xs > 12 ? HitKind::CaptionOut
                     : pos.x() >= xs && pos.x() <= xe              ? HitKind::Caption
                                                                   : HitKind::CaptionLane;
            if (h.kind != HitKind::CaptionLane) break;
            h.caption = -1;
        }
        return h;
    }
    std::vector<Row> allRows;
    allRows.reserve(s->videoTracks.size() + s->audioTracks.size());
    std::vector<FolderRow> allFolders;
    layoutRows(&allRows, &allFolders, nullptr, nullptr);
    if (pos.y() >= bandBottom) {
        for (const FolderRow& f : allFolders) {
            if (pos.y() < f.y || pos.y() >= f.y + f.h) continue;
            // A track folder's header: its arrow opens or closes it, its buttons act on all its tracks.
            h.folder = f.name;
            h.folderKind = f.kind;
            if (pos.x() >= kHeaderW) return h;
            h.kind = HitKind::Header;
            const Row fake{{f.kind, 0}, f.y, f.h};
            const bool video = f.kind == TrackKind::Video;
            if (pos.x() < 26) h.button = HeaderButton::Folder;
            else if (video && headerButtonRect(fake, HeaderButton::Visible).contains(pos)) h.button = HeaderButton::Visible;
            else if (!video && headerButtonRect(fake, HeaderButton::Solo).contains(pos)) h.button = HeaderButton::Solo;
            else if (!video && headerButtonRect(fake, HeaderButton::Mute).contains(pos)) h.button = HeaderButton::Mute;
            else h.button = HeaderButton::Folder;  // the name opens or closes it too
            return h;
        }
    }
    const bool inBand = pos.y() < bandBottom;
    std::optional<Row> row;
    for (const Row& r : allRows) {
        if (r.pinned == inBand && pos.y() >= r.y && pos.y() < r.y + r.h) {
            row = r;
            break;
        }
    }
    if (!row) {
        h.kind = pos.x() >= kHeaderW ? HitKind::Body : HitKind::None;
        return h;
    }
    h.track = row->ref;
    if (pos.x() < kHeaderW) {
        h.kind = HitKind::Header;
        h.button = headerButtonAt(*row, pos);
        return h;
    }
    h.kind = HitKind::Body;
    const Track* t = trackAt(*s, row->ref);
    // Edges first (they sit on top of transitions), nearest edge wins.
    const int hScroll = horizontalScrollBar()->value();
    auto xAt = [&](FrameTime f) { return kHeaderW + int(std::floor(double(f) * ppf_)) - hScroll; };
    int bestDist = kEdgeGrab + 1;
    const int minEdgeX = pos.x() - kEdgeGrab - 2, maxEdgeX = pos.x() + kEdgeGrab + 2;
    auto edgeIt = std::partition_point(t->clips.begin(), t->clips.end(),
                                       [&](const Clip& c) { return xAt(c.end()) < minEdgeX; });
    for (; edgeIt != t->clips.end(); ++edgeIt) {
        const Clip& c = *edgeIt;
        int xs = xAt(c.start), xe = xAt(c.end());
        if (xs > maxEdgeX) break;
        if (xe < minEdgeX) continue;
        bool narrow = xe - xs < 3 * kEdgeGrab;
        int dIn = std::abs(pos.x() - xs), dOut = std::abs(pos.x() - xe);
        if (!narrow || pos.x() < xs + 3 || pos.x() > xe - 3) {
            if (dIn <= kEdgeGrab && dIn < bestDist && pos.x() >= xs - 1) {
                bestDist = dIn;
                h.kind = HitKind::ClipIn;
                h.clip = c.id;
            }
            if (dOut <= kEdgeGrab && dOut < bestDist && pos.x() <= xe + 1) {
                bestDist = dOut;
                h.kind = HitKind::ClipOut;
                h.clip = c.id;
            }
        }
    }
    if (h.clip) return h;
    for (const auto& tr : t->transitions) {
        FrameTime a, b;
        if (!edit::transitionRange(*t, tr, a, b)) continue;
        int xa = xAt(a), xb = xAt(b);
        // Its edges drag its length: a dissolve's either side, a fade's side away from the cut.
        if (pos.y() >= row->y + row->h / 2 && xb - xa >= 8) {
            const bool left = tr.clipA != 0, right = tr.clipB != 0;  // a fade-out's cut is its end, a fade-in's its start
            if (left && std::abs(pos.x() - xa) <= 3) {
                h.kind = HitKind::TransitionEdge;
                h.transition = tr.id;
                return h;
            }
            if (right && std::abs(pos.x() - xb) <= 3) {
                h.kind = HitKind::TransitionEdge;
                h.transition = tr.id;
                h.rightEdge = true;
                return h;
            }
        }
        if (pos.x() >= xa && pos.x() <= xb && pos.y() >= row->y + row->h / 2) {
            h.kind = HitKind::Transition;
            h.transition = tr.id;
            return h;
        }
    }
    auto bodyIt = std::partition_point(t->clips.begin(), t->clips.end(),
                                       [&](const Clip& c) { return xAt(c.end()) <= pos.x(); });
    for (; bodyIt != t->clips.end(); ++bodyIt) {
        const Clip& c = *bodyIt;
        const int xs = xAt(c.start);
        if (xs > pos.x()) break;
        if (pos.x() >= xs && pos.x() < xAt(c.end())) {
            h.kind = HitKind::ClipBody;
            h.clip = c.id;
            return h;
        }
    }
    return h;
}

// ---------------------------------------------------------------------------
// Snapping

FrameTime TimelineWidget::snapFrame(FrameTime f, const std::vector<Id>& exclude, bool* snapped) {
    if (snapped) *snapped = false;
    const Sequence* s = state_->gestureBase();
    if (!s || !state_->snapping()) return f;
    auto pts = edit::snapPoints(*s, exclude);
    FrameTime tol = std::max<FrameTime>(1, FrameTime(kSnapPx / ppf_));
    bool hit = false;
    FrameTime r = edit::snap(pts, f, tol, &hit);
    if (snapped) *snapped = hit;
    snapIndicator_ = hit ? r : -1;
    return r;
}

FrameTime TimelineWidget::snapDelta(const std::vector<Id>& ids, FrameTime delta) {
    snapIndicator_ = -1;
    const Sequence* s = state_->gestureBase();
    if (!s || !state_->snapping()) return delta;
    auto pts = edit::snapPoints(*s, ids);
    FrameTime tol = std::max<FrameTime>(1, FrameTime(kSnapPx / ppf_));
    FrameTime best = delta, bestDist = tol + 1;
    std::unordered_map<Id, const Clip*> byId;
    const bool useIndex = ids.size() > 8;
    if (useIndex) {
        for (TrackRef r : allTracks(*s))
            for (const Clip& c : trackAt(*s, r)->clips) byId.emplace(c.id, &c);
    }
    for (Id id : ids) {
        const Clip* c = nullptr;
        if (useIndex) {
            const auto it = byId.find(id);
            c = it != byId.end() ? it->second : nullptr;
        } else {
            c = edit::clipById(*s, id);
        }
        if (!c) continue;
        for (FrameTime edge : {c->start + delta, c->end() + delta}) {
            bool hit = false;
            FrameTime sn = edit::snap(pts, edge, tol, &hit);
            if (hit && std::llabs(sn - edge) < bestDist) {
                bestDist = std::llabs(sn - edge);
                best = delta + (sn - edge);
                snapIndicator_ = sn;
            }
        }
    }
    return best;
}

// ---------------------------------------------------------------------------
// Painting

// What the playhead covers when it stands at `x`: its line and its handle in the ruler.
QRegion TimelineWidget::playheadStrip(int x) const {
    return QRect(x - 8, 0, 17, viewport()->height()) & QRect(kHeaderW, 0, viewport()->width() - kHeaderW, viewport()->height());
}

// The playhead moved: only where it was, where it is and its timecode are drawn again. A drag may have more to show, and
// every two seconds everything is drawn (a clip's file may have gone, or come back, meanwhile).
void TimelineWidget::playheadMoved() {
    if ((drag_.kind != DragKind::None && drag_.kind != DragKind::Scrub) || !ghosts_.empty() || snapIndicator_ >= 0 || !drawnWhole_.isValid() ||
        drawnWhole_.elapsed() > 2000) {
        viewport()->update();
        return;
    }
    viewport()->update(playheadStrip(playheadDrawn_) + playheadStrip(xForFrame(state_->playhead())) + QRect(0, 0, kHeaderW, kRulerH));
}

void TimelineWidget::paintEvent(QPaintEvent* e) {
    painting_ = e->region();
    if (QRegion(viewport()->rect()).subtracted(painting_).isEmpty()) drawnWhole_.start();
    // The playhead's line goes from where it was drawn last, also when it moved without a word (another sequence's).
    const int playheadX = xForFrame(state_->playhead());
    if (playheadX != playheadDrawn_) {
        const QRegion both = playheadStrip(playheadDrawn_) + playheadStrip(playheadX);
        if (!both.subtracted(painting_).isEmpty()) viewport()->update(both);
        playheadDrawn_ = playheadX;
    }
    QPainter p(viewport());
    work::add(work::Kind::TimelinePaint);
    const Sequence* s = state_->sequence();
    p.fillRect(viewport()->rect(), theme::kWindow);
    if (!s) return;
    auto rs = rows();
    const int W = viewport()->width();
    // The rows that scroll, then the pinned band over them (each clipped to its part of the viewport).
    const int bandBottom = pinnedBandBottom();
    for (const bool band : {false, true}) {
        if (band && bandBottom == kRulerH) break;  // nothing pinned
        p.save();
        if (band) {
            p.setClipRect(QRect(kHeaderW, kRulerH, W - kHeaderW, bandBottom - kRulerH));
            p.fillRect(QRect(kHeaderW, kRulerH, W - kHeaderW, bandBottom - kRulerH), theme::kWindow);
        } else {
            p.setClipRect(QRect(kHeaderW, bandBottom, W - kHeaderW, viewport()->height() - bandBottom));
        }
        // In/Out range shading.
        if (s->inPoint >= 0 || s->outPoint >= 0) {
            int a = xForFrame(std::max<FrameTime>(0, s->inPoint));
            int b = s->outPoint >= 0 ? xForFrame(s->outPoint + 1) : W;
            p.fillRect(QRect(a, kRulerH, b - a, viewport()->height()), QColor(61, 139, 255, 18));
        }
        for (const Row& r : rs) {
            if (r.pinned != band || r.y + r.h < kRulerH || r.y > viewport()->height()) continue;
            const Track* t = trackAt(*s, r.ref);
            QColor bg = (r.ref.index % 2) ? theme::kPanel : theme::kPanel.darker(108);
            if (t->locked) bg = bg.darker(125);
            p.fillRect(QRect(kHeaderW, r.y, W - kHeaderW, r.h), bg);
            p.setPen(QColor(0, 0, 0, 90));
            p.drawLine(kHeaderW, r.y + r.h - 1, W, r.y + r.h - 1);
            // Only the clips in view: a track's clips are in order and never overlap, so the first one ending in view is
            // found by halving (a feature's thousands of clips are not each looked at on every repaint).
            auto clip = std::partition_point(t->clips.begin(), t->clips.end(), [&](const Clip& c) { return xForFrame(c.end()) < kHeaderW; });
            int looked = 0, drawn = 0;
            for (; clip != t->clips.end(); ++clip) {
                const Clip& c = *clip;
                ++looked;
                int xs = xForFrame(c.start), xe = xForFrame(c.end());
                if (xs > W) break;
                QRect cr(xs, r.y + 1, std::max(2, xe - xs), r.h - 3);
                if (!painting_.intersects(cr.adjusted(-2, -2, 2, 2))) continue;
                paintClip(p, r, c, cr);
                ++drawn;
            }
            work::add(work::Kind::ClipsLookedAt, looked);
            work::add(work::Kind::ClipsDrawn, drawn);
            if (showTrackAuto_ && r.ref.kind == TrackKind::Audio) paintTrackLane(p, r, *t);
            for (const auto& tr : t->transitions) {
                FrameTime a, b;
                if (!edit::transitionRange(*t, tr, a, b)) continue;
                QRect tr2(xForFrame(a), r.y + r.h / 2, std::max(4, xForFrame(b) - xForFrame(a)), r.h / 2 - 2);
                bool sel = state_->selectedTransition() == tr.id;
                p.setPen(QPen(sel ? theme::kAccent : QColor(255, 255, 255, 160), sel ? 2 : 1));
                p.setBrush(QColor(20, 20, 24, 170));
                p.drawRoundedRect(tr2, 3, 3);
                p.setPen(QColor(255, 255, 255, 120));
                if (tr.clipA && tr.clipB) {
                    p.drawLine(tr2.bottomLeft(), tr2.topRight());
                    p.drawLine(tr2.topLeft(), tr2.bottomRight());
                } else if (tr.clipB) {
                    p.drawLine(tr2.bottomLeft(), tr2.topRight());
                } else {
                    p.drawLine(tr2.topLeft(), tr2.bottomRight());
                }
                if (tr2.width() > 60) {
                    const EffectInfo* info = findEffectInfo(tr.type);
                    p.setPen(theme::kText);
                    QFont f = p.font();
                    f.setPointSize(7);
                    p.setFont(f);
                    p.drawText(tr2.adjusted(3, 0, -3, 0), Qt::AlignCenter,
                               p.fontMetrics().elidedText(info ? language::engine(info->displayName) : QString(),
                                                          Qt::ElideRight, tr2.width() - 6));
                }
            }
        }
        paintTakeLanes(p, false, band);
        if (!band)
            for (const FolderRow& f : folderRows()) paintFolderRow(p, f, false);
        if (gap_)
            for (const Row& r : rs)
                if (r.pinned == band && r.ref == gap_->track) {
                    const QRect gr(xForFrame(gap_->from), r.y + 2, std::max(2, xForFrame(gap_->to) - xForFrame(gap_->from)), r.h - 5);
                    p.fillRect(gr, QColor(61, 139, 255, 70));
                    p.setPen(QPen(theme::kAccent, 1, Qt::DashLine));
                    p.setBrush(Qt::NoBrush);
                    p.drawRect(gr.adjusted(0, 0, -1, -1));
                }
        // Trim mode: a bracket on each side being trimmed, ']' on the outgoing clip's end, '[' on the incoming clip's start.
        if (trimSide_ >= 0) {
            p.setPen(QPen(QColor(255, 70, 70), 3));
            auto bracket = [&](Id id, bool outgoing) {
                QRect r;
                bool pinned = false;
                if (!id || !clipRect(id, r, nullptr, &pinned) || pinned != band) return;
                const int x = outgoing ? r.right() - 1 : r.left() + 1, arm = outgoing ? -7 : 7;
                p.drawLine(x, r.top() + 1, x, r.bottom() - 1);
                p.drawLine(x, r.top() + 1, x + arm, r.top() + 1);
                p.drawLine(x, r.bottom() - 1, x + arm, r.bottom() - 1);
            };
            if (trimSide_ != 2) bracket(trimOut_, true);
            if (trimSide_ != 1) bracket(trimIn_, false);
        }
        if (!band) {
            paintCaptionLanes(p);
            // Divider between video and audio.
            int dy = dividerY();
            p.fillRect(QRect(kHeaderW, dy, W - kHeaderW, kDividerH), QColor(0x14, 0x15, 0x18));
        } else {
            // The pinned band's lower edge.
            p.fillRect(QRect(kHeaderW, bandBottom - kPinGap, W - kHeaderW, kPinGap), QColor(0x14, 0x15, 0x18));
            p.fillRect(QRect(kHeaderW, bandBottom - 2, W - kHeaderW, 1), theme::kAccent.darker(140));
        }
        // Drop ghosts.
        for (const Ghost& g : ghosts_) {
            for (const Row& r : rs)
                if (r.pinned == band && r.ref == g.track) {
                    QRect gr(xForFrame(g.start), r.y + 2, std::max(4, int(g.duration * ppf_)), r.h - 5);
                    p.setPen(QPen(theme::kAccent, 1, Qt::DashLine));
                    p.setBrush(QColor(61, 139, 255, 60));
                    p.drawRoundedRect(gr, 3, 3);
                }
        }
        // Takes being recorded: each on its track from where it began to where it has reached, its waveform so far.
        for (const LiveTake& take : LiveTakes::instance().takes()) {
            if (take.sequence != s->id) continue;
            for (size_t k = 0; k < take.tracks.size(); ++k)
                for (const Row& r : rs)
                    if (r.pinned == band && r.ref == TrackRef{TrackKind::Audio, take.tracks[k]})
                        paintLiveTake(p, take, k, QRect(kHeaderW, r.y + 2, W - kHeaderW, r.h - 5));
        }
        // Snap indicator, playhead.
        if (snapIndicator_ >= 0 && (drag_.started || !ghosts_.empty())) {
            int x = xForFrame(snapIndicator_);
            p.setPen(QPen(theme::kSnap, 1));
            p.drawLine(x, kRulerH, x, viewport()->height());
        }
        const int px = playheadX;
        p.setPen(QPen(theme::kPlayhead, 1));
        p.drawLine(px, kRulerH, px, viewport()->height());
        // Rubber band.
        if (drag_.kind == DragKind::Rubber && drag_.started) {
            p.setPen(QPen(theme::kAccent, 1));
            p.setBrush(QColor(61, 139, 255, 40));
            p.drawRect(drag_.band.normalized());
        }
        p.restore();
    }

    const bool headers = painting_.intersects(QRect(0, kRulerH, kHeaderW, viewport()->height()));
    if (headers) {
        paintHeaders(p, rs, false);
        paintTakeLanes(p, true, false);
    }
    if (headers && bandBottom > kRulerH) {
        paintHeaders(p, rs, true);
        p.save();
        p.setClipRect(QRect(0, kRulerH, kHeaderW, bandBottom - kRulerH));
        paintTakeLanes(p, true, true);
        p.restore();
    }
    paintRuler(p);
    // Live readout during drags.
    if (drag_.started && !drag_.label.isEmpty()) {
        QFont f = theme::monoFont(9);
        p.setFont(f);
        QRect tr = p.fontMetrics().boundingRect(drag_.label).adjusted(-6, -3, 6, 3);
        tr.moveTopLeft(hoverPos_ + QPoint(14, 18));
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 200));
        p.drawRoundedRect(tr, 3, 3);
        p.setPen(theme::kText);
        p.drawText(tr, Qt::AlignCenter, drag_.label);
    }
}

void TimelineWidget::paintCaptionLanes(QPainter& p) {
    const Sequence* s = state_->sequence();
    const int W = viewport()->width();
    int y = scrollTop();
    QFont f = p.font();
    f.setPointSize(8);
    p.setFont(f);
    // (not with shot changes Off in the captions' reading limits)
    const bool shotChangesShown = !s->captionTracks.empty() && appSettings().value("captions/shotZoneSeconds", 0.5).toDouble() > 0;
    if (shotChangesShown && shotsDirty_) {
        shots_ = captionShotChanges(*s, &state_->project());
        shotsDirty_ = false;
    }
    static const std::vector<FrameTime> none;
    const std::vector<FrameTime>& cuts = shotChangesShown ? shots_ : none;
    for (const CaptionTrack& ct : s->captionTracks) {
        p.fillRect(QRect(kHeaderW, y, W - kHeaderW, kCaptionH), theme::kPanel.darker(118));
        p.setPen(QColor(0, 0, 0, 90));
        p.drawLine(kHeaderW, y + kCaptionH - 1, W, y + kCaptionH - 1);
        // The shot changes captions keep clear of: a line through the lane, a notch at its top.
        p.setPen(QPen(QColor(0x7f, 0xd3, 0xe8, 170), 1));
        for (FrameTime cut : cuts) {
            const int x = xForFrame(cut);
            if (x < kHeaderW || x > W) continue;
            p.drawLine(x, y, x, y + kCaptionH - 2);
            p.drawLine(x - 2, y, x + 2, y);
        }
        const QColor fill = ct.visible ? QColor(0xc9, 0xa2, 0x27) : QColor(0x6b, 0x62, 0x48);
        for (size_t i = 0; i < ct.captions.size(); ++i) {
            const Caption& c = ct.captions[i];
            const int xs = xForFrame(c.start), xe = xForFrame(c.end);
            if (xe < kHeaderW || xs > W) continue;
            const QRect r(xs, y + 2, std::max(2, xe - xs), kCaptionH - 5);
            if (!painting_.intersects(r.adjusted(-2, -2, 2, 2))) continue;
            const bool sel = ct.id == selectedCaptionTrack_ && int(i) == selectedCaption_;
            p.setPen(sel ? QPen(Qt::white, 1.5) : QPen(fill.darker(150), 1));
            p.setBrush(fill.darker(sel ? 100 : 115));
            p.drawRoundedRect(r, 3, 3);
            if (r.width() > 16) {
                p.setPen(QColor(20, 18, 10));
                QString text = QString::fromStdString(c.text);
                text.replace('\n', ' ');
                p.drawText(r.adjusted(4, 0, -3, 0), Qt::AlignVCenter | Qt::AlignLeft,
                           p.fontMetrics().elidedText(text, Qt::ElideRight, r.width() - 7));
            }
        }
        y += kCaptionH;
    }
}

void TimelineWidget::paintClip(QPainter& p, const Row& row, const Clip& c, const QRect& r) {
    const Project& proj = state_->project();
    // Offline media in red, as the other editors show it.
    const Track* track = state_->sequence() ? trackAt(*state_->sequence(), row.ref) : nullptr;
    const bool offline = state_->isMediaOffline(c.mediaId);
    if (offline != offlineDrawn_.contains(c.mediaId)) {  // (found out while only a part is drawn: the rest follows)
        if (offline) offlineDrawn_.insert(c.mediaId);
        else offlineDrawn_.erase(c.mediaId);
        viewport()->update();
    }
    QColor base = offline ? QColor(0x9a, 0x1c, 0x1c) : clipColor(proj, c, row.ref.kind, track);
    bool sel = state_->isSelected(c.id);
    p.setPen(Qt::NoPen);
    p.setBrush(sel ? base.lighter(125) : base);
    p.drawRoundedRect(r, 3, 3);
    p.save();
    p.setClipRect(r.adjusted(1, 1, -1, -1), Qt::IntersectClip);
    QRect body = r.adjusted(0, kNameStrip, 0, 0);
    if (row.ref.kind == TrackKind::Video) {
        if (c.isGenerator()) {
            if (c.generator.type == "color" && body.height() > 4) {
                QColor col = QColor::fromRgbF(float(std::clamp(c.generator.p("color.r", 0), 0.0, 1.0)),
                                              float(std::clamp(c.generator.p("color.g", 0), 0.0, 1.0)),
                                              float(std::clamp(c.generator.p("color.b", 0), 0.0, 1.0)));
                p.fillRect(body.adjusted(2, 0, -2, -2), col);
            } else if (c.generator.type.rfind("title", 0) == 0 && body.height() > 10) {
                p.setPen(QColor(255, 255, 255, 200));
                QFont f = p.font();
                f.setPointSize(8);
                f.setItalic(true);
                p.setFont(f);
                QString text = QString::fromStdString(c.generator.s("text")).simplified();
                p.drawText(body.adjusted(6, 0, -4, -2), Qt::AlignLeft | Qt::AlignVCenter,
                           p.fontMetrics().elidedText("“" + text + "”", Qt::ElideRight, body.width() - 10));
            }
        } else {
            paintThumbnails(p, c, body);
        }
    } else {
        paintWaveform(p, c, body.adjusted(0, 1, 0, -2), base.lighter(170));
        paintElastic(p, c, body.adjusted(0, 1, 0, -2));
    }
    if (!c.enabled) {
        p.setPen(QPen(QColor(0, 0, 0, 60), 1));
        for (int x = r.left() - r.height(); x < r.right(); x += 8) p.drawLine(x, r.bottom(), x + r.height(), r.top());
    }
    if (row.ref.kind == TrackKind::Audio && (c.head > 0 || c.tail > 0)) {
        // Sound placed between frames: the silent part of its first and last frame shaded.
        const int head = int(std::lround(c.head * ppf_)), tail = int(std::lround(c.tail * ppf_));
        if (head > 0) p.fillRect(QRect(r.left(), r.top(), head, r.height()), QColor(0, 0, 0, 110));
        if (tail > 0) p.fillRect(QRect(r.right() + 1 - tail, r.top(), tail, r.height()), QColor(0, 0, 0, 110));
    }
    paintLane(p, c, row.ref.kind, r);
    if (isThroughEdit(c.id)) {
        // A through edit (the picture or sound runs straight on): a small arrowhead into the cut.
        const int x = r.right() - 1, y = r.top() + kNameStrip + 2;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 255, 255, 210));
        p.drawPolygon(QPolygon({QPoint(x - 5, y), QPoint(x, y + 4), QPoint(x - 5, y + 8)}));
    }
    if (showDuplicates_ && row.ref.kind == TrackKind::Video) {
        // Duplicate frame markers: a stripe in one colour per file under the frames used again elsewhere.
        static const QColor kDup[] = {QColor(0xff, 0x5c, 0x8a), QColor(0x4c, 0xd9, 0xff), QColor(0xff, 0xc8, 0x3c),
                                      QColor(0x9c, 0xff, 0x5c), QColor(0xc0, 0x7c, 0xff), QColor(0xff, 0x8c, 0x3c)};
        for (const edit::DuplicateSpan& d : duplicateSpans(c.id)) {
            const int x0 = std::max(r.left(), xForFrame(d.from)), x1 = std::min(r.right(), xForFrame(d.to));
            if (x1 > x0) p.fillRect(QRect(x0, r.bottom() - 4, x1 - x0, 4), kDup[size_t(d.group) % std::size(kDup)]);
        }
    }
    // Name strip with badges.
    p.fillRect(QRect(r.left(), r.top(), r.width(), kNameStrip), QColor(0, 0, 0, 70));
    QString badges;
    if (c.speed != 1.0 || c.reverse) badges += QString(" %1%2%").arg(c.reverse ? "-" : "").arg(c.speed * 100, 0, 'f', 0);
    if (c.ramped()) badges += tr(" ramp");
    if (!c.effects.empty()) badges += " fx";
    if (!c.takes.empty()) badges += tr(" take %1/%2").arg(c.take + 1).arg(c.takes.size());  // an audition
    if (!c.channels.empty() && row.ref.kind == TrackKind::Audio)  // the source channels it plays, unless its name says
        if (const MediaItem* m = proj.findMedia(c.mediaId)) {
            const std::string label = channelsLabel(*m, c.channels);
            if (c.name.find(label) == std::string::npos) badges += QStringLiteral(" ") + QString::fromStdString(label);
        }
    if (!c.role.empty() && row.ref.kind == TrackKind::Audio && state_->sequence())  // its audio role, and if it is muted
        badges.prepend(QStringLiteral(" ") + QString::fromStdString(c.role) +
                       (edit::roleMuted(*state_->sequence(), c.role) ? tr(" (muted)") : QString()));
    if (showDurations_ && state_->sequence())  // Resolve 21.1's clip durations view option
        badges += QStringLiteral("  ") + durationString(state_->sequence(), c.duration);
    QFont f = p.font();
    f.setPointSize(8);
    p.setFont(f);
    p.setPen(theme::kText);
    QRect nameR = r.adjusted(5, 1, -4, 0);
    nameR.setHeight(kNameStrip - 2);
    QString name = QString::fromStdString(c.name).replace('\n', ' ');  // a title's lines on one
    if (const Sequence* mc = multicamSequence(proj, c)) {
        // Multicam: the angle (or audio source) this part plays.
        if (row.ref.kind == TrackKind::Video) {
            const int a = std::clamp(c.angle, 0, std::max(0, int(mc->videoTracks.size()) - 1));
            name = QStringLiteral("[%1] %2").arg(a + 1).arg(mc->videoTracks.empty() ? QString() : QString::fromStdString(mc->videoTracks[size_t(a)].name));
        } else if (c.audioAngle >= 0 && c.audioAngle < int(mc->audioTracks.size())) {
            name = QStringLiteral("[%1] %2").arg(QString::fromStdString(mc->audioTracks[size_t(c.audioAngle)].name), name);
        }
    }
    if (const double off = syncOffsetOf(c.id); off != 0) {
        // Out of sync: the frames it is off by in a red box at the head of the name.
        const double a = std::fabs(off);
        const QString text = QStringLiteral("%1%2").arg(off > 0 ? "+" : "-").arg(a, 0, 'f', std::fabs(a - std::round(a)) < 0.05 ? 0 : 1);
        const int w = p.fontMetrics().horizontalAdvance(text) + 6;
        if (nameR.width() > w + 10) {
            const QRect box(nameR.left(), nameR.top() + 1, w, nameR.height() - 1);
            p.fillRect(box, QColor(0xd0, 0x20, 0x20));
            p.setPen(Qt::white);
            p.drawText(box, Qt::AlignCenter, text);
            p.setPen(theme::kText);
            nameR.setLeft(box.right() + 4);
        }
    }
    if (!badges.isEmpty()) {
        int bw = p.fontMetrics().horizontalAdvance(badges);
        if (nameR.width() > bw + 30) {
            p.setPen(theme::kSnap);
            p.drawText(nameR, Qt::AlignRight | Qt::AlignVCenter, badges);
            nameR.setRight(nameR.right() - bw - 4);
            p.setPen(theme::kText);
        }
    }
    p.drawText(nameR, Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(name, Qt::ElideRight, nameR.width()));
    if (c.linkGroup == 0 && row.ref.kind == TrackKind::Video && proj.findMedia(c.mediaId) &&
        proj.findMedia(c.mediaId)->hasAudio && !c.isGenerator()) {
        // Unlinked A/V indicator.
        p.setPen(theme::kPlayhead);
        p.drawText(r.adjusted(0, 1, -4, 0), Qt::AlignRight | Qt::AlignTop, QString());
    }
    // Keyframe markers along the bottom edge.
    if (r.width() > 24) {
        std::set<FrameTime> keys;
        auto collect = [&keys](const Effect& e) {
            for (const auto& [n, param] : e.params)
                for (const auto& k : param.keys) keys.insert(k.t);
        };
        collect(c.motion);
        collect(c.audio);
        collect(c.generator);
        for (const auto& e : c.effects) collect(e);
        p.setPen(Qt::NoPen);
        p.setBrush(sel ? theme::kSnap : QColor(255, 255, 255, 150));
        int y = r.bottom() - 5;
        for (FrameTime k : keys) {
            if (k < 0 || k >= c.duration) continue;
            int x = xForFrame(c.start + k);
            QPolygon d;
            d << QPoint(x, y - 3) << QPoint(x + 3, y) << QPoint(x, y + 3) << QPoint(x - 3, y);
            p.drawPolygon(d);
        }
    }
    // Clip markers: small flags hanging from the top edge, where the clip shows their moment.
    for (const Marker& m : c.markers) {
        const FrameTime f = c.markerFrame(m);
        if (f < 0) continue;
        const int x = xForFrame(f);
        QColor col = theme::labelColor(m.color);
        if (!col.isValid()) col = m.chapter ? QColor(255, 149, 0) : QColor(126, 211, 33);
        QPolygon flag;
        flag << QPoint(x - 4, r.top() + 1) << QPoint(x + 4, r.top() + 1) << QPoint(x + 4, r.top() + 5) << QPoint(x, r.top() + 9)
             << QPoint(x - 4, r.top() + 5);
        p.setPen(QPen(QColor(0, 0, 0, 150), 1));
        p.setBrush(col);
        p.drawPolygon(flag);
        if (m.duration > 0) p.fillRect(QRect(x, r.top() + 1, std::max(1, xForFrame(f + m.duration) - x), 2), col);
    }
    p.restore();
    if (sel) {
        p.setPen(QPen(theme::kSelection, 2));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r.adjusted(1, 1, -1, -1), 3, 3);
    } else {
        p.setPen(QPen(base.darker(150), 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r, 3, 3);
    }
}

// ---------------------------------------------------------------------------
// Lines over clips: volume on audio clips, opacity on video clips

void TimelineWidget::setShowVolumeLines(bool on) {
    showVolume_ = on;
    viewport()->update();
}

void TimelineWidget::setTrimEdit(Id outgoing, Id incoming, int side) {
    trimOut_ = outgoing, trimIn_ = incoming, trimSide_ = side;
    viewport()->update();
}

void TimelineWidget::clearTrimEdit() {
    trimSide_ = -1;
    viewport()->update();
}

void TimelineWidget::setShowClipDurations(bool on) {
    showDurations_ = on;
    viewport()->update();
}

void TimelineWidget::setNormalizeWaveforms(bool on) {
    normalizeWaves_ = on;
    clipPeaks_.clear();
    viewport()->update();
}

double TimelineWidget::waveformScale(const Clip& c) const {
    if (!normalizeWaves_) return std::pow(10.0, c.audio.p("gain_db", 0, 0) / 20.0);
    const Sequence* s = state_->sequence();
    const MediaItem* m = state_->project().findMedia(c.mediaId);
    if (!s || !m) return 0;
    if (auto it = clipPeaks_.find(c.id); it != clipPeaks_.end()) return it->second > 0 ? 1.0 / it->second : 0;
    const PeaksPtr pk = MediaPool::instance().peaksIfReady(audioKey(m->path, c.channels));
    if (!pk || pk->minmax.empty()) return 0;  // not cached: tried again once the peaks are read
    // The loudest sample over the stretch of source the clip plays.
    const double fps = s->fpsValue(), perBucket = pk->samplesPerBucket;
    double a = c.sourceFrameAt(c.start) / fps * pk->sampleRate / perBucket, b = c.sourceFrameAt(c.end() - 1) / fps * pk->sampleRate / perBucket;
    if (a > b) std::swap(a, b);
    const size_t buckets = pk->minmax.size() / 2, first = size_t(std::max(0.0, a)), last = std::min(buckets, size_t(std::max(0.0, b)) + 2);
    float peak = 0;
    for (size_t i = first; i < last; ++i) peak = std::max({peak, std::fabs(pk->minmax[i * 2]), std::fabs(pk->minmax[i * 2 + 1])});
    clipPeaks_[c.id] = peak;
    return peak > 0 ? 1.0 / peak : 0;
}

void TimelineWidget::setShowDuplicateFrames(bool on) {
    showDuplicates_ = on;
    duplicatesDirty_ = true;
    viewport()->update();
}

const std::vector<edit::DuplicateSpan>& TimelineWidget::duplicateSpans(Id clip) const {
    static const std::vector<edit::DuplicateSpan> none;
    if (duplicatesDirty_) {
        duplicates_ = state_->sequence() ? edit::duplicateFrames(*state_->sequence()) : decltype(duplicates_){};
        duplicatesDirty_ = false;
    }
    const auto it = duplicates_.find(clip);
    return it == duplicates_.end() ? none : it->second;
}

bool TimelineWidget::isThroughEdit(Id clip) const {
    if (throughDirty_) {
        through_ = state_->sequence() ? edit::throughEdits(*state_->sequence()) : std::vector<Id>{};
        std::sort(through_.begin(), through_.end());
        throughDirty_ = false;
    }
    return std::binary_search(through_.begin(), through_.end(), clip);
}

double TimelineWidget::syncOffsetOf(Id clip) const {
    if (syncDirty_) {
        sync_.clear();
        if (state_->sequence())
            for (const edit::SyncOffset& o : edit::syncOffsets(*state_->sequence())) sync_[o.clip] = o.frames;
        syncDirty_ = false;
    }
    const auto it = sync_.find(clip);
    return it == sync_.end() ? 0 : it->second;
}

void TimelineWidget::setShowTrackAutomation(bool on) {
    showTrackAuto_ = on;
    viewport()->update();
}

// A track's volume lane, on the same scale as clip volume lines.
const TimelineWidget::Lane& TimelineWidget::trackVolumeLane() {
    static const Lane lane{nullptr, "volume", 0.0, kGainLineMinDb, kGainLineMaxDb, true};
    return lane;
}

namespace {
double trackLaneValue(const Track& t, FrameTime f) { return t.volumeAuto.animated() ? t.volumeAuto.at(f) : t.volumeDb; }
}  // namespace

QRect TimelineWidget::trackLaneBand(const Row& row) const {
    const QRect band(kHeaderW + 1, row.y + 5, viewport()->width() - kHeaderW - 2, row.h - 11);
    return band.height() >= 8 ? band : QRect();
}

QPoint TimelineWidget::trackLanePoint(int index, FrameTime f) const {
    const Sequence* s = state_->sequence();
    if (!showTrackAuto_ || !s || index < 0 || index >= int(s->audioTracks.size())) return {-1, -1};
    for (const Row& row : rows())
        if (row.ref == TrackRef{TrackKind::Audio, index}) {
            const QRect band = trackLaneBand(row);
            if (band.isNull()) return {-1, -1};
            return {xForFrame(f), laneY(trackVolumeLane(), band, trackLaneValue(s->audioTracks[size_t(index)], f))};
        }
    return {-1, -1};
}

std::optional<TimelineWidget::TrackLaneHit> TimelineWidget::trackLaneHit(const QPoint& pos) const {
    const Sequence* s = state_->sequence();
    if (!showTrackAuto_ || !s || pos.x() < kHeaderW) return std::nullopt;
    const auto row = rowAt(pos.y());
    if (!row || row->ref.kind != TrackKind::Audio) return std::nullopt;
    const QRect band = trackLaneBand(*row);
    if (band.isNull()) return std::nullopt;
    const Track& t = s->audioTracks.at(size_t(row->ref.index));
    TrackLaneHit h;
    h.track = row->ref.index;
    for (const Keyframe& k : t.volumeAuto.keys)
        if (std::abs(pos.x() - xForFrame(k.t)) <= 4 && std::abs(pos.y() - laneY(trackVolumeLane(), band, k.v)) <= 4) {
            h.key = h.frame = k.t;
            return h;
        }
    h.frame = std::max<FrameTime>(0, FrameTime(std::floor(frameAtX(pos.x()))));
    h.onLine = std::abs(pos.y() - laneY(trackVolumeLane(), band, trackLaneValue(t, h.frame))) <= 3;
    return h;
}

void TimelineWidget::paintTrackLane(QPainter& p, const Row& row, const Track& t) {
    const QRect band = trackLaneBand(row);
    if (band.isNull()) return;
    const Lane& lane = trackVolumeLane();
    const int x0 = band.left(), x1 = band.right();
    std::vector<int> xs;
    for (int x = x0; x <= x1; x += 2) xs.push_back(x);
    for (const Keyframe& k : t.volumeAuto.keys)
        if (const int kx = xForFrame(k.t); kx > x0 && kx < x1) xs.push_back(kx);
    std::sort(xs.begin(), xs.end());
    QPolygonF line;
    for (int x : xs) line << QPointF(x, laneY(lane, band, trackLaneValue(t, std::max<FrameTime>(0, FrameTime(std::floor(frameAtX(x)))))));
    // Heard in Read, Latch, Touch and the trim modes; dimmed when the mode ignores it, dashed while it is only the fader's
    // level.
    const AutomationMode m = trackAutomation(t);
    const bool heard = automationReads(m);
    QColor col(84, 200, 255, heard ? 230 : 110);
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    QPen pen(col, 1.5);
    if (!t.volumeAuto.animated()) pen.setStyle(Qt::DashLine);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.drawPolyline(line);
    p.setPen(QPen(QColor(0, 0, 0, 160), 1));
    p.setBrush(col);
    for (const Keyframe& k : t.volumeAuto.keys) {
        const QPointF at(xForFrame(k.t), laneY(lane, band, k.v));
        if (at.x() < x0 - 4 || at.x() > x1 + 4) continue;
        QPolygonF d;
        d << at + QPointF(0, -4) << at + QPointF(4, 0) << at + QPointF(0, 4) << at + QPointF(-4, 0);
        p.drawPolygon(d);
    }
    // A trim on it: what is heard, the two together, as a thinner amber line.
    const bool trimmed = heard && (t.volumeTrim.animated() || t.volumeTrim.value != 0);
    if (trimmed) {
        std::vector<int> txs = xs;
        for (const Keyframe& k : t.volumeTrim.keys)
            if (const int kx = xForFrame(k.t); kx > x0 && kx < x1) txs.push_back(kx);
        std::sort(txs.begin(), txs.end());
        QPolygonF heardLine;
        for (int x : txs)
            heardLine << QPointF(x, laneY(lane, band, trackVolumeAt(t, double(std::max<FrameTime>(0, FrameTime(std::floor(frameAtX(x))))))));
        p.setPen(QPen(QColor(255, 190, 70, 220), 1));
        p.setBrush(Qt::NoBrush);
        p.drawPolyline(heardLine);
    }
    p.setPen(col);
    QFont f = p.font();
    f.setPointSize(7);
    p.setFont(f);
    p.drawText(QRect(band.left() + 4, row.y + 1, 160, 12), Qt::AlignLeft | Qt::AlignTop,
               trimmed ? tr("Volume · %1 · trimmed").arg(language::engine(automationModeName(m))) : tr("Volume · %1").arg(language::engine(automationModeName(m))));
    p.restore();
}

bool TimelineWidget::beginTrackLaneDrag(QMouseEvent* e, const TrackLaneHit& h) {
    const bool add = e->modifiers() & (Qt::ControlModifier | Qt::MetaModifier);
    const bool alt = e->modifiers() & Qt::AltModifier;
    const int ti = h.track;
    drag_.track = ti;
    if (h.key >= 0) {
        const FrameTime key = h.key;
        if (alt) {
            state_->edit(tr("Delete Automation Point"), [ti, key](Project&, Sequence& s) {
                return ti < int(s.audioTracks.size()) && s.audioTracks[size_t(ti)].volumeAuto.removeKey(key);
            });
            drag_ = DragState{};
            return true;
        }
        drag_.kind = DragKind::TrackKey;
        drag_.key = key;
        return true;
    }
    if (add) {
        const FrameTime f = h.frame;
        state_->edit(tr("Add Automation Point"), [ti, f](Project&, Sequence& s) {
            if (ti >= int(s.audioTracks.size())) return false;
            Track& t = s.audioTracks[size_t(ti)];
            if (t.volumeAuto.keyAt(f)) return false;
            t.volumeAuto.addKey(f, trackLaneValue(t, f));
            return true;
        });
        drag_.kind = DragKind::TrackKey;
        drag_.key = f;
        return true;
    }
    drag_.kind = DragKind::TrackLine;
    drag_.key = h.frame;
    return true;
}

void TimelineWidget::setShowOpacityLines(bool on) {
    showOpacity_ = on;
    viewport()->update();
}

std::optional<TimelineWidget::Lane> TimelineWidget::laneFor(const Clip&, TrackKind kind) const {
    if (kind == TrackKind::Audio) {
        if (!showVolume_ || showTrackAuto_) return std::nullopt;
        return Lane{&Clip::audio, "gain_db", 0.0, kGainLineMinDb, kGainLineMaxDb, true};
    }
    if (!showOpacity_) return std::nullopt;
    return Lane{&Clip::motion, "opacity", 100.0, 0.0, 100.0, false};
}

QRect TimelineWidget::laneBand(const QRect& clipRect) {
    const QRect band = clipRect.adjusted(2, kNameStrip + 3, -2, -4);
    return band.height() >= 10 && band.width() >= 4 ? band : QRect();
}

int TimelineWidget::laneY(const Lane& lane, const QRect& band, double v) {
    const double level = lane.gain ? gainToLevel(v) : std::clamp((v - lane.lo) / (lane.hi - lane.lo), 0.0, 1.0);
    return band.top() + int(std::lround((1.0 - level) * (band.height() - 1)));
}

double TimelineWidget::laneValue(const Lane& lane, const QRect& band, int y) {
    const double level = std::clamp(double(band.bottom() - y) / std::max(1, band.height() - 1), 0.0, 1.0);
    return lane.gain ? levelToGain(level) : lane.lo + level * (lane.hi - lane.lo);
}

bool TimelineWidget::clipRect(Id clip, QRect& r, TrackKind* kind, bool* pinned) const {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    for (const Row& row : rows()) {
        const Track* t = trackAt(*s, row.ref);
        for (const Clip& c : t->clips)
            if (c.id == clip) {
                const int xs = xForFrame(c.start), xe = xForFrame(c.end());
                r = QRect(xs, row.y + 1, std::max(2, xe - xs), row.h - 3);
                if (kind) *kind = row.ref.kind;
                if (pinned) *pinned = row.pinned;
                return true;
            }
    }
    return false;
}

std::vector<TrackRef> TimelineWidget::shownTracks() const {
    std::vector<TrackRef> tracks;
    if (state_->sequence())
        for (const Row& row : rows()) tracks.push_back(row.ref);
    return tracks;
}

QRect TimelineWidget::spanBounds(TrackRef track, FrameTime from, FrameTime to) const {
    if (!state_->sequence()) return {};
    for (const Row& row : rows())
        if (row.ref == track) {
            const int xs = xForFrame(from), xe = xForFrame(to);
            return QRect(xs, row.y + 1, std::max(2, xe - xs), row.h - 3);
        }
    return {};
}

bool TimelineWidget::laneOf(Id clip, Lane& lane, QRect& band) const {
    QRect r;
    TrackKind kind;
    const Clip* c = state_->sequence() ? edit::clipById(*state_->sequence(), clip) : nullptr;
    if (!c || !clipRect(clip, r, &kind)) return false;
    const auto l = laneFor(*c, kind);
    if (!l) return false;
    lane = *l;
    band = laneBand(r);
    return !band.isNull();
}

QRect TimelineWidget::captionRect(Id track, int index) const {
    const Sequence* s = state_->sequence();
    if (!s) return {};
    int y = scrollTop();
    for (const CaptionTrack& ct : s->captionTracks) {
        if (ct.id == track && index >= 0 && size_t(index) < ct.captions.size()) {
            const int xs = xForFrame(ct.captions[size_t(index)].start), xe = xForFrame(ct.captions[size_t(index)].end);
            return QRect(xs, y + 2, std::max(2, xe - xs), kCaptionH - 5);
        }
        y += kCaptionH;
    }
    return {};
}

QRect TimelineWidget::lineBand(Id clip) const {
    Lane lane{};
    QRect band;
    return laneOf(clip, lane, band) ? band : QRect();
}

int TimelineWidget::lineY(Id clip, FrameTime local) const {
    Lane lane{};
    QRect band;
    const Clip* c = state_->sequence() ? edit::clipById(*state_->sequence(), clip) : nullptr;
    if (!c || !laneOf(clip, lane, band)) return -1;
    return laneY(lane, band, laneAt(*c, lane, local));
}

std::optional<TimelineWidget::LaneHit> TimelineWidget::laneHit(const QPoint& pos) const {
    if (!showOpacity_ && (!showVolume_ || showTrackAuto_)) return std::nullopt;
    const Sequence* s = state_->sequence();
    const auto row = rowAt(pos.y());
    if (!s || !row || pos.x() < kHeaderW) return std::nullopt;
    if (row->ref.kind == TrackKind::Video ? !showOpacity_ : (!showVolume_ || showTrackAuto_)) return std::nullopt;
    const Track* t = trackAt(*s, row->ref);
    const int minLaneX = pos.x() - 4, maxLaneX = pos.x() + 4;
    auto clip = std::partition_point(t->clips.begin(), t->clips.end(),
                                     [&](const Clip& c) { return xForFrame(c.end()) < minLaneX; });
    for (; clip != t->clips.end(); ++clip) {
        const Clip& c = *clip;
        const int xs = xForFrame(c.start), xe = xForFrame(c.end());
        if (xs > maxLaneX) break;
        if (pos.x() < xs - 4 || pos.x() > xe + 4) continue;
        const auto lane = laneFor(c, row->ref.kind);
        if (!lane) continue;
        const QRect band = laneBand(QRect(xs, row->y + 1, std::max(2, xe - xs), row->h - 3));
        if (band.isNull() || pos.y() < band.top() - 5 || pos.y() > band.bottom() + 5) continue;
        LaneHit h;
        h.clip = c.id;
        h.lane = *lane;
        if (const Param* prm = laneParam(c, *lane))
            for (const Keyframe& k : prm->keys) {
                if (k.t < 0 || k.t >= c.duration) continue;
                if (std::abs(pos.x() - xForFrame(c.start + k.t)) <= 4 && std::abs(pos.y() - laneY(*lane, band, k.v)) <= 4) {
                    h.key = h.local = k.t;
                    return h;
                }
            }
        if (pos.x() < xs || pos.x() >= xe) continue;
        h.local = std::clamp<FrameTime>(FrameTime(std::floor(frameAtX(pos.x()))) - c.start, 0, c.duration - 1);
        h.onLine = std::abs(pos.y() - laneY(*lane, band, laneAt(c, *lane, h.local))) <= 3;
        if (h.onLine) return h;
    }
    return std::nullopt;
}

void TimelineWidget::paintLane(QPainter& p, const Clip& c, TrackKind kind, const QRect& r) {
    const auto lane = laneFor(c, kind);
    if (!lane) return;
    const QRect band = laneBand(r);
    if (band.isNull()) return;
    const Param* found = laneParam(c, *lane);
    const Param prm = found ? *found : Param(lane->def);
    const int x0 = std::max(r.left(), kHeaderW), x1 = std::min(r.right(), viewport()->width());
    if (x1 <= x0) return;
    // Sample the curve every two pixels and at each key.
    std::vector<int> xs;
    for (int x = x0; x <= x1; x += 2) xs.push_back(x);
    for (const Keyframe& k : prm.keys)
        if (const int kx = xForFrame(c.start + k.t); kx > x0 && kx < x1) xs.push_back(kx);
    std::sort(xs.begin(), xs.end());
    QPolygonF line;
    for (int x : xs) {
        const FrameTime t = std::clamp<FrameTime>(FrameTime(std::floor(frameAtX(x))) - c.start, 0, c.duration - 1);
        line << QPointF(x, laneY(*lane, band, prm.at(t)));
    }
    const bool sel = state_->isSelected(c.id);
    const QColor col = sel ? QColor(255, 222, 96) : QColor(236, 200, 92, 210);
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(col, 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawPolyline(line);
    p.setPen(QPen(QColor(0, 0, 0, 160), 1));
    p.setBrush(col);
    for (const Keyframe& k : prm.keys) {
        if (k.t < 0 || k.t >= c.duration) continue;
        const QPointF at(xForFrame(c.start + k.t), laneY(*lane, band, k.v));
        QPolygonF d;
        d << at + QPointF(0, -4) << at + QPointF(4, 0) << at + QPointF(0, 4) << at + QPointF(-4, 0);
        p.drawPolygon(d);
    }
    p.restore();
}

bool TimelineWidget::beginLaneDrag(QMouseEvent* e, const LaneHit& h) {
    const bool add = e->modifiers() & (Qt::ControlModifier | Qt::MetaModifier);
    const bool alt = e->modifiers() & Qt::AltModifier;
    const Id id = h.clip;
    const Lane lane = h.lane;
    if (!state_->isSelected(id)) state_->setSelection({id}, false);
    drag_.clip = id;
    if (h.key >= 0) {
        const FrameTime key = h.key;
        if (alt) {
            state_->edit(tr("Delete Keyframe"), [id, lane, key](Project&, Sequence& s) {
                Clip* c = edit::clipById(s, id);
                return c && laneParamRef(*c, lane).removeKey(key);
            });
            drag_ = DragState{};
            return true;
        }
        drag_.kind = DragKind::LineKey;
        drag_.key = key;
        return true;
    }
    if (add) {
        // Ctrl/Cmd-click adds a key on the line; dragging on moves it.
        const FrameTime t = h.local;
        state_->edit(tr("Add Keyframe"), [id, lane, t](Project&, Sequence& s) {
            Clip* c = edit::clipById(s, id);
            if (!c) return false;
            Param& prm = laneParamRef(*c, lane);
            if (prm.keyAt(t)) return false;
            Interp interp = Interp::Linear;
            for (const Keyframe& k : prm.keys)
                if (k.t < t) interp = k.interp;
            prm.addKey(t, prm.at(t), interp);
            return true;
        });
        drag_.kind = DragKind::LineKey;
        drag_.key = t;
        return true;
    }
    drag_.kind = DragKind::Line;
    drag_.key = h.local;
    return true;
}

void TimelineWidget::laneMenu(QMenu& menu, const LaneHit& h) {
    const Id id = h.clip;
    const Lane lane = h.lane;
    const FrameTime key = h.key;
    const Clip* c = edit::clipById(*state_->sequence(), id);
    const Param* prm = c ? laneParam(*c, lane) : nullptr;
    const Keyframe* k = prm ? prm->keyAt(key) : nullptr;
    if (!k) return;
    menu.addAction(tr("Delete Keyframe"), this, [this, id, lane, key] {
        state_->edit(tr("Delete Keyframe"), [id, lane, key](Project&, Sequence& s) {
            Clip* c = edit::clipById(s, id);
            return c && laneParamRef(*c, lane).removeKey(key);
        });
    })->setObjectName(QStringLiteral("deleteKeyframe"));
    menu.addSeparator();
    const std::pair<Interp, QString> kinds[] = {{Interp::Linear, tr("Linear")},
                                                {Interp::Hold, tr("Hold")},
                                                {Interp::Smooth, tr("Smooth (Ease In and Out)")},
                                                {Interp::Bezier, tr("Bezier")}};
    auto setInterp = [this, id, lane, key](Interp interp) {
        state_->edit(tr("Keyframe Interpolation"), [id, lane, key, interp](Project&, Sequence& s) {
            Clip* c = edit::clipById(s, id);
            if (!c) return false;
            for (Keyframe& k : laneParamRef(*c, lane).keys)
                if (k.t == key && k.interp != interp) {
                    k.interp = interp;
                    return true;
                }
            return false;
        });
    };
    for (const auto& [interp, name] : kinds) {
        QAction* a = menu.addAction(name, this, [setInterp, interp = interp] { setInterp(interp); });
        a->setCheckable(true);
        a->setChecked(k->interp == interp);
        a->setData(int(interp));
    }
    // The easing curves, as the Keyframes panel offers them.
    QMenu* curves = menu.addMenu(tr("Easing Curve"));
    for (int family = 0; family < 7; ++family) {
        QMenu* m = curves->addMenu(KeyframePanel::easingFamilyName(family));
        const QString forms[] = {tr("In"), tr("Out"), tr("In and Out")};
        for (int form = 0; form < 3; ++form) {
            const Interp interp = Interp(int(Interp::ExpoIn) + family * 3 + form);
            QAction* a = m->addAction(forms[form], this, [setInterp, interp] { setInterp(interp); });
            a->setCheckable(true);
            a->setChecked(k->interp == interp);
            a->setData(int(interp));
            a->setObjectName(QString::fromLatin1(interpName(interp)));
        }
    }
}

void TimelineWidget::paintThumbnails(QPainter& p, const Clip& c, const QRect& body) {
    const Project& proj = state_->project();
    const Sequence* s = state_->sequence();
    const MediaItem* m = proj.findMedia(c.mediaId);
    if (!m || !s || body.height() < 16) return;
    if (m->kind != MediaKind::Video && m->kind != MediaKind::Image) return;
    int th = body.height() - 2;
    double aspect = (m->width > 0 && m->height > 0) ? double(m->width) / m->height : 16.0 / 9.0;
    int tw = std::max(8, int(th * aspect));
    double fps = s->fpsValue();
    QString path = QString::fromStdString(m->path);
    int left = std::max(body.left(), kHeaderW - tw), right = std::min(body.right(), viewport()->width());
    // Tile thumbnails from the clip start; each shows the source frame at its left edge.
    int first = std::max(0, (left - body.left()) / tw);
    for (int i = first;; ++i) {
        int x = body.left() + i * tw;
        if (x > right) break;
        if (!painting_.intersects(QRect(x, body.top() + 1, tw, th))) {
            if (m->kind == MediaKind::Image) break;
            continue;
        }
        FrameTime tl = c.start + FrameTime(double(i * tw) / ppf_);
        double sec = m->kind == MediaKind::Image ? 0.0 : std::clamp(c.sourceFrameAt(tl) / fps, 0.0, std::max(0.0, m->duration - 0.05));
        double quantum = std::max(1.0 / fps, double(tw) / ppf_ / fps);
        QImage img = ThumbnailCache::instance().get(path, sec, tw, th, quantum, mediaColorSpace(*m).id);
        if (!img.isNull()) p.drawImage(QRect(x, body.top() + 1, tw, th), img);
        else p.fillRect(QRect(x, body.top() + 1, tw - 1, th), QColor(0, 0, 0, 40));
        if (m->kind == MediaKind::Image) break;
    }
}

void TimelineWidget::paintWaveform(QPainter& p, const Clip& c, const QRect& r, const QColor& col) {
    const Project& proj = state_->project();
    const Sequence* s = state_->sequence();
    const MediaItem* m = proj.findMedia(c.mediaId);
    if (!m || !s || r.height() < 6 || !m->hasAudio || m->kind == MediaKind::Sequence) return;
    PeaksPtr pk = MediaPool::instance().peaksIfReady(audioKey(m->path, c.channels));
    if (!pk || pk->minmax.empty()) {
        p.setPen(QColor(255, 255, 255, 60));
        p.drawLine(r.left(), r.center().y(), r.right(), r.center().y());
        return;
    }
    const double fps = s->fpsValue();
    const double rate = pk->sampleRate;
    const size_t buckets = pk->minmax.size() / 2;
    int x0 = std::max(r.left(), kHeaderW), x1 = std::min(r.right(), viewport()->width());
    const double gain = waveformScale(c);
    double mid = r.center().y(), half = r.height() / 2.0;
    // Warp markers move the sound within the clip: drawn where it plays.
    const Effect* elastic = elasticEffectOf(c);
    const DialogueWarp warp = elastic && elastic->enabled ? dialogueWarpFromString(elastic->s("points")) : DialogueWarp{};
    const double offset = elasticOffsetOf(c);
    p.setPen(col);
    for (int x = x0; x <= x1; ++x) {
        if (!painting_.intersects(QRect(x, r.top(), 1, r.height()))) continue;
        double fA = frameAtX(x), fB = frameAtX(x + 1);
        if (fB <= c.start || fA >= c.end()) continue;
        double sA = c.sourceFrameAt(FrameTime(std::floor(fA))) / fps * rate;
        double sB = c.sourceFrameAt(FrameTime(std::floor(fB))) / fps * rate;
        if (!warp.empty()) {
            sA = (dialogueWarpAt(warp, elasticSecondsAtX(c, x)) + offset) * rate;
            sB = (dialogueWarpAt(warp, elasticSecondsAtX(c, x + 1)) + offset) * rate;
        }
        if (sB < sA) std::swap(sA, sB);
        size_t bA = size_t(std::max(0.0, sA / pk->samplesPerBucket));
        size_t bB = size_t(std::max(0.0, sB / pk->samplesPerBucket)) + 1;
        if (bA >= buckets) continue;
        bB = std::min(bB, buckets);
        float lo = 0, hi = 0;
        for (size_t b = bA; b < bB; ++b) {
            lo = std::min(lo, pk->minmax[b * 2]);
            hi = std::max(hi, pk->minmax[b * 2 + 1]);
        }
        int y1 = int(mid - std::min(1.0, hi * gain) * half), y2 = int(mid - std::max(-1.0, lo * gain) * half);
        p.drawLine(x, y1, x, std::max(y1, y2));
    }
}

QRect TimelineWidget::liveTakeRectOn(const LiveTake& take, int audioTrack) const {
    for (const Row& r : rows())
        if (r.ref == TrackRef{TrackKind::Audio, audioTrack}) return liveTakeRect(take, QRect(kHeaderW, r.y + 2, viewport()->width() - kHeaderW, r.h - 5));
    return {};
}

QRect TimelineWidget::liveTakeRect(const LiveTake& take, const QRect& row) const {
    qint64 first = 0;
    FrameTime from = 0;
    take.pass(first, from);
    const double frames = double(take.frames - first) / std::max(1, take.rate) * take.fps;
    const int xs = xForFrame(from), xe = kHeaderW + int(std::lround((double(from) + frames) * ppf_)) - horizontalScrollBar()->value();
    return QRect(xs, row.top(), std::max(2, xe - xs), row.height());
}

std::pair<float, float> TimelineWidget::liveTakeLevelAt(const LiveTake& take, size_t track, double frame) const {
    // The take's lowest and highest sample over the timeline frame `frame` (one frame long), as it is drawn.
    qint64 first = 0;
    FrameTime from = 0;
    take.pass(first, from);
    if (track >= take.peaks.size()) return {0.0f, 0.0f};
    const Peaks& pk = take.peaks[track];
    const double perFrame = double(take.rate) / take.fps;
    const double sA = double(first) + (frame - double(from)) * perFrame, sB = sA + perFrame;
    if (sB <= double(first) || sA >= double(take.frames)) return {0.0f, 0.0f};
    const size_t buckets = pk.minmax.size() / 2;
    size_t bA = size_t(std::max(0.0, sA / pk.samplesPerBucket)), bB = std::min(buckets, size_t(std::max(0.0, sB / pk.samplesPerBucket)) + 1);
    float lo = 0, hi = 0;
    for (size_t b = bA; b < bB; ++b) {
        lo = std::min(lo, pk.minmax[b * 2]);
        hi = std::max(hi, pk.minmax[b * 2 + 1]);
    }
    return {lo, hi};
}

void TimelineWidget::paintLiveTake(QPainter& p, const LiveTake& take, size_t track, const QRect& row) {
    const QRect r = liveTakeRect(take, row);
    if (r.height() < 6 || track >= take.peaks.size()) return;
    p.setPen(QPen(QColor(0xe0, 0x4a, 0x4a), 1));
    p.setBrush(QColor(0xc0, 0x30, 0x30, 110));
    p.drawRoundedRect(r, 3, 3);
    qint64 first = 0;
    FrameTime from = 0;
    take.pass(first, from);
    const Peaks& pk = take.peaks[track];
    const size_t buckets = pk.minmax.size() / 2;
    const double perFrame = double(take.rate) / take.fps;
    const double mid = r.center().y(), half = r.height() / 2.0 - 1;
    p.setPen(QColor(255, 225, 225));
    for (int x = std::max(r.left(), kHeaderW); x <= std::min(r.right(), viewport()->width()); ++x) {
        const double sA = double(first) + (frameAtX(x) - double(from)) * perFrame, sB = double(first) + (frameAtX(x + 1) - double(from)) * perFrame;
        if (sB <= double(first) || sA >= double(take.frames)) continue;
        const size_t bA = size_t(std::max(0.0, sA / pk.samplesPerBucket));
        const size_t bB = std::min(buckets, size_t(std::max(0.0, sB / pk.samplesPerBucket)) + 1);
        float lo = 0, hi = 0;
        for (size_t b = bA; b < bB; ++b) {
            lo = std::min(lo, pk.minmax[b * 2]);
            hi = std::max(hi, pk.minmax[b * 2 + 1]);
        }
        const int y1 = int(mid - std::min(1.0f, hi) * half), y2 = int(mid - std::max(-1.0f, lo) * half);
        p.drawLine(x, y1, x, std::max(y1, y2));
    }
}

void TimelineWidget::paintElastic(QPainter& p, const Clip& c, const QRect& r) {
    const Effect* elastic = elasticEffectOf(c);
    const Effect* pitchFx = pitchContourOf(c);
    const bool pitched = showPitch_ && (elastic || pitchFx || state_->isSelected(c.id));
    if ((!elastic && !pitched) || r.height() < 6) return;
    const Sequence* s = state_->sequence();
    if (!s) return;
    p.save();
    if (elastic) {
        const DialogueWarp warp = dialogueWarpFromString(elastic->s("points"));
        // Each stretch between markers: warm where it is slowed, cool where it is sped up, deeper the further.
        for (size_t i = 0; i + 1 < warp.size(); ++i) {
            const double rate = (warp[i + 1].w - warp[i].w) / (warp[i + 1].u - warp[i].u);
            if (std::fabs(rate - 1) < 0.005) continue;
            const int xa = int(std::lround(xForElasticSeconds(c, warp[i].u))), xb = int(std::lround(xForElasticSeconds(c, warp[i + 1].u)));
            const int alpha = int(std::clamp(std::fabs(std::log2(rate)) * 300, 25.0, 110.0));
            p.fillRect(QRect(xa, r.bottom() - 3, std::max(1, xb - xa), 4), rate < 1 ? QColor(255, 150, 60, alpha + 100) : QColor(80, 170, 255, alpha + 100));
            p.fillRect(QRect(xa, r.top(), std::max(1, xb - xa), r.height() - 4), rate < 1 ? QColor(255, 150, 60, alpha / 3) : QColor(80, 170, 255, alpha / 3));
        }
        for (const AlignPoint& pt : warp) {
            const int x = int(std::lround(xForElasticSeconds(c, pt.u)));
            if (x < r.left() || x > r.right()) continue;  // the anchors at the clip's ends
            const bool moved = std::fabs(pt.u - pt.w) > 1e-4;
            const QColor col = moved ? QColor(255, 196, 70) : QColor(235, 235, 235, 200);
            p.setPen(QPen(col, 1));
            p.drawLine(x, r.top(), x, r.bottom());
            p.setPen(Qt::NoPen);
            p.setBrush(col);
            p.drawPolygon(QPolygon({QPoint(x - 4, r.top()), QPoint(x + 4, r.top()), QPoint(x, r.top() + 5)}));
        }
    }
    if (pitched) {
        if (auto curve = pitch_->curve(state_->project(), *s, c, drag_.kind != DragKind::WarpMarker); curve && !curve->track.f0.empty()) {
            // The pitch on a semitone scale fitted to the clip's own range.
            const PitchTrack& tr = curve->track;
            double lo = 1e9, hi = -1e9;
            for (size_t i = 0; i < tr.f0.size(); ++i)
                for (double f : {tr.f0[i], curve->edited.size() > i ? curve->edited[i] : 0.0})
                    if (f > 0) lo = std::min(lo, std::log2(f)), hi = std::max(hi, std::log2(f));
            if (hi >= lo) {
                lo -= 1.0 / 12, hi += 1.0 / 12;
                const double offset = elasticOffsetOf(c);
                auto yOf = [&](double f) { return r.bottom() - 2 - (std::log2(f) - lo) / (hi - lo) * (r.height() - 6); };
                auto draw = [&](const std::vector<double>& f0, const QColor& col, double width) {
                    p.setPen(QPen(col, width));
                    QPolygonF line;
                    auto flush = [&] {
                        if (line.size() > 1) p.drawPolyline(line);
                        line.clear();
                    };
                    for (size_t i = 0; i < f0.size(); ++i) {
                        if (f0[i] <= 0) {
                            flush();
                            continue;
                        }
                        const double source = tr.start + double(i) * tr.hop;
                        const double x = xForElasticSeconds(c, source - offset);
                        if (x < r.left() - 2 || x > r.right() + 2) {
                            flush();
                            continue;
                        }
                        line << QPointF(x, yOf(f0[i]));
                    }
                    flush();
                };
                p.setRenderHint(QPainter::Antialiasing, true);
                const bool edited = curve->edited != tr.f0;
                draw(tr.f0, edited ? QColor(255, 255, 255, 90) : QColor(120, 255, 200, 220), 1.0);
                if (edited) draw(curve->edited, QColor(120, 255, 200, 230), 1.6);
            }
        }
    }
    p.restore();
}

void TimelineWidget::setIntelligibilityLane(std::vector<IntelligibilitySpan> spans, bool stale) {
    if (spans == intelligibility_ && stale == intelligibilityStale_) return;  // (asked at every step of the playhead)
    intelligibility_ = std::move(spans);
    intelligibilityStale_ = stale;
    viewport()->update();
}

void TimelineWidget::setLoudnessLane(std::vector<IntelligibilitySpan> spans, bool stale) {
    if (spans == loudnessLane_ && stale == loudnessLaneStale_) return;
    loudnessLane_ = std::move(spans);
    loudnessLaneStale_ = stale;
    viewport()->update();
}

void TimelineWidget::setQualityLane(std::vector<IntelligibilitySpan> spans, bool stale) {
    if (spans == qualityLane_ && stale == qualityLaneStale_) return;
    qualityLane_ = std::move(spans);
    qualityLaneStale_ = stale;
    viewport()->update();
}

void TimelineWidget::setRenderedRanges(std::vector<std::pair<FrameTime, FrameTime>> ranges) {
    if (ranges == rendered_) return;
    rendered_ = std::move(ranges);
    viewport()->update();
}

void TimelineWidget::paintRuler(QPainter& p) {
    const Sequence* s = state_->sequence();
    const int W = viewport()->width();
    p.fillRect(QRect(0, 0, W, kRulerH), theme::kPanelAlt);
    p.setPen(theme::kBorder);
    p.drawLine(0, kRulerH - 1, W, kRulerH - 1);
    // Corner: timecode of the playhead.
    p.setFont(theme::monoFont(11));
    p.setPen(theme::kAccent);
    p.drawText(QRect(8, 0, kHeaderW - 8, kRulerH), Qt::AlignVCenter | Qt::AlignLeft, timecodeString(s, state_->playhead()));
    p.save();
    p.setClipRect(QRect(kHeaderW, 0, W - kHeaderW, kRulerH));
    double fps = s->fpsValue();
    // Choose a major tick spacing of at least ~90 px.
    static const double candidates[] = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 18000, 36000, 108000, 216000};
    double majorFrames = candidates[0];
    for (double cand : candidates) {
        double frames = cand <= 15 && cand < fps ? cand : std::round(cand / 30.0 * fps);
        if (cand > 15 || cand >= fps) frames = std::max(1.0, std::round((cand / 30.0) * fps));
        majorFrames = std::max(1.0, frames);
        if (majorFrames * ppf_ >= 90) break;
    }
    double minorFrames = std::max(1.0, majorFrames / 5);
    FrameTime startF = FrameTime(std::floor(frameAtX(kHeaderW) / minorFrames) * minorFrames);
    FrameTime endF = FrameTime(frameAtX(W)) + 1;
    QFont f = theme::monoFont(8);
    p.setFont(f);
    for (double fr = double(std::max<FrameTime>(0, startF)); fr <= double(endF); fr += minorFrames) {
        FrameTime ft = FrameTime(std::llround(fr));
        int x = xForFrame(ft);
        bool major = std::fmod(fr + 0.5, majorFrames) < 1.0;
        p.setPen(major ? theme::kTextDim : theme::kBorder);
        p.drawLine(x, major ? kRulerH - 12 : kRulerH - 6, x, kRulerH - 1);
        if (major) {
            p.setPen(theme::kTextDim);
            p.drawText(x + 3, 12, timecodeString(s, ft));
        }
    }
    // Render bar: rendered previews in green along the foot of the ruler.
    for (const auto& [a, b] : rendered_) {
        const int xa = xForFrame(a), xb = xForFrame(b);
        if (xb < kHeaderW || xa > W) continue;
        p.fillRect(QRect(xa, kRulerH - 3, std::max(1, xb - xa), 2), QColor(63, 185, 80));
    }
    // Intelligibility lane: green, amber and red where the dialogue was measured.
    for (const IntelligibilitySpan& sp : intelligibility_) {
        const int xa = xForFrame(sp.first), xb = xForFrame(sp.end);
        if (xb < kHeaderW || xa > W) continue;
        QColor c = sp.status == 0 ? QColor(63, 185, 80) : sp.status == 1 ? QColor(210, 153, 34) : QColor(248, 81, 73);
        if (intelligibilityStale_) c.setAlpha(90);
        p.fillRect(QRect(xa, kRulerH - 10, std::max(1, xb - xa), 3), c);
    }
    // Loudness lane above it: green within the limits, amber over the target, red over the ceiling.
    for (const IntelligibilitySpan& sp : loudnessLane_) {
        const int xa = xForFrame(sp.first), xb = xForFrame(sp.end);
        if (xb < kHeaderW || xa > W) continue;
        QColor c = sp.status == 0 ? QColor(63, 185, 80) : sp.status == 1 ? QColor(210, 153, 34) : QColor(248, 81, 73);
        if (loudnessLaneStale_) c.setAlpha(90);
        p.fillRect(QRect(xa, kRulerH - 14, std::max(1, xb - xa), 3), c);
    }
    // Encode quality lane above that: green within the limits, amber on the worst frames, red past a limit.
    for (const IntelligibilitySpan& sp : qualityLane_) {
        const int xa = xForFrame(sp.first), xb = xForFrame(sp.end);
        if (xb < kHeaderW || xa > W) continue;
        QColor c = sp.status == 0 ? QColor(63, 185, 80) : sp.status == 1 ? QColor(210, 153, 34) : QColor(248, 81, 73);
        if (qualityLaneStale_) c.setAlpha(90);
        p.fillRect(QRect(xa, kRulerH - 18, std::max(1, xb - xa), 3), c);
    }
    // In/out band.
    if (s->inPoint >= 0 || s->outPoint >= 0) {
        int a = xForFrame(std::max<FrameTime>(0, s->inPoint));
        int b = s->outPoint >= 0 ? xForFrame(s->outPoint + 1) : W;
        p.fillRect(QRect(a, kRulerH - 6, b - a, 5), theme::kAccent);
    }
    // Markers.
    for (const auto& m : s->markers) {
        int x = xForFrame(m.t) + int(std::floor(m.sub * ppf_));  // (between frames: a sync point in the sound)
        QColor col = theme::labelColor(m.color);
        if (!col.isValid()) col = m.chapter ? QColor(255, 149, 0) : theme::kSnap;
        QPolygon poly;
        if (m.chapter)  // a flag: chapter markers stand apart from ordinary ones
            poly << QPoint(x - 1, 12) << QPoint(x + 7, 12) << QPoint(x + 4, 16) << QPoint(x + 7, 20) << QPoint(x + 1, 20) << QPoint(x + 1, 25)
                 << QPoint(x - 1, 25);
        else
            poly << QPoint(x - 5, 14) << QPoint(x + 5, 14) << QPoint(x + 5, 20) << QPoint(x, 25) << QPoint(x - 5, 20);
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawPolygon(poly);
        if (m.duration > 0) p.fillRect(QRect(x, 14, int(m.duration * ppf_), 3), col);
    }
    // Playhead handle.
    int px = xForFrame(state_->playhead());
    QPolygon head;
    head << QPoint(px - 6, 16) << QPoint(px + 6, 16) << QPoint(px + 6, 22) << QPoint(px, kRulerH - 1) << QPoint(px - 6, 22);
    p.setBrush(theme::kPlayhead);
    p.setPen(Qt::NoPen);
    p.drawPolygon(head);
    p.restore();
}

void TimelineWidget::paintHeaders(QPainter& p, const std::vector<Row>& rs, bool band) {
    const Sequence* s = state_->sequence();
    const int H = viewport()->height(), bandBottom = pinnedBandBottom();
    p.save();
    const QRect area = band ? QRect(0, kRulerH, kHeaderW, bandBottom - kRulerH) : QRect(0, bandBottom, kHeaderW, H - bandBottom);
    p.setClipRect(area);
    p.fillRect(area, theme::kPanel);
    QFont f = p.font();
    f.setPointSize(8);
    p.setFont(f);
    auto button = [&](const QRect& r, const QString& text, bool on, const QColor& onColor) {
        p.setPen(QPen(on ? onColor : theme::kBorder, 1));
        p.setBrush(on ? onColor.darker(160) : theme::kPanelAlt);
        p.drawRoundedRect(r, 3, 3);
        p.setPen(on ? Qt::white : theme::kTextDim);
        if (text == QLatin1String("eye")) theme::paintIcon(p, QRectF(r).adjusted(1, 1, -1, -1), "eye", p.pen().color());
        else p.drawText(r, Qt::AlignCenter, text);
    };
    if (!band) {
        int y = scrollTop();
        for (const CaptionTrack& ct : s->captionTracks) {
            QRect hr(0, y, kHeaderW, kCaptionH);
            p.fillRect(hr, theme::kPanelAlt.darker(112));
            p.setPen(QColor(0, 0, 0, 120));
            p.drawLine(0, y + kCaptionH - 1, kHeaderW, y + kCaptionH - 1);
            button(QRect(6, y + 4, 26, kCaptionH - 8), QStringLiteral("CC"), ct.visible, QColor(0xc9, 0xa2, 0x27));
            p.setPen(ct.visible ? theme::kText : theme::kTextDim);
            p.drawText(QRect(38, y, kHeaderW - 44, kCaptionH), Qt::AlignVCenter | Qt::AlignLeft,
                       p.fontMetrics().elidedText(QString::fromStdString(ct.name), Qt::ElideRight, kHeaderW - 44));
            y += kCaptionH;
        }
    }
    for (const Row& r : rs) {
        if (r.pinned != band) continue;
        const Track* t = trackAt(*s, r.ref);
        QRect hr(0, r.y, kHeaderW, r.h);
        p.fillRect(hr, (r.ref.index % 2) ? theme::kPanelAlt : theme::kPanelAlt.darker(106));
        if (!t->folder.empty()) p.fillRect(QRect(0, r.y, 3, r.h), QColor(0xd8, 0xa8, 0x5a));  // in a folder
        if (!t->color.empty()) p.fillRect(QRect(3, r.y, 3, r.h), QColor(QString::fromStdString(t->color)));  // its label colour
        if (t->pinned) p.fillRect(QRect(kHeaderW - 4, r.y, 3, r.h), theme::kAccent);         // pinned
        p.setPen(QColor(0, 0, 0, 120));
        p.drawLine(0, r.y + r.h - 1, kHeaderW, r.y + r.h - 1);
        bool video = r.ref.kind == TrackKind::Video;
        bool target = video ? state_->targetVideoTrack() == r.ref.index : state_->targetAudioTrack() == r.ref.index;
        // (a name too long for the button stands beside it, the button showing which track it is)
        const QString name = QString::fromStdString(t->name);
        const QRect targetR = headerButtonRect(r, HeaderButton::Target), nameR = headerButtonRect(r, HeaderButton::Name);
        const bool beside = p.fontMetrics().horizontalAdvance(name) > targetR.width() - 4;
        button(targetR, beside ? QStringLiteral("%1%2").arg(video ? QLatin1Char('V') : QLatin1Char('A')).arg(r.ref.index + 1) : name, target, theme::kAccent);
        if (beside) p.setPen(theme::kText), p.drawText(nameR, Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(name, Qt::ElideRight, nameR.width()));
        button(headerButtonRect(r, HeaderButton::Lock), QStringLiteral("L"), t->locked, QColor(0xc8, 0x8a, 0x3c));
        if (video) {
            button(headerButtonRect(r, HeaderButton::Visible), t->muted ? QStringLiteral("—") : QStringLiteral("eye"), !t->muted,
                   QColor(0x4a, 0x80, 0xc8));
        } else {
            button(headerButtonRect(r, HeaderButton::Mute), QStringLiteral("M"), t->muted, QColor(0xc8, 0x46, 0x46));
            button(headerButtonRect(r, HeaderButton::Solo), QStringLiteral("S"), t->solo, QColor(0xd8, 0xc2, 0x3a));
        }
        if (r.h >= 36) {
            p.setPen(theme::kTextDim);
            QRect info(8, r.y + r.h - 16, kHeaderW - 16, 14);
            QString detail = video ? tr("Video") : (t->volumeDb != 0 ? tr("%1 dB").arg(t->volumeDb, 0, 'f', 1) : tr("Audio"));
            // Its group, dimmed while the group (or every group) is suspended.
            if (const TrackGroup* g = findTrackGroup(*s, trackGroupOf(*s, *t))) {
                const bool off = g->suspended || s->groupsSuspended;
                detail += QStringLiteral(" · ") + QString::fromStdString(g->name) + (off ? tr(" (suspended)") : QString());
            }
            p.drawText(info, Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(detail, Qt::ElideRight, info.width()));
        }
    }
    for (const FolderRow& f : band ? std::vector<FolderRow>() : folderRows()) {
        paintFolderRow(p, f, true);
        // Its buttons show the state of all its tracks (on when all are).
        bool muted = !f.tracks.empty(), solo = !f.tracks.empty();
        for (int i : f.tracks) {
            const Track* t = trackAt(*s, {f.kind, i});
            muted &= t->muted;
            solo &= t->solo;
        }
        const Row fake{{f.kind, 0}, f.y, f.h};
        if (f.kind == TrackKind::Video) {
            button(headerButtonRect(fake, HeaderButton::Visible), muted ? QStringLiteral("—") : QStringLiteral("eye"), !muted, QColor(0x4a, 0x80, 0xc8));
        } else {
            button(headerButtonRect(fake, HeaderButton::Mute), QStringLiteral("M"), muted, QColor(0xc8, 0x46, 0x46));
            button(headerButtonRect(fake, HeaderButton::Solo), QStringLiteral("S"), solo, QColor(0xd8, 0xc2, 0x3a));
        }
    }
    if (!band) p.fillRect(QRect(0, dividerY(), kHeaderW, kDividerH), QColor(0x14, 0x15, 0x18));
    else p.fillRect(QRect(0, bandBottom - kPinGap, kHeaderW, kPinGap), QColor(0x14, 0x15, 0x18));
    p.setPen(theme::kBorder);
    p.drawLine(kHeaderW - 1, kRulerH, kHeaderW - 1, H);
    p.restore();
}

void TimelineWidget::folderMenu(QMenu& menu, TrackKind kind, const std::string& folder) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    const QString name = QString::fromStdString(folder);
    menu.addAction(edit::folderCollapsed(*s, kind, folder) ? tr("Expand Folder") : tr("Collapse Folder"), this,
                   [this, kind, name] { toggleFolder(kind, name); });
    menu.addAction(tr("Rename Folder..."), this, [this, kind, folder, name] {
        bool ok = false;
        const QString to = QInputDialog::getText(this, tr("Rename Folder"), tr("Folder name:"), QLineEdit::Normal, name, &ok);
        if (!ok || to.trimmed().isEmpty()) return;
        state_->apply(tr("Rename Folder"), [kind, folder, to](Project&, Sequence& sq) {
            return edit::renameFolder(sq, kind, folder, to.trimmed().toStdString());
        });
    });
    // The folder as a whole in a track group: every track in it acts with the group's other tracks.
    {
        QMenu* groups = menu.addMenu(tr("Group"));
        groups->setObjectName(QStringLiteral("folderGroupMenu"));
        const std::string key = groupFolderKey(kind, folder);
        Id current = 0;
        for (const TrackGroup& g : s->trackGroups)
            if (std::find(g.folders.begin(), g.folders.end(), key) != g.folders.end()) current = g.id;
        groups->addAction(tr("New Group of Folder..."), this, [this, kind, folder, name] {
            bool ok = false;
            const QString group = QInputDialog::getText(this, tr("New Track Group"), tr("Group name:"), QLineEdit::Normal, name, &ok);
            if (ok && !group.trimmed().isEmpty())
                state_->apply(tr("New Track Group"), [kind, folder, group](Project& p, Sequence& sq) {
                    return edit::createTrackGroup(p, sq, group.trimmed().toStdString(), {}, {{kind, folder}});
                });
        });
        for (const TrackGroup& g : s->trackGroups) {
            if (g.id == current) continue;
            const Id id = g.id;
            groups->addAction(tr("Add Folder to %1").arg(QString::fromStdString(g.name)), this, [this, id, kind, folder] {
                state_->apply(tr("Add Folder to Group"), [id, kind, folder](Project&, Sequence& sq) { return edit::setGroupFolder(sq, id, kind, folder, true); });
            });
        }
        if (const TrackGroup* g = findTrackGroup(*s, current))
            groups->addAction(tr("Remove Folder from %1").arg(QString::fromStdString(g->name)), this, [this, current, kind, folder] {
                state_->apply(tr("Remove Folder from Group"),
                              [current, kind, folder](Project&, Sequence& sq) { return edit::setGroupFolder(sq, current, kind, folder, false); });
            });
    }
    menu.addAction(tr("Remove Folder (Keep Tracks)"), this, [this, kind, folder] {
        state_->apply(tr("Remove Folder"), [kind, folder](Project&, Sequence& sq) {
            std::vector<TrackRef> refs;
            for (int i : edit::folderTracks(sq, kind, folder)) refs.push_back({kind, i});
            return edit::setTrackFolder(sq, refs, {});
        });
    });
}

// A folder's row: in the header, its arrow and name; across the timeline, a band (with its tracks' clips in outline
// while it is collapsed).
void TimelineWidget::paintFolderRow(QPainter& p, const FolderRow& f, bool header) {
    const Sequence* s = state_->sequence();
    const QColor band(0x33, 0x2c, 0x22);
    if (header) {
        const QRect hr(0, f.y, kHeaderW, f.h);
        p.fillRect(hr, band.lighter(115));
        p.setPen(QColor(0xd8, 0xa8, 0x5a));
        theme::paintIcon(p, QRectF(8, f.y + f.h / 2.0 - 7, 14, 14), f.collapsed ? "next" : "down", p.pen().color());
        p.setPen(theme::kText);
        const QString label = tr("%1 (%2)").arg(QString::fromStdString(f.name)).arg(f.tracks.size());
        p.drawText(QRect(26, f.y, kHeaderW - 30 - 3 * kBtn, f.h), Qt::AlignVCenter | Qt::AlignLeft,
                   p.fontMetrics().elidedText(label, Qt::ElideRight, kHeaderW - 30 - 3 * kBtn));
        p.setPen(QColor(0, 0, 0, 120));
        p.drawLine(0, f.y + f.h - 1, kHeaderW, f.y + f.h - 1);
        return;
    }
    const int W = viewport()->width();
    p.fillRect(QRect(kHeaderW, f.y, W - kHeaderW, f.h), band);
    if (f.collapsed && s)
        for (int i : f.tracks) {
            const auto& clips = trackAt(*s, {f.kind, i})->clips;
            auto clip = std::partition_point(clips.begin(), clips.end(),
                                             [&](const Clip& c) { return xForFrame(c.end()) <= kHeaderW; });
            for (; clip != clips.end(); ++clip) {
                const int rawXs = xForFrame(clip->start);
                if (rawXs >= W) break;
                const int xs = std::max(kHeaderW, rawXs), xe = std::min(W, xForFrame(clip->end()));
                if (xe > xs) p.fillRect(QRect(xs, f.y + 5, xe - xs, f.h - 10), QColor(0xd8, 0xa8, 0x5a, 90));
            }
        }
    p.setPen(QColor(0, 0, 0, 90));
    p.drawLine(kHeaderW, f.y + f.h - 1, W, f.y + f.h - 1);
}

// ---------------------------------------------------------------------------
// Mouse

void TimelineWidget::handleHeaderClick(const Hit& hit) {
    if (!hit.folder.empty()) {
        const TrackKind kind = hit.folderKind;
        const std::string name = hit.folder;
        if (hit.button == HeaderButton::Folder) {
            toggleFolder(kind, QString::fromStdString(name));
            return;
        }
        if (hit.button == HeaderButton::None) return;
        // Mute (or hide) and solo the folder's tracks together: on for all unless all are on already.
        const bool solo = hit.button == HeaderButton::Solo;
        state_->edit(solo ? tr("Solo Folder") : kind == TrackKind::Video ? tr("Toggle Folder Output") : tr("Mute Folder"),
                     [kind, name, solo](Project&, Sequence& s) {
                         const std::vector<int> members = edit::folderTracks(s, kind, name);
                         bool all = true;
                         for (int i : members) all &= solo ? trackAt(s, {kind, i})->solo : trackAt(s, {kind, i})->muted;
                         for (int i : members) (solo ? trackAt(s, {kind, i})->solo : trackAt(s, {kind, i})->muted) = !all;
                         return !members.empty();
                     });
        return;
    }
    if (!hit.track) return;
    TrackRef ref = *hit.track;
    switch (hit.button) {
        case HeaderButton::Target:
            if (ref.kind == TrackKind::Video) state_->setTargetVideoTrack(ref.index);
            else state_->setTargetAudioTrack(ref.index);
            break;
        case HeaderButton::Lock:
            // (With its group's tracks, through the group's lock switch.)
            state_->edit(tr("Lock Track"), [ref](Project&, Sequence& s) { return edit::setTrackLocked(s, ref, !trackAt(s, ref)->locked).ok; });
            break;
        case HeaderButton::Visible:
        case HeaderButton::Mute:
            // (With its group's tracks, through the group's mute switch.)
            state_->edit(ref.kind == TrackKind::Video ? tr("Toggle Track Output") : tr("Mute Track"), [ref](Project&, Sequence& s) {
                return edit::setTrackMuted(s, ref, !trackAt(s, ref)->muted).ok;
            });
            break;
        case HeaderButton::Solo:
            state_->edit(tr("Solo Track"), [ref](Project&, Sequence& s) { return edit::setTrackSoloed(s, ref, !trackAt(s, ref)->solo).ok; });
            break;
        default: break;
    }
}

void TimelineWidget::mousePressEvent(QMouseEvent* e) {
    setFocus();
    hoverPos_ = e->pos();
    const Sequence* s = state_->sequence();
    if (!s) return;
    Hit hit = hitTest(e->pos());
    drag_ = DragState{};
    drag_.pressPos = e->pos();
    drag_.pressFrame = hit.frame;
    drag_.pressTrack = hit.track;
    drag_.hOffsetAtPress = horizontalScrollBar()->value();
    drag_.vOffsetAtPress = verticalScrollBar()->value();

    if (e->button() == Qt::MiddleButton || (e->button() == Qt::LeftButton && tool_ == Tool::Hand)) {
        drag_.kind = DragKind::Pan;
        viewport()->setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (e->button() != Qt::LeftButton) return;
    // A sweep across a take lane gives that stretch of it to the comp (on release); a click on an audition's take
    // plays that take.
    if (const auto lane = takeLaneAt(e->pos())) {
        if (e->pos().x() < kHeaderW) return;
        if (!lane->view.lane) {
            const Id clip = lane->view.clip;
            const int take = lane->view.take;
            state_->apply(tr("Pick Take"), [clip, take](Project& p, Sequence& sq) { return edit::pickGroupTake(p, sq, clip, take); });
            return;
        }
        drag_.kind = DragKind::TakeComp;
        drag_.clip = lane->view.lane;
        drag_.pressTrack = lane->ref;
        drag_.compFrom = lane->view.start, drag_.compEnd = lane->view.end;
        drag_.pressFrame = std::clamp(frameRound(e->pos().x()), lane->view.start, lane->view.end);
        drag_.compTo = drag_.pressFrame;
        return;
    }
    if (hit.kind == HitKind::Header) {
        handleHeaderClick(hit);
        return;
    }
    if (hit.captionTrack) {
        const Id track = hit.captionTrack;
        if (e->pos().x() < kHeaderW) {
            // The CC button shows or hides the track.
            if (e->pos().x() < 34)
                state_->edit(tr("Show Captions"), [track](Project&, Sequence& sq) {
                    for (auto& t : sq.captionTracks)
                        if (t.id == track) t.visible = !t.visible;
                    return true;
                });
            return;
        }
        selectedCaptionTrack_ = track;
        selectedCaption_ = hit.caption;
        drag_.captionTrack = track;
        drag_.caption = hit.caption;
        drag_.kind = hit.kind == HitKind::Caption     ? DragKind::CaptionMove
                     : hit.kind == HitKind::CaptionIn  ? DragKind::CaptionIn
                     : hit.kind == HitKind::CaptionOut ? DragKind::CaptionOut
                                                       : DragKind::None;
        if (hit.caption < 0) state_->setPlayhead(hit.frame);
        viewport()->update();
        return;
    }
    if (hit.kind == HitKind::Ruler) {
        drag_.kind = DragKind::Scrub;
        drag_.started = true;
        FrameTime f = hit.frame;
        if (e->modifiers() & Qt::ShiftModifier) f = snapFrame(f, {});
        state_->setPlayhead(f);
        return;
    }
    // A track's automation line or one of its points.
    if (tool_ == Tool::Select)
        if (const auto th = trackLaneHit(e->pos()); th && (th->key >= 0 || th->onLine))
            if (beginTrackLaneDrag(e, *th)) return;
    // A clip's volume or opacity line, or one of its keyframes (clip edges keep trimming).
    if (tool_ == Tool::Select)
        if (const auto lh = laneHit(e->pos()); lh && (lh->key >= 0 || (lh->onLine && hit.kind == HitKind::ClipBody)))
            if (beginLaneDrag(e, *lh)) return;
    beginDrag(e, hit);
}

void TimelineWidget::beginDrag(QMouseEvent* e, const Hit& hit) {
    const Sequence* s = state_->sequence();
    const bool shift = e->modifiers() & Qt::ShiftModifier;
    const bool ctrl = e->modifiers() & Qt::ControlModifier;
    const bool alt = e->modifiers() & Qt::AltModifier;

    if (tool_ == Tool::Razor && (hit.kind == HitKind::ClipBody || hit.kind == HitKind::ClipIn || hit.kind == HitKind::ClipOut)) {
        FrameTime f = snapFrame(hit.frame, {});
        snapIndicator_ = -1;
        TrackRef t = *hit.track;
        if (shift) state_->apply(tr("Add Edit to All Tracks"), [f](Project& p, Sequence& sq) { return edit::razorAll(p, sq, f); });
        else
            state_->apply(tr("Add Edit"), [f, t](Project& p, Sequence& sq) {
                // The razor cuts linked partners too, and the tracks grouped with this one (core/TrackGroups.h).
                if (!edit::clipAt(sq, t, f)) return edit::Result::fail("No clip here");
                return edit::razorTogether(p, sq, {t}, f);
            });
        return;
    }
    if (hit.kind == HitKind::Transition) {
        state_->selectTransition(hit.transition);
        return;
    }
    if (hit.kind == HitKind::TransitionEdge) {
        state_->selectTransition(hit.transition);
        drag_.kind = DragKind::TransitionEdge;
        drag_.transition = hit.transition;
        drag_.edge = hit.rightEdge ? edit::Edge::Out : edit::Edge::In;
        return;
    }
    if (alt && tool_ == Tool::Select && hit.kind == HitKind::ClipBody && hit.track && hit.track->kind == TrackKind::Audio)
        if (const Clip* c = edit::clipById(*s, hit.clip); c && elasticEffectOf(*c)) {
            // Elastic audio: Alt-drag moves the warp marker under the pointer, or makes one there and moves it;
            // Alt-Shift-click takes a marker off.
            const Id id = c->id;
            const std::optional<double> near = warpMarkerNear(*c, e->pos().x());
            if (shift) {
                if (near) state_->apply(tr("Remove Warp Marker"), [id, at = *near](Project& p, Sequence& sq) { return edit::removeWarpMarker(p, sq, id, at); });
                return;
            }
            if (!state_->isSelected(id)) state_->setSelection({id}, false);
            drag_.kind = DragKind::WarpMarker;
            drag_.clip = id;
            drag_.warpFrom = near ? *near : elasticSecondsAtX(*c, e->pos().x());
            return;
        }
    if (hit.kind == HitKind::ClipBody || hit.kind == HitKind::ClipIn || hit.kind == HitKind::ClipOut) {
        Id id = hit.clip;
        // Selection.
        if (ctrl || shift) {
            std::vector<Id> sel = state_->selectedClips();
            auto group = alt ? std::vector<Id>{id} : edit::expandGroups(*s, {id});
            if (state_->isSelected(id)) {
                for (Id g : group) sel.erase(std::remove(sel.begin(), sel.end(), g), sel.end());
            } else {
                sel.insert(sel.end(), group.begin(), group.end());
            }
            state_->setSelection(sel, false);
            if (hit.kind == HitKind::ClipBody) return;
        } else if (!state_->isSelected(id) || alt) {
            state_->setSelection({id}, !alt);
        }
        drag_.clip = id;
        drag_.unlinked = alt;
        drag_.insertMode = ctrl;
        if (hit.kind == HitKind::ClipBody) {
            if (tool_ == Tool::Slip) drag_.kind = DragKind::Slip;
            else if (tool_ == Tool::Slide) drag_.kind = DragKind::Slide;
            else drag_.kind = DragKind::Move;
            drag_.ids = state_->selectedClips();
        } else {
            drag_.edge = hit.kind == HitKind::ClipIn ? edit::Edge::In : edit::Edge::Out;
            drag_.kind = DragKind::Trim;
            if (const Clip* c = edit::clipById(*s, id)) drag_.origEdge = drag_.edge == edit::Edge::In ? c->start : c->end();
            if (tool_ == Tool::Roll) {
                // Roll needs the adjacent clip on the other side of the edit.
                auto loc = edit::locate(*s, id);
                const Track* t = trackAt(*s, loc->track);
                size_t i = loc->index;
                if (drag_.edge == edit::Edge::Out && i + 1 < t->clips.size() && t->clips[i + 1].start == t->clips[i].end()) {
                    drag_.kind = DragKind::Roll;
                    drag_.neighbor = t->clips[i + 1].id;
                } else if (drag_.edge == edit::Edge::In && i > 0 && t->clips[i - 1].end() == t->clips[i].start) {
                    drag_.kind = DragKind::Roll;
                    drag_.neighbor = drag_.clip;
                    drag_.clip = t->clips[i - 1].id;
                }
            }
        }
        return;
    }
    // Empty area: rubber band selection.
    if (!(ctrl || shift)) state_->clearSelection();
    drag_.kind = DragKind::Rubber;
}

void TimelineWidget::updateDrag(QMouseEvent* e) {
    // Positions and clamps come from the state at the start of the drag; the
    // live state already contains the previous update of this gesture.
    if (!state_->sequence()) return;
    QPoint pos = e->pos();
    if (!drag_.started) {
        // Lines respond to small moves: a few pixels can be a few dB.
        const bool line = drag_.kind == DragKind::Line || drag_.kind == DragKind::LineKey;
        if ((pos - drag_.pressPos).manhattanLength() < (line ? 2 : QApplication::startDragDistance())) return;
        drag_.started = true;
        switch (drag_.kind) {
            case DragKind::Move: state_->beginGesture(drag_.insertMode ? tr("Insert Move") : tr("Move")); break;
            case DragKind::Trim: state_->beginGesture(tool_ == Tool::Ripple ? tr("Ripple Trim") : tr("Trim")); break;
            case DragKind::Roll: state_->beginGesture(tr("Roll Edit")); break;
            case DragKind::Slip: state_->beginGesture(tr("Slip")); break;
            case DragKind::Slide: state_->beginGesture(tr("Slide")); break;
            case DragKind::CaptionMove: state_->beginGesture(tr("Move Caption")); break;
            case DragKind::CaptionIn:
            case DragKind::CaptionOut: state_->beginGesture(tr("Trim Caption")); break;
            case DragKind::Line: {
                Lane lane{};
                QRect band;
                state_->beginGesture(laneOf(drag_.clip, lane, band) && !lane.gain ? tr("Opacity") : tr("Volume"));
                break;
            }
            case DragKind::LineKey: state_->beginGesture(tr("Move Keyframe")); break;
            case DragKind::TrackLine: state_->beginGesture(tr("Track Volume")); break;
            case DragKind::TrackKey: state_->beginGesture(tr("Move Automation Point")); break;
            case DragKind::TransitionEdge: state_->beginGesture(tr("Transition Duration")); break;
            case DragKind::WarpMarker: state_->beginGesture(tr("Move Warp Marker")); break;
            default: break;
        }
    }
    if (drag_.kind == DragKind::TakeComp) {
        drag_.compTo = std::clamp(frameRound(pos.x()), drag_.compFrom, drag_.compEnd);
        drag_.label = durationString(state_->sequence(), std::llabs(drag_.compTo - drag_.pressFrame));
        viewport()->update();
        return;
    }
    const Sequence* s = state_->gestureBase();  // fetched after beginGesture() above
    const FrameTime raw = frameRound(pos.x()) - drag_.pressFrame;
    auto signedTc = [s](FrameTime d) { return (d < 0 ? "-" : "+") + durationString(s, std::llabs(d)); };
    switch (drag_.kind) {
        case DragKind::Scrub: {
            FrameTime f = frameRound(pos.x());
            if (e->modifiers() & Qt::ShiftModifier) f = snapFrame(f, {});
            state_->setPlayhead(f);
            break;
        }
        case DragKind::Pan:
            horizontalScrollBar()->setValue(drag_.hOffsetAtPress - (pos.x() - drag_.pressPos.x()));
            verticalScrollBar()->setValue(drag_.vOffsetAtPress - (pos.y() - drag_.pressPos.y()));
            break;
        case DragKind::Move: {
            FrameTime delta = snapDelta(drag_.ids, raw);
            int vd = 0, ad = 0;
            auto row = rowAt(pos.y());
            if (row && drag_.pressTrack && row->ref.kind == drag_.pressTrack->kind) {
                int d = row->ref.index - drag_.pressTrack->index;
                if (row->ref.kind == TrackKind::Video) vd = d;
                else ad = d;
            }
            // Clamp track movement so every clip stays on an existing track.
            int vMin = 0, vMax = int(s->videoTracks.size()) - 1, aMin = 0, aMax = int(s->audioTracks.size()) - 1;
            for (Id id : drag_.ids)
                if (auto loc = edit::locate(*s, id)) {
                    if (loc->track.kind == TrackKind::Video) {
                        vd = std::clamp(vd, vMin - loc->track.index, vMax - loc->track.index);
                    } else {
                        ad = std::clamp(ad, aMin - loc->track.index, aMax - loc->track.index);
                    }
                }
            std::vector<Id> ids = drag_.ids;
            bool ins = drag_.insertMode;
            state_->updateGesture([=](Project& p, Sequence& sq) { edit::moveClips(p, sq, ids, delta, vd, ad, ins); });
            drag_.label = signedTc(delta);
            break;
        }
        case DragKind::Trim: {
            Id id = drag_.clip;
            auto mode = tool_ == Tool::Ripple ? edit::TrimMode::Ripple : edit::TrimMode::Normal;
            bool linked = !drag_.unlinked;
            edit::Edge edge = drag_.edge;
            bool snapped = false;
            FrameTime target = snapFrame(drag_.origEdge + raw, edit::linkedClips(*s, id), &snapped);
            FrameTime delta = snapped ? target - drag_.origEdge : raw;
            FrameTime applied = 0;
            state_->updateGesture([&](Project& p, Sequence& sq) { applied = edit::trim(p, sq, id, edge, delta, mode, linked).applied; });
            drag_.label = signedTc(applied);
            break;
        }
        case DragKind::Roll: {
            Id a = drag_.clip, b = drag_.neighbor;
            bool snapped = false;
            std::vector<Id> ex = edit::expandLinks(*s, {a, b});
            FrameTime target = snapFrame(drag_.origEdge + raw, ex, &snapped);
            FrameTime delta = snapped ? target - drag_.origEdge : raw;
            FrameTime applied = 0;
            state_->updateGesture([&](Project& p, Sequence& sq) { applied = edit::roll(p, sq, a, b, delta).applied; });
            drag_.label = signedTc(applied);
            break;
        }
        case DragKind::TransitionEdge: {
            // The length follows the pointer: twice its distance from the cut for a dissolve (centred), the
            // distance itself for a fade.
            const Sequence* live = state_->sequence();
            const Transition* t = nullptr;
            const Track* onTrack = nullptr;
            for (TrackRef r : allTracks(*live))
                for (const Transition& x : trackAt(*live, r)->transitions)
                    if (x.id == drag_.transition) t = &x, onTrack = trackAt(*live, r);
            if (!t) break;
            FrameTime cut = -1;
            for (const Clip& c : onTrack->clips) {
                if (t->clipA && c.id == t->clipA) cut = c.end();
                if (!t->clipA && c.id == t->clipB) cut = c.start;
            }
            if (cut < 0) break;
            const FrameTime f = frameAtX(pos.x());
            const FrameTime reach = drag_.edge == edit::Edge::Out ? f - cut : cut - f;
            const FrameTime want = t->clipA && t->clipB ? 2 * reach : reach;
            const Id id = drag_.transition;
            FrameTime applied = 0;
            state_->updateGesture([&](Project&, Sequence& sq) { applied = edit::setTransitionDuration(sq, id, want).applied; });
            drag_.label = tr("Transition %1").arg(durationString(state_->sequence(), applied));  // (`live` is gone by now)
            break;
        }
        case DragKind::Slip: {
            Id id = drag_.clip;
            FrameTime applied = 0;
            state_->updateGesture([&](Project& p, Sequence& sq) { applied = edit::slip(p, sq, id, -raw).applied; });
            drag_.label = tr("Slip %1").arg(signedTc(applied));
            break;
        }
        case DragKind::Slide: {
            Id id = drag_.clip;
            FrameTime delta = snapDelta({id}, raw);
            FrameTime applied = 0;
            state_->updateGesture([&](Project& p, Sequence& sq) { applied = edit::slide(p, sq, id, delta).applied; });
            drag_.label = tr("Slide %1").arg(signedTc(applied));
            break;
        }
        case DragKind::CaptionMove:
        case DragKind::CaptionIn:
        case DragKind::CaptionOut: {
            const Id track = drag_.captionTrack;
            const int i = drag_.caption;
            const DragKind kind = drag_.kind;
            FrameTime applied = 0;
            // Snapping: an in-time to a shot change, an out-time to the gap before one (or to it).
            FrameTime by = raw;
            snapIndicator_ = -1;
            if (const Sequence* base = state_->gestureBase(); base && state_->snapping() && i >= 0) {
                const CaptionTrack* bt = nullptr;
                for (const CaptionTrack& t : base->captionTracks)
                    if (t.id == track) bt = &t;
                if (bt && size_t(i) < bt->captions.size()) {
                    const Caption& c = bt->captions[size_t(i)];
                    const int gap = std::max(0, appSettings().value("captions/minGapFrames", 2).toInt());
                    std::vector<FrameTime> ins, outs;
                    const bool shotChangesOn = appSettings().value("captions/shotZoneSeconds", 0.5).toDouble() > 0;
                    for (FrameTime cut : shotChangesOn ? captionShotChanges(*base, &state_->project()) : std::vector<FrameTime>()) {
                        ins.push_back(cut);
                        outs.push_back(cut - gap);
                        outs.push_back(cut);
                    }
                    std::sort(outs.begin(), outs.end());
                    const FrameTime tol = std::max<FrameTime>(1, FrameTime(kSnapPx / ppf_));
                    FrameTime best = raw, bestDist = tol + 1;
                    auto consider = [&](const std::vector<FrameTime>& pts, FrameTime edge) {
                        bool hit = false;
                        const FrameTime sn = edit::snap(pts, edge + raw, tol, &hit);
                        if (hit && std::llabs(sn - (edge + raw)) < bestDist) bestDist = std::llabs(sn - (edge + raw)), best = sn - edge, snapIndicator_ = sn;
                    };
                    if (kind != DragKind::CaptionOut) consider(ins, c.start);
                    if (kind != DragKind::CaptionIn) consider(outs, c.end);
                    by = best;
                }
            }
            state_->updateGesture([&](Project&, Sequence& sq) {
                for (auto& t : sq.captionTracks) {
                    if (t.id != track || i < 0 || size_t(i) >= t.captions.size()) continue;
                    Caption& c = t.captions[size_t(i)];
                    const FrameTime lo = i > 0 ? t.captions[size_t(i) - 1].end : 0;
                    const FrameTime hi = size_t(i) + 1 < t.captions.size() ? t.captions[size_t(i) + 1].start
                                                                           : std::numeric_limits<FrameTime>::max() / 4;
                    if (kind == DragKind::CaptionMove) {
                        applied = std::clamp(by, lo - c.start, hi - c.end);
                        c.start += applied;
                        c.end += applied;
                    } else if (kind == DragKind::CaptionIn) {
                        const FrameTime v = std::clamp(c.start + by, lo, c.end - 1);
                        applied = v - c.start;
                        c.start = v;
                    } else {
                        const FrameTime v = std::clamp(c.end + by, c.start + 1, hi);
                        applied = v - c.end;
                        c.end = v;
                    }
                }
            });
            drag_.label = signedTc(applied);
            break;
        }
        case DragKind::Rubber: {
            drag_.band = QRect(drag_.pressPos, pos);
            QRect band = drag_.band.normalized();
            std::vector<Id> sel;
            if (e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)) sel = state_->selectedClips();
            std::unordered_set<Id> inSel(sel.begin(), sel.end());
            const int hScroll = horizontalScrollBar()->value();
            auto xAt = [&](FrameTime f) { return kHeaderW + int(std::floor(double(f) * ppf_)) - hScroll; };
            for (const Row& r : rows()) {
                if (r.y + r.h < band.top() || r.y > band.bottom()) continue;
                // (a scrolling row only where it shows below the pinned band)
                const int top = r.pinned ? r.y : std::max(r.y, pinnedBandBottom());
                if (top >= r.y + r.h) continue;
                const auto& clips = trackAt(*s, r.ref)->clips;
                auto clip = std::partition_point(clips.begin(), clips.end(),
                                                 [&](const Clip& c) { return xAt(c.end()) < band.left(); });
                for (; clip != clips.end(); ++clip) {
                    const Clip& c = *clip;
                    const int xs = xAt(c.start);
                    if (xs > band.right()) break;
                    QRect cr(xs, top, xAt(c.end()) - xs, r.y + r.h - top);
                    if (cr.intersects(band) && inSel.insert(c.id).second) sel.push_back(c.id);
                }
            }
            state_->setSelection(sel, true);
            break;
        }
        case DragKind::Line: {
            Lane lane{};
            QRect band;
            if (!laneOf(drag_.clip, lane, band)) break;
            // Past the top or bottom of the clip pins the line there.
            const double delta = pos.y() <= band.top()      ? lane.hi - lane.lo
                                 : pos.y() >= band.bottom() ? lane.lo - lane.hi
                                                            : laneValue(lane, band, pos.y()) - laneValue(lane, band, drag_.pressPos.y());
            const Id id = drag_.clip;
            const FrameTime t = drag_.key;
            state_->updateGesture([=](Project&, Sequence& sq) {
                if (Clip* c = edit::clipById(sq, id)) offsetLine(laneParamRef(*c, lane), t, delta, lane.lo, lane.hi);
            });
            if (const Clip* c = edit::clipById(*state_->sequence(), id)) drag_.label = laneText(lane, laneAt(*c, lane, t));
            break;
        }
        case DragKind::LineKey: {
            Lane lane{};
            QRect band;
            const Clip* base = edit::clipById(*s, drag_.clip);
            if (!base || !laneOf(drag_.clip, lane, band)) break;
            // Shift keeps the key's time and changes only its value.
            const FrameTime to = (e->modifiers() & Qt::ShiftModifier) ? drag_.key : frameRound(pos.x()) - base->start;
            const double v = laneValue(lane, band, pos.y());
            const Id id = drag_.clip;
            const FrameTime from = drag_.key;
            FrameTime placed = from;
            state_->updateGesture([&](Project&, Sequence& sq) {
                if (Clip* c = edit::clipById(sq, id)) placed = moveKey(laneParamRef(*c, lane), from, to, v, c->duration - 1);
            });
            drag_.label = laneText(lane, v) + QStringLiteral("  ") + signedTc(placed - from);
            break;
        }
        case DragKind::WarpMarker: {
            const Clip* base = edit::clipById(*s, drag_.clip);
            if (!base) break;
            const Id id = drag_.clip;
            const double from = drag_.warpFrom, to = elasticSecondsAtX(*base, pos.x());
            DialogueWarp placed;
            state_->updateGesture([&](Project& p, Sequence& sq) {
                if (edit::moveWarpMarker(p, sq, id, from, to).ok)
                    if (const Clip* c = edit::clipById(sq, id); c && elasticEffectOf(*c)) placed = dialogueWarpFromString(elasticEffectOf(*c)->s("points"));
            });
            // The stretches either side of the marker, as a percentage of their length before.
            size_t k = 0;
            for (size_t i = 1; i + 1 < placed.size(); ++i)
                if (!k || std::fabs(placed[i].u - to) < std::fabs(placed[k].u - to)) k = i;
            QString text;
            if (k) {
                const double before = (placed[k].u - placed[k - 1].u) / std::max(1e-9, placed[k].w - placed[k - 1].w);
                const double after = (placed[k + 1].u - placed[k].u) / std::max(1e-9, placed[k + 1].w - placed[k].w);
                text = tr("%1 % | %2 %").arg(before * 100, 0, 'f', 1).arg(after * 100, 0, 'f', 1);
            }
            drag_.label = text;
            break;
        }
        case DragKind::TrackLine:
        case DragKind::TrackKey: {
            const int ti = drag_.track;
            QRect band;
            for (const Row& row : rows())
                if (row.ref == TrackRef{TrackKind::Audio, ti}) band = trackLaneBand(row);
            if (band.isNull() || ti < 0 || ti >= int(s->audioTracks.size())) break;
            const Lane& lane = trackVolumeLane();
            if (drag_.kind == DragKind::TrackLine) {
                const double delta = pos.y() <= band.top()      ? lane.hi - lane.lo
                                     : pos.y() >= band.bottom() ? lane.lo - lane.hi
                                                                : laneValue(lane, band, pos.y()) - laneValue(lane, band, drag_.pressPos.y());
                const FrameTime t = drag_.key;
                state_->updateGesture([=](Project&, Sequence& sq) {
                    Track& tr = sq.audioTracks[size_t(ti)];
                    if (tr.volumeAuto.animated()) offsetLine(tr.volumeAuto, t, delta, lane.lo, lane.hi);
                    else tr.volumeDb = std::clamp(tr.volumeDb + delta, lane.lo, lane.hi);
                });
                drag_.label = laneText(lane, trackLaneValue(state_->sequence()->audioTracks[size_t(ti)], t));
            } else {
                const FrameTime to = (e->modifiers() & Qt::ShiftModifier) ? drag_.key : std::max<FrameTime>(0, frameRound(pos.x()));
                const double v = laneValue(lane, band, pos.y());
                const FrameTime from = drag_.key;
                FrameTime placed = from;
                state_->updateGesture([&](Project&, Sequence& sq) {
                    placed = moveKey(sq.audioTracks[size_t(ti)].volumeAuto, from, to, v, std::numeric_limits<FrameTime>::max() / 4);
                });
                drag_.label = laneText(lane, v) + QStringLiteral("  ") + signedTc(placed - from);
            }
            break;
        }
        default: break;
    }
    if (drag_.kind == DragKind::Trim || drag_.kind == DragKind::Roll || drag_.kind == DragKind::Slip || drag_.kind == DragKind::Slide)
        emitTrimView();
    viewport()->update();
}

void TimelineWidget::emitTrimView() {
    const Sequence* s = state_->sequence();
    const auto at = s ? edit::locate(*s, drag_.clip) : std::nullopt;
    if (!at) return;
    const Track& track = *trackAt(*s, at->track);
    const Clip& c = track.clips[size_t(at->index)];
    // The clip on the same track covering a frame, for the labels.
    auto nameAt = [&](FrameTime f) -> QString {
        for (const Clip& k : track.clips)
            if (f >= k.start && f < k.end()) return QString::fromStdString(k.name);
        return QString();
    };
    auto label = [&](FrameTime f) {
        if (f < 0) return QString();
        const QString name = nameAt(f), tc = timecodeString(s, f);
        return name.isEmpty() ? tc : name + QStringLiteral("  ") + tc;
    };
    // Outgoing frame on the left, incoming on the right; a slip shows the clip's own first and last frames.
    FrameTime left = -1, right = -1;
    switch (drag_.kind) {
        case DragKind::Trim:
            left = drag_.edge == edit::Edge::Out ? c.end() - 1 : c.start - 1;
            right = drag_.edge == edit::Edge::Out ? c.end() : c.start;
            break;
        case DragKind::Roll: {
            // The edit between the two clips, wherever it is now.
            const Clip* a = edit::clipById(*s, drag_.clip);
            const Clip* b = edit::clipById(*s, drag_.neighbor);
            const FrameTime cut = a && b ? (a->start < b->start ? a->end() : b->end()) : c.end();
            left = cut - 1, right = cut;
            break;
        }
        case DragKind::Slip: left = c.start, right = c.end() - 1; break;
        case DragKind::Slide: left = c.start - 1, right = c.end(); break;
        default: return;
    }
    emit trimViewChanged(left, right, label(left), label(right));
}

void TimelineWidget::mouseMoveEvent(QMouseEvent* e) {
    hoverPos_ = e->pos();
    if (drag_.kind != DragKind::None && (e->buttons() & (Qt::LeftButton | Qt::MiddleButton))) {
        updateDrag(e);
        return;
    }
    // Hover cursor feedback.
    if (tool_ == Tool::Select || tool_ == Tool::Ripple || tool_ == Tool::Roll) {
        Hit h = hitTest(e->pos());
        auto applyCursor = [&](Qt::CursorShape shape) {
            if (!viewport()->testAttribute(Qt::WA_SetCursor) || viewport()->cursor().shape() != shape)
                viewport()->setCursor(shape);
        };
        if (tool_ == Tool::Select && h.track &&
            (h.track->kind == TrackKind::Video ? showOpacity_ : (showVolume_ && !showTrackAuto_))) {
            if (const auto lh = laneHit(e->pos()); lh && (lh->key >= 0 || (lh->onLine && h.kind == HitKind::ClipBody))) {
                applyCursor(lh->key >= 0 ? Qt::SizeAllCursor : Qt::SizeVerCursor);
                return;
            }
        }
        if (h.kind == HitKind::ClipIn || h.kind == HitKind::ClipOut || h.kind == HitKind::CaptionIn ||
            h.kind == HitKind::CaptionOut || h.kind == HitKind::TransitionEdge)
            applyCursor(Qt::SizeHorCursor);
        else if (tool_ == Tool::Select && viewport()->testAttribute(Qt::WA_SetCursor))
            viewport()->unsetCursor();
    }
}

void TimelineWidget::mouseReleaseEvent(QMouseEvent* e) {
    if (drag_.kind == DragKind::Pan) {
        setTool(tool_);  // restore cursor
        if (tool_ == Tool::Hand) viewport()->setCursor(Qt::OpenHandCursor);
    }
    bool gesture = drag_.started && (drag_.kind == DragKind::Move || drag_.kind == DragKind::Trim || drag_.kind == DragKind::Roll ||
                                     drag_.kind == DragKind::Slip || drag_.kind == DragKind::Slide ||
                                     drag_.kind == DragKind::CaptionMove || drag_.kind == DragKind::CaptionIn ||
                                     drag_.kind == DragKind::CaptionOut || drag_.kind == DragKind::Line ||
                                     drag_.kind == DragKind::LineKey || drag_.kind == DragKind::TrackLine ||
                                     drag_.kind == DragKind::TrackKey || drag_.kind == DragKind::TransitionEdge ||
                                     drag_.kind == DragKind::WarpMarker);
    if (gesture) state_->endGesture(true);
    if (drag_.kind == DragKind::TakeComp && drag_.started && drag_.pressTrack && drag_.compTo != drag_.pressFrame) {
        const TrackRef ref = *drag_.pressTrack;
        const Id lane = drag_.clip;
        const FrameTime a = std::min(drag_.pressFrame, drag_.compTo), b = std::max(drag_.pressFrame, drag_.compTo);
        state_->apply(tr("Comp Take"), [=](Project& p, Sequence& sq) { return edit::compGroup(p, sq, ref, lane, a, b); });
    }
    if (drag_.started && (drag_.kind == DragKind::Trim || drag_.kind == DragKind::Roll || drag_.kind == DragKind::Slip || drag_.kind == DragKind::Slide))
        emit trimViewEnded();
    // A click (not a drag) on empty track space selects the gap there.
    if (drag_.kind == DragKind::Rubber && !drag_.started && drag_.pressTrack && e->button() == Qt::LeftButton && tool_ == Tool::Select)
        selectGapAt(*drag_.pressTrack, drag_.pressFrame);
    else if (drag_.kind != DragKind::None && drag_.kind != DragKind::Pan)
        gap_.reset();
    drag_ = DragState{};
    snapIndicator_ = -1;
    viewport()->update();
    QAbstractScrollArea::mouseReleaseEvent(e);
}

void TimelineWidget::mouseDoubleClickEvent(QMouseEvent* e) {
    Hit h = hitTest(e->pos());
    if (h.kind == HitKind::ClipBody) {
        emit clipActivated(h.clip);
    } else if (h.kind == HitKind::Caption) {
        emit captionActivated(h.captionTrack, h.caption);
    } else if (h.kind == HitKind::Header && h.button == HeaderButton::Name && h.track) {
        const Track* t = trackAt(*state_->sequence(), *h.track);
        bool ok = false;
        QString name = QInputDialog::getText(this, tr("Rename Track"), tr("Name:"), QLineEdit::Normal,
                                             QString::fromStdString(t->name), &ok);
        TrackRef ref = *h.track;
        if (ok && !name.isEmpty())
            state_->edit(tr("Rename Track"), [ref, name](Project&, Sequence& s) {
                trackAt(s, ref)->name = name.toStdString();
                return true;
            });
    }
}

void TimelineWidget::wheelEvent(QWheelEvent* e) {
    QPoint delta = e->angleDelta();
    if (e->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) {
        int d = delta.y() != 0 ? delta.y() : delta.x();
        zoomAround(int(e->position().x()), d > 0 ? 1.25 : 0.8);
        e->accept();
        return;
    }
    if ((e->modifiers() & Qt::ShiftModifier) || e->position().x() < kHeaderW) {
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y() / 2);
    } else {
        int d = delta.x() != 0 ? delta.x() : delta.y();
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - d);
    }
    e->accept();
}

bool TimelineWidget::viewportEvent(QEvent* e) {
    if (e->type() != QEvent::NativeGesture) return QAbstractScrollArea::viewportEvent(e);
    auto* g = static_cast<QNativeGestureEvent*>(e);
    auto scrollBy = [this](QPointF d) {
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - int(std::lround(d.x())));
        verticalScrollBar()->setValue(verticalScrollBar()->value() - int(std::lround(d.y())));
    };
    switch (g->gestureType()) {
        case Qt::ZoomNativeGesture:  // value: the change in scale
            zoomAround(int(std::lround(g->position().x())), std::clamp(1 + g->value(), 0.05, 20.0));
            break;
        case Qt::SmartZoomNativeGesture:
            zoomToFit();
            break;
        case Qt::PanNativeGesture:
            scrollBy(g->delta());
            break;
        case Qt::SwipeNativeGesture:
            // A swipe with no distance gives its direction (degrees, 0 right and 90 up): a quarter of the view.
            if (!g->delta().isNull()) scrollBy(g->delta());
            else {
                const double a = g->value() * M_PI / 180;
                scrollBy(QPointF(std::cos(a) * viewport()->width() / 4, -std::sin(a) * viewport()->height() / 4));
            }
            break;
        default:
            break;
    }
    e->accept();
    return true;
}

void TimelineWidget::leaveEvent(QEvent* e) {
    if (drag_.kind == DragKind::None) viewport()->unsetCursor();
    QAbstractScrollArea::leaveEvent(e);
}

bool TimelineWidget::renderAndReplace(Id clip, QString* error, bool apv) {
    const Sequence* s = state_->sequence();
    const Clip* c = s ? edit::clipById(*s, clip) : nullptr;
    if (!c) return false;
    const auto loc = edit::locate(*s, clip);
    const bool video = loc && loc->track.kind == TrackKind::Video;
    const QString kind = video ? tr("Rendered Video") : tr("Rendered Audio");
    // Next to the project when it has been saved, else in the app's data folder.
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/" + kind;
    if (!state_->filePath().isEmpty()) {
        const QFileInfo fi(state_->filePath());
        dir = fi.absolutePath() + "/" + fi.completeBaseName() + " " + kind;
    }
    QDir().mkpath(dir);
    const QString base = QString::fromStdString(c->name).replace(QRegularExpression(QStringLiteral("[^\\w\\- ]")), "_");
    const QString path = QStringLiteral("%1/%2 %3.%4").arg(dir, base.isEmpty() ? tr("Clip") : base,
                                                           QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss-zzz"), video ? "mov" : "wav");
    QApplication::setOverrideCursor(Qt::WaitCursor);
    std::string err;
    const bool ok = video ? renderClipVideo(state_->project(), *s, clip, path.toStdString(), &err, {}, nullptr, apv)
                          : renderClipAudio(state_->project(), *s, clip, path.toStdString(), &err);
    QApplication::restoreOverrideCursor();
    if (!ok) {
        if (error) *error = QString::fromStdString(err);
        state_->message(tr("Render failed: %1").arg(QString::fromStdString(err)), 6000);
        return false;
    }
    QStringList errors;
    const auto ids = state_->importFiles({path}, &errors, kind);
    if (ids.empty()) {
        if (error) *error = errors.join('\n');
        return false;
    }
    const Id media = ids.front();
    return state_->apply(tr("Render and Replace"), [clip, media](Project&, Sequence& sq) { return edit::replaceWithRender(sq, clip, media); });
}

void TimelineWidget::contextMenuEvent(QContextMenuEvent* e) {
    // A keyframe on a clip's line: delete it or change how it eases.
    if (const auto lh = laneHit(e->pos()); lh && lh->key >= 0) {
        QMenu menu(this);
        menu.setObjectName(QStringLiteral("keyframeMenu"));
        laneMenu(menu, *lh);
        if (!menu.isEmpty()) menu.exec(e->globalPos());
        return;
    }
    if (const auto lane = takeLaneAt(e->pos())) {
        QMenu menu(this);
        menu.setObjectName(QStringLiteral("takeLaneMenu"));
        takeLaneMenu(menu, *lane);
        if (!menu.isEmpty()) menu.exec(e->globalPos());
        return;
    }
    Hit h = hitTest(e->pos());
    contextFrame_ = h.frame;
    contextTrack_ = h.track;
    QMenu menu(this);
    if (h.kind == HitKind::ClipBody || h.kind == HitKind::ClipIn || h.kind == HitKind::ClipOut) {
        if (!state_->isSelected(h.clip)) state_->setSelection({h.clip});
        menu.addActions(clipActions_);
        // Multicam: choose the angle or the sound, or replace with the angles' own clips.
        if (const Clip* c = edit::clipById(*state_->sequence(), h.clip))
            if (const Sequence* mc = multicamSequence(state_->project(), *c)) {
                const Id id = h.clip;
                menu.addSeparator();
                if (h.track && h.track->kind == TrackKind::Video) {
                    QMenu* angles = menu.addMenu(tr("Multicam Angle"));
                    angles->setObjectName(QStringLiteral("multicamAngle"));
                    for (int a = 0; a < int(mc->videoTracks.size()); ++a) {
                        QAction* act = angles->addAction(QStringLiteral("%1  %2").arg(a + 1).arg(QString::fromStdString(mc->videoTracks[size_t(a)].name)),
                                                         this, [this, id, a] {
                                                             state_->apply(tr("Switch to Angle %1").arg(a + 1), [id, a](Project& p, Sequence& s) {
                                                                 return edit::switchAngle(p, s, id, a, 0, false, false);
                                                             });
                                                         });
                        act->setCheckable(true);
                        act->setChecked(c->angle == a);
                    }
                } else {
                    QMenu* sound = menu.addMenu(tr("Multicam Audio"));
                    sound->setObjectName(QStringLiteral("multicamAudio"));
                    for (int a = -1; a < int(mc->audioTracks.size()); ++a) {
                        const QString label = a < 0 ? tr("All Sources Mixed") : QString::fromStdString(mc->audioTracks[size_t(a)].name);
                        QAction* act = sound->addAction(label, this, [this, id, a] {
                            state_->apply(tr("Multicam Audio"), [id, a](Project& p, Sequence& s) { return edit::setAudioAngle(p, s, id, a); });
                        });
                        act->setCheckable(true);
                        act->setChecked(c->audioAngle == a);
                    }
                }
                menu.addAction(tr("Flatten Multicam"), this, [this] {
                    const std::vector<Id> sel = state_->selectedClips();
                    state_->apply(tr("Flatten Multicam"), [sel](Project& p, Sequence& s) { return edit::flattenMulticam(p, s, sel); });
                })->setObjectName(QStringLiteral("flattenMulticam"));
            }
        // Out of sync: back into step with its picture by moving it, or by slipping its source where it is.
        if (syncOffsetOf(h.clip) != 0) {
            const Id id = h.clip;
            menu.addSeparator();
            menu.addAction(tr("Move into Sync"), this, [this, id] {
                state_->apply(tr("Move into Sync"), [id](Project& p, Sequence& s) { return edit::moveIntoSync(p, s, id); });
            })->setObjectName(QStringLiteral("moveIntoSync"));
            menu.addAction(tr("Slip into Sync"), this, [this, id] {
                state_->apply(tr("Slip into Sync"), [id](Project& p, Sequence& s) { return edit::slipIntoSync(p, s, id); });
            })->setObjectName(QStringLiteral("slipIntoSync"));
        }
        // Offline rendering of a clip's effects (CPU-heavy plugins, AI effects) and speed changes.
        if (h.track)
            if (const Clip* c = edit::clipById(*state_->sequence(), h.clip)) {
                const Id id = h.clip;
                if (!c->effects.empty() || (h.track->kind == TrackKind::Video && (c->speed != 1 || c->reverse || c->ramped()))) {
                    menu.addSeparator();
                    menu.addAction(tr("Render and Replace"), this, [this, id] { renderAndReplace(id); });
                    if (h.track->kind == TrackKind::Video && apvEncoderAvailable())
                        menu.addAction(tr("Render and Replace as APV"), this, [this, id] { renderAndReplace(id, nullptr, true); });
                }
                if (!c->unrendered.empty())
                    menu.addAction(tr("Restore Unrendered"), this, [this, id] {
                        state_->apply(tr("Restore Unrendered"), [id](Project&, Sequence& s) { return edit::restoreUnrendered(s, id); });
                    });
                // A still: edited in another application, its clips updated each time it is saved there.
                if (StillEditor::of(state_)->canEdit(c->mediaId)) {
                    menu.addSeparator();
                    StillEditor::addActions(menu, state_, c->mediaId, this);
                }
            }
    } else if (h.kind == HitKind::Transition) {
        state_->selectTransition(h.transition);
        Id id = h.transition;
        menu.addAction(tr("Delete Transition"), this, [this, id] {
            state_->apply(tr("Delete Transition"), [id](Project&, Sequence& s) { return edit::removeTransition(s, id); });
        });
    } else if (h.kind == HitKind::Header && !h.folder.empty()) {
        folderMenu(menu, h.folderKind, h.folder);
    } else if (h.kind == HitKind::Header && h.track) {
        TrackRef ref = *h.track;
        bool video = ref.kind == TrackKind::Video;
        // Track folders: into a new or existing folder, or out of one.
        {
            QMenu* folders = menu.addMenu(tr("Folder"));
            folders->setObjectName(QStringLiteral("trackFolderMenu"));
            const Sequence* s = state_->sequence();
            const std::string current = trackAt(*s, ref)->folder;
            auto moveTo = [this, ref](const std::string& name) {
                state_->apply(name.empty() ? tr("Remove from Folder") : tr("Move to Folder"),
                              [ref, name](Project&, Sequence& sq) { return edit::setTrackFolder(sq, {ref}, name); });
            };
            folders->addAction(tr("New Folder..."), this, [this, moveTo] {
                bool ok = false;
                const QString name = QInputDialog::getText(this, tr("New Folder"), tr("Folder name:"), QLineEdit::Normal, tr("Folder"), &ok);
                if (ok && !name.trimmed().isEmpty()) moveTo(name.trimmed().toStdString());
            });
            std::vector<std::string> names;
            for (const Track& t : video ? s->videoTracks : s->audioTracks)
                if (!t.folder.empty() && t.folder != current && std::find(names.begin(), names.end(), t.folder) == names.end())
                    names.push_back(t.folder);
            for (const std::string& n : names)
                folders->addAction(tr("Move to %1").arg(QString::fromStdString(n)), this, [moveTo, n] { moveTo(n); });
            if (!current.empty()) folders->addAction(tr("Remove from Folder"), this, [moveTo] { moveTo({}); });
        }
        // Track groups (core/TrackGroups.h): into a new or existing group, out of one, or its group suspended.
        {
            QMenu* groups = menu.addMenu(tr("Group"));
            groups->setObjectName(QStringLiteral("trackGroupMenu"));
            const Sequence* s = state_->sequence();
            const Id current = trackGroupOf(*s, *trackAt(*s, ref));
            groups->addAction(tr("New Group..."), this, [this, ref] {
                bool ok = false;
                const QString name = QInputDialog::getText(this, tr("New Track Group"), tr("Group name:"), QLineEdit::Normal,
                                                           tr("Group %1").arg(state_->sequence()->trackGroups.size() + 1), &ok);
                if (ok && !name.trimmed().isEmpty())
                    state_->apply(tr("New Track Group"), [ref, name](Project& p, Sequence& sq) {
                        return edit::createTrackGroup(p, sq, name.trimmed().toStdString(), {ref});
                    });
            });
            for (const TrackGroup& g : s->trackGroups) {
                if (g.id == current) continue;
                const Id id = g.id;
                groups->addAction(tr("Add to %1").arg(QString::fromStdString(g.name)), this, [this, ref, id] {
                    state_->apply(tr("Add Track to Group"), [ref, id](Project&, Sequence& sq) { return edit::setTrackGroup(sq, {ref}, id); });
                });
            }
            if (const TrackGroup* g = findTrackGroup(*s, current)) {
                groups->addAction(tr("Remove from %1").arg(QString::fromStdString(g->name)), this, [this, ref] {
                    state_->apply(tr("Remove Track from Group"), [ref](Project&, Sequence& sq) { return edit::setTrackGroup(sq, {ref}, 0); });
                });
                QAction* suspend = groups->addAction(tr("Suspend %1").arg(QString::fromStdString(g->name)));
                suspend->setObjectName(QStringLiteral("suspendTrackGroup"));
                suspend->setCheckable(true);
                suspend->setChecked(g->suspended);
                connect(suspend, &QAction::toggled, this, [this, current](bool on) {
                    state_->apply(on ? tr("Suspend Track Group") : tr("Resume Track Group"),
                                  [current, on](Project&, Sequence& sq) { return edit::suspendTrackGroup(sq, current, on); });
                });
                // The group's switches as this track has them: ticked where it acts with the others. Setting one as the
                // group has it follows the group again; otherwise the track keeps its own when the group's changes.
                QMenu* own = groups->addMenu(tr("This Track's Switches"));
                own->setObjectName(QStringLiteral("trackGroupSwitchMenu"));
                const Track& t = *trackAt(*s, ref);
                const std::pair<GroupSwitch, QString> names[] = {
                    {GroupSwitch::Editing, tr("Selection and Editing")}, {GroupSwitch::Mute, tr("Mute")},
                    {GroupSwitch::Solo, tr("Solo")},                     {GroupSwitch::Lock, tr("Lock")},
                    {GroupSwitch::Show, tr("Show")},                     {GroupSwitch::Volume, tr("Volume")},
                    {GroupSwitch::Pan, tr("Pan")},                       {GroupSwitch::Automation, tr("Automation")},
                    {GroupSwitch::Record, tr("Record Arming")},          {GroupSwitch::Comp, tr("Comping")},
                };
                for (const auto& [sw, label] : names) {
                    const bool mine = t.groupSwitches.count(groupSwitchName(sw)) > 0;
                    QAction* a = own->addAction(mine ? tr("%1 (its own)").arg(label) : label);
                    a->setObjectName(QStringLiteral("trackGroupSwitch_") + QString::fromLatin1(groupSwitchName(sw)));
                    a->setCheckable(true);
                    a->setChecked(groupSwitchOn(*g, t, sw));
                    const bool group = groupSwitchOn(*g, sw);
                    connect(a, &QAction::toggled, this, [this, ref, sw, group](bool on) {
                        state_->apply(tr("Track's Group Switch"), [ref, sw, on, group](Project&, Sequence& sq) {
                            return edit::setTrackGroupSwitch(sq, ref, sw, on == group ? std::nullopt : std::optional<bool>(on));
                        });
                    });
                }
            }
            groups->addSeparator();
            groups->addAction(tr("Track Groups..."), this, [this] { emit trackGroupsRequested(); });
        }
        // Its label colour: one of the label colours, one of its own, or none; and whether its clips take it.
        {
            QMenu* colors = menu.addMenu(tr("Track Colour"));
            colors->setObjectName(QStringLiteral("trackColorMenu"));
            auto setColor = [this, ref](const QString& c) {
                state_->apply(tr("Track Colour"), [ref, c](Project&, Sequence& sq) { return edit::setTrackColor(sq, {ref}, c.toStdString()); });
            };
            colors->addAction(tr("None"), this, [setColor] { setColor({}); });
            for (int k = 1; k < theme::labelCount(); ++k) {
                QPixmap px(12, 12);
                px.fill(theme::labelColor(k));
                const QString c = theme::labelColor(k).name();
                colors->addAction(QIcon(px), language::engine(theme::labelName(k)), this, [setColor, c] { setColor(c); });
            }
            colors->addAction(tr("Custom..."), this, [this, ref, setColor] {
                const Track* t = trackAt(*state_->sequence(), ref);
                const QColor c = QColorDialog::getColor(t && !t->color.empty() ? QColor(QString::fromStdString(t->color)) : theme::kAccent, this,
                                                        tr("Track Colour"));
                if (c.isValid()) setColor(c.name());
            });
            colors->addSeparator();
            QAction* clips = colors->addAction(tr("Colour Its Clips"));
            clips->setObjectName(QStringLiteral("trackColorClips"));
            clips->setCheckable(true);
            clips->setChecked(trackAt(*state_->sequence(), ref)->colorClips);
            connect(clips, &QAction::toggled, this, [this, ref](bool on) {
                state_->apply(tr("Colour Track's Clips"), [ref, on](Project&, Sequence& sq) { return edit::setTrackColorClips(sq, {ref}, on); });
            });
            menu.addSeparator();
        }
        menu.addAction(video ? tr("Add Video Track") : tr("Add Audio Track"), this, [this, ref] {
            state_->edit(tr("Add Track"), [ref](Project& p, Sequence& s) {
                edit::addTrack(p, s, ref.kind);
                return true;
            });
        });
        menu.addAction(tr("Delete Track"), this, [this, ref] {
            state_->apply(tr("Delete Track"), [ref](Project&, Sequence& s) { return edit::removeTrack(s, ref); });
        });
        QAction* pin = menu.addAction(tr("Pin to Top"));
        pin->setObjectName(QStringLiteral("pinTrack"));
        pin->setCheckable(true);
        pin->setChecked(trackAt(*state_->sequence(), ref)->pinned);
        pin->setToolTip(tr("Keeps the track in a band under the ruler that stays put while the other tracks scroll"));
        connect(pin, &QAction::toggled, this, [this, ref](bool on) { setTrackPinned(ref, on); });
        QAction* sync = menu.addAction(tr("Sync Lock"));
        sync->setCheckable(true);
        sync->setChecked(trackAt(*state_->sequence(), ref)->syncLock);
        connect(sync, &QAction::toggled, this, [this, ref](bool on) {
            state_->edit(tr("Sync Lock"), [ref, on](Project&, Sequence& s) {
                trackAt(s, ref)->syncLock = on;
                return true;
            });
        });
        trackVersionMenu(menu, ref);
        QMenu* height = menu.addMenu(tr("Track Height"));
        for (auto [label, px] : {std::pair{tr("Small"), 36}, {tr("Medium"), 0}, {tr("Large"), 96}, {tr("Extra Large"), 140}}) {
            int hpx = px;
            height->addAction(label, this, [this, ref, hpx] {
                state_->edit(tr("Track Height"), [ref, hpx](Project&, Sequence& s) {
                    trackAt(s, ref)->height = hpx;
                    return true;
                });
            });
        }
    } else {
        menu.addActions(emptyActions_);
    }
    if (!menu.isEmpty()) menu.exec(e->globalPos());
}

// ---------------------------------------------------------------------------
// Drag & drop

void TimelineWidget::dragEnterEvent(QDragEnterEvent* e) {
    const QMimeData* m = e->mimeData();
    if (m->hasFormat("application/x-montage-media") || m->hasFormat("application/x-montage-effect") || m->hasFormat(kSoundRangeMime) ||
        m->hasUrls() || hasSequencePart(m))
        e->acceptProposedAction();
}

std::vector<TimelineWidget::Ghost> TimelineWidget::ghostsFor(const QMimeData* mime, const QPoint& pos) const {
    std::vector<Ghost> out;
    const Sequence* s = state_->sequence();
    if (!s) return out;
    if (hasSequencePart(mime)) {
        // Clips from another sequence: their lowest tracks land on the ones under the pointer (or the targets).
        edit::SequenceRange part;
        if (!sequencePartFromMime(state_->project(), mime, nullptr, &part)) return out;
        auto row = rowAt(pos.y());
        const int vt = row && row->ref.kind == TrackKind::Video ? row->ref.index : state_->targetVideoTrack();
        const int at = row && row->ref.kind == TrackKind::Audio ? row->ref.index : state_->targetAudioTrack();
        int lowV = std::numeric_limits<int>::max(), lowA = lowV;
        for (const edit::ClipboardItem& it : part.clips) {
            int& low = it.track.kind == TrackKind::Video ? lowV : lowA;
            low = std::min(low, it.track.index);
        }
        const FrameTime f = frameRound(pos.x());
        for (const edit::ClipboardItem& it : part.clips) {
            const bool video = it.track.kind == TrackKind::Video;
            const int count = int(video ? s->videoTracks.size() : s->audioTracks.size());
            const int index = std::min((video ? vt : at) + it.track.index - (video ? lowV : lowA), count - 1);
            if (index >= 0) out.push_back({{it.track.kind, index}, f + it.clip.start, it.clip.duration});
        }
        // The earliest first: drops snap by it.
        std::stable_sort(out.begin(), out.end(), [](const Ghost& a, const Ghost& b) { return a.start < b.start; });
        return out;
    }
    if (SoundRange sound; soundRangeFromMime(mime, sound)) {
        // A stretch from the sound library: on the audio track under the pointer (or the target).
        if (s->audioTracks.empty()) return out;
        auto row = rowAt(pos.y());
        const int at = row && row->ref.kind == TrackKind::Audio ? row->ref.index : state_->targetAudioTrack();
        const FrameTime len = std::max<FrameTime>(1, FrameTime(std::ceil(double(sound.count) * s->fpsValue() / sound.rate - 1e-9)));
        out.push_back({{TrackKind::Audio, std::clamp(at, 0, int(s->audioTracks.size()) - 1)}, frameRound(pos.x()), len});
        return out;
    }
    auto refs = parseMediaMime(mime);
    if (refs.empty()) return out;
    auto row = rowAt(pos.y());
    int vt = row && row->ref.kind == TrackKind::Video ? row->ref.index : state_->targetVideoTrack();
    int at = row && row->ref.kind == TrackKind::Audio ? row->ref.index : state_->targetAudioTrack();
    FrameTime f = frameRound(pos.x());
    for (const auto& r : refs) {
        const MediaItem* m = state_->project().findMedia(r.id);
        if (!m) continue;
        FrameTime len = mediaFrames(*m, *s);
        if (m->kind == MediaKind::Sequence)
            if (const Sequence* n = state_->project().findSequence(m->sequenceId)) len = std::max<FrameTime>(1, n->duration());
        if (len >= kInfiniteFrames) len = FrameTime(std::llround(5 * s->fpsValue()));
        if (r.in >= 0 || r.out >= 0) len = (r.out >= 0 ? r.out + 1 : len) - std::max<FrameTime>(0, r.in);
        bool v = m->hasVideo || m->kind == MediaKind::Image || m->kind == MediaKind::Sequence;
        bool a = m->hasAudio && m->kind != MediaKind::Image;
        if (v) out.push_back({{TrackKind::Video, std::min(vt, int(s->videoTracks.size()) - 1)}, f, len});
        if (a) out.push_back({{TrackKind::Audio, std::min(at, int(s->audioTracks.size()) - 1)}, f, len});
        f += len;
    }
    return out;
}

void TimelineWidget::dragMoveEvent(QDragMoveEvent* e) {
    const QMimeData* m = e->mimeData();
    hoverPos_ = e->position().toPoint();
    if (m->hasFormat("application/x-montage-media") || m->hasFormat(kSoundRangeMime) || hasSequencePart(m)) {
        ghosts_ = ghostsFor(m, hoverPos_);
        // Snap the drop point (a range from a stacked timeline by its start, which may be a gap before its first clip).
        if (!ghosts_.empty()) {
            bool snapped = false;
            const FrameTime anchor = m->hasFormat(kSequenceRangeMime) ? frameRound(hoverPos_.x()) : ghosts_.front().start;
            FrameTime f = snapFrame(anchor, {}, &snapped);
            FrameTime shift = f - anchor;
            for (auto& g : ghosts_) g.start += shift;
        }
    } else {
        ghosts_.clear();
    }
    e->acceptProposedAction();
    viewport()->update();
}

void TimelineWidget::dragLeaveEvent(QDragLeaveEvent*) {
    ghosts_.clear();
    snapIndicator_ = -1;
    viewport()->update();
}

void TimelineWidget::dropMedia(const QMimeData* mime, const QPoint& pos, bool insertMode) {
    const Sequence* s = state_->sequence();
    auto refs = parseMediaMime(mime);
    auto ghosts = ghostsFor(mime, pos);
    if (refs.empty() || ghosts.empty() || !s) return;
    FrameTime start = snapFrame(ghosts.front().start, {});
    auto row = rowAt(pos.y());
    int vt = row && row->ref.kind == TrackKind::Video ? row->ref.index : state_->targetVideoTrack();
    int at = row && row->ref.kind == TrackKind::Audio ? row->ref.index : state_->targetAudioTrack();
    std::vector<Id> created;
    QString matched, nested;
    std::string space;  // (the colour space it took from the first of them)
    state_->apply(insertMode ? tr("Insert") : tr("Overwrite"), [&](Project& p, Sequence& sq) {
        FrameTime f = start;
        edit::Result last = edit::Result::fail("Nothing to place");
        TrackRef v{TrackKind::Video, std::min(vt, int(sq.videoTracks.size()) - 1)};
        TrackRef a{TrackKind::Audio, std::min(at, int(sq.audioTracks.size()) - 1)};
        // (what was marked, and where it was dropped, are counted at the rate the sequence had)
        const double was = sq.fpsValue();
        const std::string spaceWas = sq.colorSpace;
        if (const MediaItem* first = p.findMedia(refs.front().id); first && edit::matchSequenceToMedia(sq, *first))
            matched = QString::fromStdString(first->name);
        if (sq.colorSpace != spaceWas) space = sq.colorSpace;
        const double rate = sq.fpsValue() / was;
        if (rate != 1) f = FrameTime(std::llround(double(f) * rate));
        for (const auto& r : refs) {
            const MediaItem* m = p.findMedia(r.id);
            if (!m) continue;
            if (m->kind == MediaKind::Sequence && m->sequenceId == sq.id) {
                last = edit::Result::fail("A sequence cannot be placed inside itself");
                continue;
            }
            double in = r.in >= 0 ? double(r.in) * rate : 0.0;
            double out = r.out >= 0 ? double(r.out + 1) * rate : -1.0;
            // With Insert Sequences as Clips, a sequence at this frame rate comes in as its clips.
            const Sequence* src = m->kind == MediaKind::Sequence && state_->sequencesAsClips() ? p.findSequence(m->sequenceId) : nullptr;
            if (src && !(src->fps == sq.fps)) {
                src = nullptr;
                nested = QString::fromStdString(m->name);
            }
            auto res = src ? edit::placeSequenceClips(p, sq, m->sequenceId, FrameTime(in), r.out >= 0 ? FrameTime(out) : -1, f, v.index,
                                                      a.index, insertMode)
                           : edit::placeMedia(p, sq, r.id, f, in, out, v, a, insertMode);
            if (!res.ok) {
                last = res;
                continue;
            }
            last = res;
            created.insert(created.end(), res.created.begin(), res.created.end());
            const MediaItem* sub = r.subclip ? p.findMedia(r.subclip) : nullptr;
            for (Id id : res.created)
                if (Clip* c = edit::clipById(sq, id)) {
                    if (sub) c->name = sub->name;
                    f = std::max(f, c->end());
                }
        }
        if (!created.empty()) last.ok = true;
        return last;
    });
    if (!created.empty()) state_->setSelection(created);
    if (!matched.isEmpty() && !created.empty())
        state_->message(EditorState::matchedText(matched, space), 6000);
    else if (!nested.isEmpty() && !created.empty())
        state_->message(tr("%1 runs at another frame rate, so it went in nested").arg(nested), 6000);
}

void TimelineWidget::dropSequencePart(const QMimeData* mime, const QPoint& pos, bool insertMode) {
    Id from = 0;
    edit::SequenceRange part;
    if (!state_->sequence() || !sequencePartFromMime(state_->project(), mime, &from, &part)) return;
    // Snapped as the ghosts were: a range by its start, chosen clips by the earliest.
    FrameTime at = frameRound(pos.x());
    if (mime->hasFormat(kSequenceRangeMime)) at = snapFrame(at, {});
    else if (auto ghosts = ghostsFor(mime, pos); !ghosts.empty()) at += snapFrame(ghosts.front().start, {}) - ghosts.front().start;
    auto row = rowAt(pos.y());
    const int vt = row && row->ref.kind == TrackKind::Video ? row->ref.index : state_->targetVideoTrack();
    const int aud = row && row->ref.kind == TrackKind::Audio ? row->ref.index : state_->targetAudioTrack();
    std::vector<Id> created;
    state_->apply(insertMode ? tr("Insert from Sequence") : tr("Overwrite from Sequence"), [&](Project& p, Sequence& sq) {
        const Sequence* src = p.findSequence(from);
        if (!src) return edit::Result::fail("Unknown sequence");
        if (edit::sequenceUses(p, from, sq.id)) return edit::Result::fail("A sequence cannot be placed inside itself");
        if (!(src->fps == sq.fps)) return edit::Result::fail("That sequence runs at another frame rate");
        edit::Result r = edit::pasteRange(p, sq, part, at, vt, aud, insertMode);
        created = r.created;
        return r;
    });
    if (!created.empty()) state_->setSelection(created);
}

void TimelineWidget::dropEffect(const QString& typeQ, const QPoint& pos) {
    const Sequence* s = state_->sequence();
    if (s && typeQ.startsWith(QStringLiteral("preset:"))) {
        // An effect preset dropped on a clip of its kind: its effects added to that clip.
        EffectPreset preset;
        const Hit hit = hitTest(pos);
        const auto loc = hit.clip ? edit::locate(*s, hit.clip) : std::nullopt;
        if (!presets::load(typeQ.mid(7), preset) || !loc || (loc->track.kind == TrackKind::Video) != preset.video) return;
        const Id clip = hit.clip;
        state_->edit(tr("Apply Preset %1").arg(QString::fromStdString(preset.name)), [clip, preset](Project& p, Sequence& sq) {
            Clip* c = edit::clipById(sq, clip);
            return c && applyPreset(p, *c, preset) > 0;
        });
        return;
    }
    std::string type = typeQ.toStdString();
    const EffectInfo* info = findEffectInfo(type);
    const bool plugin = plugins::isPluginType(type);
    // (an OpenFX plug-in: a clip effect, a transition or a generator, as it says)
    ofx::PluginDesc openFx;
    const bool ofxType = ofx::isOfxType(type) && ofx::Registry::instance().find(type.substr(std::char_traits<char>::length(ofx::kTypePrefix)), openFx);
    if ((!info && !plugin && !ofxType) || !s) return;
    if (type == "lens_correction") {
        // Which lens first (it goes first on the clip): Clip > Correct Lens...
        const Hit hit = hitTest(pos);
        if (hit.clip) correctLens(window(), state_, hit.clip);
        return;
    }
    if (!ensureEffectModel(window(), type)) return;
    s = state_->sequence();  // the download waited in an event loop
    if (!s) return;
    const EffectCategory category = plugin    ? EffectCategory::AudioFilter
                                    : ofxType ? (openFx.transition()  ? EffectCategory::VideoTransition
                                                 : openFx.generator() ? EffectCategory::Generator
                                                                      : EffectCategory::VideoFilter)
                                              : info->category;
    const QString name = QString::fromStdString(plugins::effectTypeName(type));
    Hit h = hitTest(pos);
    auto row = rowAt(pos.y());
    switch (category) {
        case EffectCategory::VideoFilter:
        case EffectCategory::AudioFilter: {
            if (!h.clip) return;
            auto loc = edit::locate(*s, h.clip);
            bool wantVideo = category == EffectCategory::VideoFilter;
            if (!loc || (loc->track.kind == TrackKind::Video) != wantVideo) {
                state_->message(wantVideo ? tr("Drop video effects onto video clips") : tr("Drop audio effects onto audio clips"));
                return;
            }
            Id id = h.clip;
            // Bandwidth Extension: the models the clip's cut-off needs.
            if (type == "bandwidth_extension")
                if (const Clip* c = edit::clipById(*s, id); c && !ensureBandwidthModels(window(), state_->project(), *s, *c)) return;
            if (!(s = state_->sequence())) return;  // (a download waits in an event loop)
            QString error;
            state_->edit(tr("Add %1").arg(name), [id, type, &error](Project& p, Sequence& sq) {
                Clip* c = edit::clipById(sq, id);
                if (!c) return false;
                std::string err;
                auto e = plugins::makeEffectOfType(p, type, &err);
                if (!e) {
                    error = QString::fromStdString(err);
                    return false;
                }
                c->effects.push_back(*e);
                return true;
            });
            if (!error.isEmpty()) state_->message(tr("Could not load %1: %2").arg(name, error));
            state_->setSelection({id}, false);
            break;
        }
        case EffectCategory::VideoTransition:
        case EffectCategory::AudioTransition: {
            if (!h.clip) return;
            const Clip* c = edit::clipById(*s, h.clip);
            FrameTime f = frameRound(pos.x());
            edit::Edge edge = (f - c->start) < (c->end() - f) ? edit::Edge::In : edit::Edge::Out;
            Id id = h.clip;
            FrameTime dur = FrameTime(std::llround(s->fpsValue()));
            state_->apply(tr("Add Transition"), [=](Project& p, Sequence& sq) { return edit::addTransition(p, sq, id, edge, type, dur); });
            break;
        }
        case EffectCategory::Generator: {
            int vt = row && row->ref.kind == TrackKind::Video ? row->ref.index : state_->targetVideoTrack();
            FrameTime f = snapFrame(frameRound(pos.x()), {});
            FrameTime len = FrameTime(std::llround(5 * s->fpsValue()));
            std::vector<Id> created;
            state_->apply(tr("Add %1").arg(info ? language::engine(info->displayName) : name), [&](Project& p, Sequence& sq) {
                Clip c = makeGeneratorClip(p, type, len);
                c.start = f;
                auto r = edit::overwrite(p, sq, {TrackKind::Video, std::min(vt, int(sq.videoTracks.size()) - 1)}, c);
                created = r.created;
                return r;
            });
            if (!created.empty()) state_->setSelection(created);
            break;
        }
        default: break;
    }
}

void TimelineWidget::dropEvent(QDropEvent* e) {
    const QMimeData* m = e->mimeData();
    QPoint pos = e->position().toPoint();
    bool insertMode = e->modifiers() & Qt::ControlModifier;
    ghosts_.clear();
    SoundRange sound;
    if (m->hasFormat("application/x-montage-media")) {
        dropMedia(m, pos, insertMode);
    } else if (soundRangeFromMime(m, sound)) {
        // Just the stretch, to the sample, where its ghost was.
        const auto ghosts = ghostsFor(m, pos);
        if (!ghosts.empty()) {
            QString error;
            if (state_->placeSound(sound.path, sound.first, sound.count, sound.rate, snapFrame(ghosts.front().start, {}), ghosts.front().track.index,
                                   insertMode, &error).empty())
                state_->message(error, 6000);
        }
    } else if (hasSequencePart(m)) {
        dropSequencePart(m, pos, insertMode);
    } else if (m->hasFormat("application/x-montage-effect")) {
        dropEffect(QString::fromUtf8(m->data("application/x-montage-effect")), pos);
    } else if (m->hasUrls()) {
        QStringList files;
        for (const QUrl& u : m->urls())
            if (u.isLocalFile()) files << u.toLocalFile();
        QStringList errors;
        auto ids = state_->importFiles(files, &errors);
        if (!errors.isEmpty()) state_->message(errors.join("; "), 8000);
        if (!ids.empty()) {
            QStringList parts;
            for (Id id : ids) parts << QString::number(id);
            QMimeData md;
            md.setData("application/x-montage-media", parts.join(',').toUtf8());
            dropMedia(&md, pos, insertMode);
        }
    }
    snapIndicator_ = -1;
    e->acceptProposedAction();
    viewport()->update();
}

}  // namespace montage
