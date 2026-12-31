#include "StoryRow.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDragEnterEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <map>
#include <optional>

#include "EditorState.h"
#include "Theme.h"
#include "ThumbnailCache.h"

namespace montage {

namespace {

constexpr int kLabelWidth = 64;
constexpr int kMargin = 4;
constexpr int kSmallRow = 28;
constexpr int kStoryRow = 72;
constexpr int kEdgeGrab = 5;

enum class Row { Titles, Story, Music, Voice };

std::vector<Id> mediaIds(const QMimeData* m) {
    std::vector<Id> out;
    if (!m || !m->hasFormat(QStringLiteral("application/x-montage-media"))) return out;
    for (const QString& part : QString::fromUtf8(m->data(QStringLiteral("application/x-montage-media"))).split(',', Qt::SkipEmptyParts)) {
        bool ok = false;
        const Id id = part.toULongLong(&ok);
        if (ok && id) out.push_back(id);
    }
    return out;
}

QString clipName(const Project& p, const Clip& c) {
    if (c.generator.type == "title") return QString::fromStdString(c.generator.s("text", "Title"));
    if (!c.name.empty()) return QString::fromStdString(c.name);
    if (const MediaItem* m = p.findMedia(c.mediaId)) return QString::fromStdString(m->name);
    return {};
}

}  // namespace

// ---- The painted rows ---------------------------------------------------------------------------------------------------

class StoryCanvas : public QWidget {
public:
    explicit StoryCanvas(StoryRow* row) : QWidget(row), row_(row) {
        setFocusPolicy(Qt::StrongFocus);
        setAcceptDrops(true);
        setMouseTracking(true);
        setObjectName(QStringLiteral("storyCanvas"));
        setAccessibleName(StoryRow::tr("Story row"));
        setMinimumHeight(rowTop(Row::Voice) + kSmallRow + kMargin);
    }

    static int rowTop(Row r) {
        switch (r) {
            case Row::Titles: return kMargin;
            case Row::Story: return kMargin * 2 + kSmallRow;
            case Row::Music: return kMargin * 3 + kSmallRow + kStoryRow;
            case Row::Voice: return kMargin * 4 + kSmallRow * 2 + kStoryRow;
        }
        return 0;
    }
    static int rowHeight(Row r) { return r == Row::Story ? kStoryRow : kSmallRow; }

    double fps() const {
        const Sequence* s = row_->state_->sequence();
        return s ? std::max(1.0, s->fpsValue()) : 25.0;
    }
    int xOf(FrameTime f) const { return kLabelWidth + int(std::lround(double(f) / fps() * row_->pps_)); }
    FrameTime frameAt(int x) const { return std::max<FrameTime>(0, FrameTime(std::llround(double(x - kLabelWidth) * fps() / row_->pps_))); }
    FrameTime framesFor(int dx) const { return FrameTime(std::llround(double(dx) * fps() / row_->pps_)); }

    const std::vector<simple::RowClip>& clips(Row r) const {
        const simple::Story& st = row_->story_;
        return r == Row::Titles ? st.titles : r == Row::Story ? st.story : r == Row::Music ? st.music : st.voice;
    }
    QRect rectOf(Row r, const simple::RowClip& c) const {
        const int x0 = xOf(c.start), x1 = std::max(x0 + 3, xOf(c.start + c.duration));
        return QRect(x0, rowTop(r), x1 - x0 - 1, rowHeight(r));
    }
    std::optional<std::pair<Row, simple::RowClip>> hit(const QPoint& p) const {
        for (Row r : {Row::Titles, Row::Story, Row::Music, Row::Voice})
            for (const simple::RowClip& c : clips(r))
                if (rectOf(r, c).contains(p)) return std::pair{r, c};
        return std::nullopt;
    }
    std::optional<Row> rowAt(const QPoint& p) const {
        for (Row r : {Row::Titles, Row::Story, Row::Music, Row::Voice})
            if (p.y() >= rowTop(r) && p.y() < rowTop(r) + rowHeight(r)) return r;
        return std::nullopt;
    }
    // The other clip of a music, voice or titles row under `at` while `moving` is dragged there (it is dropped on it:
    // the two change places), or 0.
    Id rowClipAt(Row r, const QPoint& at, Id moving) const {
        if (r == Row::Story) return 0;
        for (const simple::RowClip& c : clips(r))
            if (c.clip != moving && rectOf(r, c).contains(at)) return c.clip;
        return 0;
    }
    // Where a story clip dropped at x goes: the number of story clips (other than `moving`) whose middle is before x.
    int storyIndexAt(int x, Id moving = 0) const {
        int k = 0;
        for (const simple::RowClip& c : clips(Row::Story))
            if (c.clip != moving && xOf(c.start + c.duration / 2) < x) ++k;
        return k;
    }
    QRect clipRect(Id id) const {
        for (Row r : {Row::Titles, Row::Story, Row::Music, Row::Voice})
            for (const simple::RowClip& c : clips(r))
                if (c.clip == id) return rectOf(r, c);
        return {};
    }
    void updateSize() {
        FrameTime end = 0;
        for (Row r : {Row::Titles, Row::Story, Row::Music, Row::Voice})
            for (const simple::RowClip& c : clips(r)) end = std::max(end, c.start + c.duration);
        setMinimumWidth(xOf(end) + 240);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter g(this);
        g.fillRect(rect(), theme::kPanel);
        const EditorState* st = row_->state_;
        const Sequence* s = st->sequence();
        const Project& p = st->project();
        const struct {
            Row row;
            QString label;
            QColor colour;
        } rows[] = {{Row::Titles, StoryRow::tr("Titles"), theme::kGeneratorClip},
                    {Row::Story, StoryRow::tr("Story"), theme::kVideoClip},
                    {Row::Music, StoryRow::tr("Music"), theme::kAudioClip},
                    {Row::Voice, StoryRow::tr("Voice"), theme::kAudioClip.darker(115)}};
        QFont small = font();
        small.setPointSizeF(std::max(6.0, small.pointSizeF() * 0.8));
        for (const auto& r : rows) {
            const int top = rowTop(r.row), h = rowHeight(r.row);
            g.fillRect(QRect(kLabelWidth, top, width() - kLabelWidth, h), theme::kPanelAlt);
            g.setPen(theme::kTextDim);
            g.drawText(QRect(4, top, kLabelWidth - 8, h), Qt::AlignVCenter | Qt::AlignLeft, r.label);
            if (!s) continue;
            for (const simple::RowClip& c : clips(r.row)) {
                const Clip* clip = edit::clipById(*s, c.clip);
                if (!clip) continue;
                QRect box = rectOf(r.row, c);
                if (drag_ && drag_->clip == c.clip) box.translate(drag_->trim ? 0 : drag_->dx, 0);
                g.fillRect(box, r.colour);
                if (r.row == Row::Story && !clip->isGenerator())
                    if (const MediaItem* m = p.findMedia(clip->mediaId); m && !m->path.empty()) {
                        const double sec = clip->sourceFrameAt(clip->start + clip->duration / 2) / s->fpsValue();
                        const int th = box.height() - 4, tw = std::max(8, std::min(box.width() - 4, th * 16 / 9));
                        const QImage img = ThumbnailCache::instance().get(QString::fromStdString(m->path), m->kind == MediaKind::Image ? 0 : sec,
                                                                          tw, th, 1.0, m->colorSpace);
                        if (!img.isNull()) g.drawImage(QRect(box.left() + 2, box.top() + 2, tw, th), img);
                    }
                g.setPen(theme::kText);
                g.setFont(small);
                g.drawText(box.adjusted(4, 2, -4, -2), Qt::AlignLeft | (r.row == Row::Story ? Qt::AlignBottom : Qt::AlignVCenter),
                           g.fontMetrics().elidedText(clipName(p, *clip), Qt::ElideRight, std::max(0, box.width() - 8)));
                if (c.fullModeWork) {
                    // The "edited in Full mode" badge in the clip's corner (its tooltip says what was done).
                    QString b = StoryRow::tr("Edited in Full mode");
                    if (g.fontMetrics().horizontalAdvance(b) + 10 > box.width()) b = StoryRow::tr("Full");
                    const int bw = g.fontMetrics().horizontalAdvance(b) + 6, bh = g.fontMetrics().height();
                    const QRect badge(box.right() - bw - 1, box.top() + 1, bw, bh);
                    if (box.width() > bw + 4) {
                        g.fillRect(badge, theme::kSnap);
                        g.setPen(Qt::black);
                        g.drawText(badge, Qt::AlignCenter, b);
                    }
                }
                g.setFont(font());
                if (st->isSelected(c.clip)) {
                    g.setPen(QPen(theme::kSelection, 2));
                    g.drawRect(box.adjusted(1, 1, -1, -1));
                }
            }
        }
        // Where a dragged story clip would go: after the k-th of the other story clips (before them all for 0).
        if (drag_ && !drag_->trim && drag_->row == Row::Story && drag_->moved) {
            const int k = storyIndexAt(drag_->at.x(), drag_->clip);
            std::vector<simple::RowClip> others;
            for (const simple::RowClip& c : clips(Row::Story))
                if (c.clip != drag_->clip) others.push_back(c);
            const int x = k == 0 ? (others.empty() ? kLabelWidth : xOf(others.front().start)) : xOf(others[size_t(k - 1)].start + others[size_t(k - 1)].duration);
            g.fillRect(QRect(x - 1, rowTop(Row::Story) - 2, 3, kStoryRow + 4), theme::kAccent);
        }
        // A music, voice or title clip dragged onto another of its row: that one is outlined (they change places).
        if (drag_ && !drag_->trim && drag_->moved)
            if (const Id on = rowClipAt(drag_->row, drag_->at, drag_->clip)) {
                g.setPen(QPen(theme::kAccent, 2));
                g.setBrush(Qt::NoBrush);
                g.drawRect(clipRect(on).adjusted(1, 1, -1, -1));
            }
        if (dropAt_ >= 0) g.fillRect(QRect(dropAt_ - 1, 0, 3, height()), theme::kAccent);
        if (s) {
            const int x = xOf(st->playhead());
            g.fillRect(QRect(x, 0, 1, height()), theme::kPlayhead);
        }
        if (hasFocus()) {
            g.setPen(QPen(theme::kAccent, 1, Qt::DotLine));
            g.drawRect(rect().adjusted(0, 0, -1, -1));
        }
    }

    void mousePressEvent(QMouseEvent* e) override {
        setFocus(Qt::MouseFocusReason);
        if (e->button() != Qt::LeftButton) return;
        const QPoint at = e->position().toPoint();
        if (auto h = hit(at)) {
            row_->state_->setSelection({h->second.clip});
            if (!row_->readOnly()) {
                const QRect box = rectOf(h->first, h->second);
                Drag d;
                d.clip = h->second.clip;
                d.row = h->first;
                d.from = at;
                d.at = at;
                if (box.width() > kEdgeGrab * 3) {
                    if (at.x() <= box.left() + kEdgeGrab) d.trim = true, d.edge = edit::Edge::In;
                    else if (at.x() >= box.right() - kEdgeGrab) d.trim = true, d.edge = edit::Edge::Out;
                }
                drag_ = d;
            }
            update();
            return;
        }
        row_->state_->clearSelection();
        if (at.x() >= kLabelWidth) row_->state_->setPlayhead(frameAt(at.x()));
        update();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        const QPoint at = e->position().toPoint();
        if (!drag_) {
            // Edge cursors where a drag trims.
            Qt::CursorShape shape = Qt::ArrowCursor;
            if (auto h = hit(at); h && !row_->readOnly()) {
                const QRect box = rectOf(h->first, h->second);
                if (box.width() > kEdgeGrab * 3 && (at.x() <= box.left() + kEdgeGrab || at.x() >= box.right() - kEdgeGrab)) shape = Qt::SizeHorCursor;
                else shape = Qt::OpenHandCursor;
            }
            setCursor(shape);
            return;
        }
        drag_->at = at;
        drag_->dx = at.x() - drag_->from.x();
        if (std::abs(drag_->dx) > 3) drag_->moved = true;
        update();
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton || !drag_) return;
        const Drag d = *drag_;
        drag_.reset();
        update();
        if (!d.moved) return;
        if (d.trim) row_->trimClip(d.clip, d.edge, framesFor(d.dx));
        else if (d.row == Row::Story) row_->moveClip(d.clip, storyIndexAt(d.at.x(), d.clip));
        else if (const Id on = rowClipAt(d.row, d.at, d.clip)) row_->swapOnRow(d.clip, on);
        else row_->moveOnRow(d.clip, framesFor(d.dx));
    }
    void keyPressEvent(QKeyEvent* e) override {
        const auto& story = clips(Row::Story);
        const Id sel = row_->state_->focusClip();
        int k = -1;
        for (size_t i = 0; i < story.size(); ++i)
            if (story[i].clip == sel) k = int(i);
        switch (e->key()) {
            case Qt::Key_Delete:
            case Qt::Key_Backspace:
                row_->deleteSelected();
                return;
            case Qt::Key_Left:
            case Qt::Key_Right: {
                if (story.empty()) break;
                const int step = e->key() == Qt::Key_Left ? -1 : 1;
                if ((e->modifiers() & Qt::ControlModifier) && k >= 0) {
                    row_->moveClip(sel, std::clamp(k + step, 0, int(story.size()) - 1));
                } else {
                    const int to = std::clamp(k < 0 ? 0 : k + step, 0, int(story.size()) - 1);
                    row_->state_->setSelection({story[size_t(to)].clip});
                    row_->state_->setPlayhead(story[size_t(to)].start);
                }
                return;
            }
            default: break;
        }
        QWidget::keyPressEvent(e);
    }
    void wheelEvent(QWheelEvent* e) override {
        if (e->modifiers() & Qt::ControlModifier) {
            row_->setPixelsPerSecond(row_->pps_ * (e->angleDelta().y() > 0 ? 1.25 : 0.8));
            e->accept();
            return;
        }
        QWidget::wheelEvent(e);
    }
    bool event(QEvent* e) override {
        if (e->type() == QEvent::ToolTip) {
            auto* he = static_cast<QHelpEvent*>(e);
            const Sequence* s = row_->state_->sequence();
            if (auto h = hit(he->pos()); h && s)
                if (const Clip* c = edit::clipById(*s, h->second.clip)) {
                    QString tip = clipName(row_->state_->project(), *c);
                    if (h->second.fullModeWork) {
                        QStringList why;
                        for (const std::string& w : simple::fullModeWorkOf(row_->state_->project(), *s, c->id)) why << QString::fromStdString(w);
                        tip += QLatin1Char('\n') + StoryRow::tr("Edited in Full mode: %1").arg(why.join(QStringLiteral(", ")));
                    }
                    setToolTip(tip);
                    return QWidget::event(e);
                }
            setToolTip(QString());
        }
        return QWidget::event(e);
    }
    void dragEnterEvent(QDragEnterEvent* e) override {
        if (!row_->readOnly() && !mediaIds(e->mimeData()).empty()) e->acceptProposedAction();
    }
    void dragMoveEvent(QDragMoveEvent* e) override {
        if (row_->readOnly() || mediaIds(e->mimeData()).empty()) return;
        if (rowAt(e->position().toPoint()) == Row::Titles) {  // (the titles row holds titles only)
            e->ignore();
            dropAt_ = -1;
            update();
            return;
        }
        dropAt_ = e->position().toPoint().x();
        e->acceptProposedAction();
        update();
    }
    void dragLeaveEvent(QDragLeaveEvent*) override {
        dropAt_ = -1;
        update();
    }
    void dropEvent(QDropEvent* e) override {
        dropAt_ = -1;
        update();
        const std::vector<Id> ids = mediaIds(e->mimeData());
        if (row_->readOnly() || ids.empty()) return;
        const QPoint at = e->position().toPoint();
        dropMedia(ids, rowAt(at).value_or(Row::Story), at.x());
        e->acceptProposedAction();
    }

public:
    // Media dropped on a row at x: on the story between the clips there; on the music or voice row at that time. The
    // titles row takes titles only (Add title): nothing is added there.
    bool dropMedia(const std::vector<Id>& ids, Row r, int x) {
        if (r == Row::Titles) {
            row_->state_->message(StoryRow::tr("The titles row holds titles: drop pictures and videos on the story row"), 6000);
            return false;
        }
        if (r == Row::Story) return row_->addMediaAt(ids, storyIndexAt(x));
        const FrameTime at = frameAt(x);
        return row_->state_->apply(r == Row::Music ? StoryRow::tr("Add Music") : StoryRow::tr("Add Voice"), [&](Project& p, Sequence& s) {
            edit::Result res = edit::Result::fail({});
            FrameTime when = at;
            for (Id id : ids) {
                edit::Result one = r == Row::Music ? simple::addMusic(p, s, id, when) : simple::addVoice(p, s, id, when);
                if (!one.ok) continue;
                res = one;
                for (Id c : one.created)
                    if (const Clip* k = edit::clipById(s, c)) when = std::max(when, k->end());
            }
            return res;
        });
    }

private:
    struct Drag {
        Id clip = 0;
        Row row = Row::Story;
        QPoint from, at;
        int dx = 0;
        bool moved = false, trim = false;
        edit::Edge edge = edit::Edge::In;
    };
    StoryRow* row_;
    std::optional<Drag> drag_;
    int dropAt_ = -1;
};

// ---- StoryRow -----------------------------------------------------------------------------------------------------------

StoryRow::StoryRow(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    setObjectName(QStringLiteral("storyRow"));
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(4);

    complexBar_ = new QWidget(this);
    complexBar_->setObjectName(QStringLiteral("storyTooComplex"));
    auto* cb = new QHBoxLayout(complexBar_);
    cb->setContentsMargins(6, 4, 6, 4);
    complexText_ = new QLabel(complexBar_);
    complexText_->setWordWrap(true);
    copyButton_ = new QPushButton(tr("Make a simple copy"), complexBar_);
    copyButton_->setObjectName(QStringLiteral("makeSimpleCopy"));
    copyButton_->setToolTip(tr("Make a new version of this cut that Simple mode can edit; this one is left as it is"));
    fullButton_ = new QPushButton(tr("Open in Full mode"), complexBar_);
    fullButton_->setObjectName(QStringLiteral("openInFullMode"));
    cb->addWidget(complexText_, 1);
    cb->addWidget(copyButton_);
    cb->addWidget(fullButton_);
    complexBar_->setStyleSheet(QStringLiteral("#storyTooComplex { background: %1; border-radius: 4px; }").arg(theme::kPanelAlt.name()));
    v->addWidget(complexBar_);
    connect(copyButton_, &QPushButton::clicked, this, [this] { makeSimpleCopy(); });
    connect(fullButton_, &QPushButton::clicked, this, &StoryRow::openInFullMode);

    auto* tools = new QHBoxLayout;
    tools->setContentsMargins(0, 0, 0, 0);
    auto tool = [&](const QString& text, const char* name, const QString& tip) {
        auto* b = new QToolButton(this);
        b->setText(text);
        b->setObjectName(QString::fromLatin1(name));
        b->setToolTip(tip);
        b->setAccessibleName(text);
        b->setToolButtonStyle(Qt::ToolButtonTextOnly);
        tools->addWidget(b);
        return b;
    };
    splitButton_ = tool(tr("Split"), "storySplit", tr("Split the clip at the playhead"));
    deleteButton_ = tool(tr("Delete"), "storyDelete", tr("Delete the selected clip; the clips after it close the gap"));
    titleButton_ = tool(tr("Add title"), "storyAddTitle", tr("Add a title at the playhead"));
    tools->addStretch(1);
    v->addLayout(tools);
    connect(splitButton_, &QToolButton::clicked, this, [this] { splitAtPlayhead(); });
    connect(deleteButton_, &QToolButton::clicked, this, [this] { deleteSelected(); });
    connect(titleButton_, &QToolButton::clicked, this, [this] { addTitle(); });

    canvas_ = new StoryCanvas(this);
    scroll_ = new QScrollArea(this);
    scroll_->setObjectName(QStringLiteral("storyScroll"));
    scroll_->setWidget(canvas_);
    scroll_->setWidgetResizable(true);
    scroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_->setMinimumHeight(canvas_->minimumHeight() + scroll_->horizontalScrollBar()->sizeHint().height() + 4);
    v->addWidget(scroll_, 1);

    for (auto sig : {&EditorState::projectChanged, &EditorState::sequenceSwitched})
        connect(state_, sig, this, [this] { refresh(); });
    connect(state_, &EditorState::selectionChanged, this, [this] {
        const Sequence* s = state_->sequence();
        const bool editable = s && complex_.isEmpty() && !state_->readOnly();
        deleteButton_->setEnabled(editable && !state_->selectedClips().empty());
        canvas_->update();
    });
    connect(state_, &EditorState::playheadChanged, canvas_, [this] { canvas_->update(); });
    connect(&ThumbnailCache::instance(), &ThumbnailCache::ready, canvas_, [this] { canvas_->update(); });
    refresh();
}

QWidget* StoryRow::canvas() const { return canvas_; }
QRect StoryRow::clipRect(Id clip) const { return canvas_->clipRect(clip); }

void StoryRow::setPixelsPerSecond(double pps) {
    pps_ = std::clamp(pps, 2.0, 400.0);
    canvas_->updateSize();
}

void StoryRow::refresh() {
    const Sequence* s = state_->sequence();
    story_ = s ? simple::storyOf(state_->project(), *s) : simple::Story{};
    complex_ = s ? QString::fromStdString(simple::tooComplex(state_->project(), *s)) : QString();
    complexBar_->setVisible(!complex_.isEmpty());
    complexText_->setText(tr("This cut is too complex to show simply, so it is shown as it plays and cannot be changed here. %1").arg(complex_));
    const bool editable = s && complex_.isEmpty() && !state_->readOnly();
    splitButton_->setEnabled(editable);
    deleteButton_->setEnabled(editable && !state_->selectedClips().empty());
    titleButton_->setEnabled(editable);
    canvas_->updateSize();
}

bool StoryRow::addMedia(const std::vector<Id>& media) { return addMediaAt(media, -1); }

bool StoryRow::addMediaAt(const std::vector<Id>& media, int index) {
    if (readOnly() || media.empty()) return false;
    std::vector<Id> added;
    const bool ok = state_->apply(tr("Add to Story"), [&](Project& p, Sequence& s) {
        edit::Result res = edit::Result::fail(tr("Nothing could be added to the story").toStdString());
        int at = index;
        for (Id id : media) {
            const MediaItem* m = p.findMedia(id);
            const bool picture = m && (m->hasVideo || m->kind == MediaKind::Image);
            edit::Result one = simple::addToStory(p, s, id, at < 0 ? 1 << 30 : at);
            if (!one.ok) {
                if (media.size() == 1) res = one;
                continue;
            }
            res = one;
            if (!one.created.empty()) added.push_back(one.created.front());
            if (picture && at >= 0) ++at;
        }
        return res;
    });
    if (ok && !added.empty()) state_->setSelection({added.back()});
    return ok;
}

bool StoryRow::splitAtPlayhead() {
    if (readOnly()) return false;
    const FrameTime t = state_->playhead();
    return state_->apply(tr("Split Clip"), [t](Project& p, Sequence& s) { return simple::splitAt(p, s, t); });
}

bool StoryRow::deleteSelected() {
    if (readOnly()) return false;
    const Id clip = state_->focusClip();
    if (!clip) return false;
    return state_->apply(tr("Delete Clip"), [clip](Project& p, Sequence& s) { return simple::removeClip(p, s, clip); });
}

bool StoryRow::addTitle() {
    if (readOnly()) return false;
    const FrameTime t = state_->playhead();
    std::vector<Id> made;
    const bool ok = state_->apply(tr("Add Title"), [&](Project& p, Sequence& s) {
        edit::Result r = simple::addTitle(p, s, t, tr("Title").toStdString());
        made = r.created;
        return r;
    });
    if (ok && !made.empty()) state_->setSelection({made.front()});
    return ok;
}

bool StoryRow::addTitleStyle(const starter::TitleStyle& style) {
    if (readOnly()) return false;
    const FrameTime t = state_->playhead();
    std::vector<Id> made;
    const bool ok = state_->apply(tr("Add Title"), [&](Project& p, Sequence& s) {
        edit::Result r = simple::addTitle(p, s, t, {});
        Clip* c = r.ok && !r.created.empty() ? edit::clipById(s, r.created.front()) : nullptr;
        if (!c) return r.ok ? edit::Result::fail("No title made") : r;
        c->generator = starter::titleEffect(style, c->generator.id);  // (its own id kept)
        made = r.created;
        return r;
    });
    if (ok && !made.empty()) state_->setSelection({made.front()});
    return ok;
}

bool StoryRow::moveClip(Id clip, int index) {
    if (readOnly()) return false;
    return state_->apply(tr("Move Clip"), [=](Project& p, Sequence& s) { return simple::moveInStory(p, s, clip, index); });
}

bool StoryRow::trimClip(Id clip, edit::Edge edge, FrameTime delta) {
    if (readOnly()) return false;
    return state_->apply(tr("Trim Clip"), [=](Project& p, Sequence& s) { return simple::trimClip(p, s, clip, edge, delta); });
}

bool StoryRow::moveOnRow(Id clip, FrameTime delta) {
    if (readOnly()) return false;
    return state_->apply(tr("Move Clip"), [=](Project& p, Sequence& s) { return simple::moveOnRow(p, s, clip, delta); });
}

bool StoryRow::swapOnRow(Id clip, Id other) {
    if (readOnly()) return false;
    return state_->apply(tr("Swap Clips"), [=](Project& p, Sequence& s) { return simple::swapOnRow(p, s, clip, other); });
}

bool StoryRow::makeSimpleCopy() {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    const Id from = s->id;
    Id made = 0;
    int leftOut = 0;
    const bool ok = state_->edit(tr("Make a Simple Copy"), [&](Project& p, Sequence&) {
        made = simple::makeSimpleCopy(p, from, &leftOut);
        if (made) {
            p.findSequence(made)->playhead = p.findSequence(from)->playhead;
            p.activeSequence = from;  // (switched to below, as the window switches to any sequence)
        }
        return made != 0;
    });
    if (!ok) return false;
    state_->setActiveSequence(made);
    state_->message(leftOut ? tr("Made a simple copy; %n clip(s) Simple cannot show were left out of it", "", leftOut)
                            : tr("Made a simple copy"),
                    6000);
    return true;
}

// ---- StoryClipSettings --------------------------------------------------------------------------------------------------

StoryClipSettings::StoryClipSettings(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    setObjectName(QStringLiteral("storyClipSettings"));
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(4, 4, 4, 4);
    heading_ = new QLabel(this);
    heading_->setObjectName(QStringLiteral("clipSettingsHeading"));
    heading_->setWordWrap(true);
    v->addWidget(heading_);
    badge_ = new QLabel(tr("Edited in Full mode"), this);
    badge_->setObjectName(QStringLiteral("editedInFullMode"));
    badge_->setStyleSheet(QStringLiteral("color: black; background: %1; border-radius: 3px; padding: 1px 4px;").arg(theme::kSnap.name()));
    badge_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    v->addWidget(badge_);
    form_ = new QWidget(this);
    auto* f = new QFormLayout(form_);
    f->setContentsMargins(0, 0, 0, 0);
    v->addWidget(form_);
    v->addStretch(1);
    auto row = [&](const QString& label, QWidget* w, const char* name) {
        w->setObjectName(QString::fromLatin1(name));
        w->setAccessibleName(label);
        auto* l = new QLabel(label, form_);
        l->setBuddy(w);
        f->addRow(l, w);
        rows_.push_back(w);
        return w;
    };

    auto* vol = new QWidget(form_);
    auto* vh = new QHBoxLayout(vol);
    vh->setContentsMargins(0, 0, 0, 0);
    volume_ = new QSlider(Qt::Horizontal, vol);
    volume_->setObjectName(QStringLiteral("simpleVolume"));
    volume_->setAccessibleName(tr("Volume"));
    volume_->setRange(-60, 12);
    volume_->setTracking(false);  // (one change when let go)
    volumeText_ = new QLabel(vol);
    volumeText_->setMinimumWidth(QFontMetrics(font()).horizontalAdvance(QStringLiteral("-60 dB ")));
    vh->addWidget(volume_, 1);
    vh->addWidget(volumeText_);
    row(tr("Volume"), vol, "simpleVolumeRow");
    connect(volume_, &QSlider::sliderMoved, this, [this](int db) { volumeText_->setText(tr("%1 dB").arg(db)); });
    connect(volume_, &QSlider::valueChanged, this, [this](int db) {
        const Id c = clip_;
        change(tr("Volume"), [c, db](Project& p, Sequence& s) { return simple::setVolume(p, s, c, db); });
    });

    speed_ = new QComboBox(form_);
    speed_->addItem(tr("Half"), 0.5);
    speed_->addItem(tr("Normal"), 1.0);
    speed_->addItem(tr("Double"), 2.0);
    row(tr("Speed"), speed_, "simpleSpeed");
    connect(speed_, &QComboBox::activated, this, [this](int k) {
        const Id c = clip_;
        const double sp = speed_->itemData(k).toDouble();
        change(tr("Speed"), [c, sp](Project& p, Sequence& s) { return simple::setSpeed(p, s, c, sp); });
    });

    fit_ = new QComboBox(form_);
    fit_->addItem(tr("Fit"));
    fit_->addItem(tr("Fill"));
    fit_->setToolTip(tr("Fit shows the whole picture; Fill fills the frame, cropping the edges"));
    row(tr("Picture"), fit_, "simpleFit");
    connect(fit_, &QComboBox::activated, this, [this](int k) {
        const Id c = clip_;
        change(tr("Fit or Fill"), [c, k](Project& p, Sequence& s) { return simple::setFill(p, s, c, k == 1); });
    });

    text_ = new QLineEdit(form_);
    row(tr("Text"), text_, "simpleText");
    connect(text_, &QLineEdit::editingFinished, this, [this] {
        const Id c = clip_;
        const std::string t = text_->text().toStdString();
        change(tr("Title Text"), [c, t](Project& p, Sequence& s) { return simple::setText(p, s, c, t); });
    });

    look_ = new QComboBox(form_);
    look_->addItem(tr("None"), QString());
    const std::map<std::string, QString> lookNames = {{"warm", tr("Warm")}, {"cool", tr("Cool")}, {"vivid", tr("Vivid")},
                                                      {"faded", tr("Faded")}, {"black_white", tr("Black and white")}};
    for (const simple::Look& l : simple::looks()) {
        const auto it = lookNames.find(l.id);
        look_->addItem(it != lookNames.end() ? it->second : QString::fromStdString(l.name), QString::fromStdString(l.id));
    }
    row(tr("Look"), look_, "simpleLook");
    connect(look_, &QComboBox::activated, this, [this](int k) {
        const Id c = clip_;
        const std::string id = look_->itemData(k).toString().toStdString();
        change(tr("Look"), [c, id](Project& p, Sequence& s) { return simple::setLook(p, s, c, id); });
    });

    fadeIn_ = new QCheckBox(tr("Fade in"), form_);
    row(tr("Start"), fadeIn_, "simpleFadeIn");
    connect(fadeIn_, &QCheckBox::clicked, this, [this](bool on) {
        const Id c = clip_;
        change(tr("Fade In"), [c, on](Project& p, Sequence& s) { return simple::setFade(p, s, c, edit::Edge::In, on); });
    });
    fadeOut_ = new QCheckBox(tr("Fade out"), form_);
    row(tr("End"), fadeOut_, "simpleFadeOut");
    connect(fadeOut_, &QCheckBox::clicked, this, [this](bool on) {
        const Id c = clip_;
        change(tr("Fade Out"), [c, on](Project& p, Sequence& s) { return simple::setFade(p, s, c, edit::Edge::Out, on); });
    });

    toNext_ = new QComboBox(form_);
    toNext_->addItem(tr("Cut"));
    toNext_->addItem(tr("Dissolve"));
    row(tr("To the next clip"), toNext_, "simpleToNext");
    connect(toNext_, &QComboBox::activated, this, [this](int k) {
        const Id c = clip_;
        change(k == 1 ? tr("Dissolve") : tr("Cut"), [c, k](Project& p, Sequence& s) { return simple::setDissolveAfter(p, s, c, k == 1); });
    });

    for (auto sig : {&EditorState::projectChanged, &EditorState::sequenceSwitched, &EditorState::selectionChanged})
        connect(state_, sig, this, [this] { refresh(); });
    refresh();
}

template <class F>
void StoryClipSettings::change(const QString& label, F&& fn) {
    if (!clip_) return;
    state_->apply(label, std::forward<F>(fn));
    refresh();  // (a refused change shows the setting as it is)
}

void StoryClipSettings::refresh() {
    const Sequence* s = state_->sequence();
    const Project& p = state_->project();
    clip_ = 0;
    std::optional<simple::RowClip> rc;
    TrackRef where;
    if (s)
        if (const Id focus = state_->focusClip())
            if (const auto loc = edit::locate(*s, focus)) {
                const Clip& fc = trackAt(*s, loc->track)->clips[loc->index];
                if (loc->track == simple::kStoryTrack || loc->track == simple::kTitleTrack ||
                    loc->track == simple::kMusicTrack || loc->track == simple::kVoiceTrack) {
                    where = loc->track;
                    const Id snd = where == simple::kStoryTrack ? simple::soundOf(*s, fc.id)
                                                                : (where.kind == TrackKind::Audio ? fc.id : 0);
                    rc = simple::RowClip{fc.id, snd, fc.start, fc.duration, simple::hasFullModeWork(p, *s, fc.id)};
                } else if (loc->track == simple::kSoundTrack && fc.linkGroup) {
                    if (const Clip* vc = edit::clipAt(*s, simple::kStoryTrack, fc.start);
                        vc && vc->linkGroup == fc.linkGroup && vc->start == fc.start && vc->duration == fc.duration &&
                        simple::soundOf(*s, vc->id) == fc.id) {
                        where = simple::kStoryTrack;
                        rc = simple::RowClip{vc->id, fc.id, vc->start, vc->duration, simple::hasFullModeWork(p, *s, vc->id)};
                    }
                }
            }
    const Clip* c = rc && s ? edit::clipById(*s, rc->clip) : nullptr;
    if (c) clip_ = c->id;
    heading_->setText(c ? QString::fromStdString(c->generator.type == "title" ? c->generator.s("text", "Title") : c->name)
                        : tr("Pick a clip in the story row to change it"));
    form_->setVisible(c != nullptr);
    badge_->setVisible(c && rc->fullModeWork);
    if (!c) return;
    const bool editable = s && simple::tooComplex(p, *s).empty() && !state_->readOnly();
    QStringList why;
    for (const std::string& w : simple::fullModeWorkOf(p, *s, c->id)) why << QString::fromStdString(w);
    badge_->setToolTip(tr("Made in Full mode and kept as it is: %1").arg(why.join(QStringLiteral(", "))));
    const bool story = where == simple::kStoryTrack, picture = where.kind == TrackKind::Video;
    const bool title = c->generator.type == "title";
    const Id sound = simple::soundOf(*s, c->id);
    const Clip* sc = sound ? edit::clipById(*s, sound) : nullptr;
    auto show = [&](QWidget* w, bool on) {
        // (its label too)
        if (auto* f = qobject_cast<QFormLayout*>(form_->layout())) f->setRowVisible(w, on);
        w->setEnabled(on && editable);
    };
    {
        QSignalBlocker b(volume_);
        const double db = simple::volumeOf(*s, c->id);
        volume_->setValue(int(std::lround(db)));
        volumeText_->setText(tr("%1 dB").arg(db, 0, 'f', std::fabs(db - std::round(db)) < 1e-9 ? 0 : 1));
        show(volume_->parentWidget(), sc != nullptr);
        const bool keyed = sc && sc->audio.params.count("gain_db") && sc->audio.params.at("gain_db").varies();
        volume_->setEnabled(!keyed);  // (a volume that changes over time is set in Full mode)
    }
    {
        QSignalBlocker b(speed_);
        const int k = speed_->findData(c->speed);
        speed_->setCurrentIndex(k);
        show(speed_, story && !c->isGenerator());
        speed_->setEnabled(speed_->isEnabled() && !c->ramped() && !c->reverse);
    }
    {
        QSignalBlocker b(fit_);
        const long fit = std::lround(c->motion.p("fit", 0, 0));
        const bool shown = simple::fitShown(*s, c->id);
        fit_->setCurrentIndex(shown ? int(fit) : -1);
        show(fit_, story && !c->isGenerator());
        // (keyed, under an expression or neither fit nor fill: set in Full mode, shown as neither, and left)
        fit_->setEnabled(fit_->isEnabled() && shown);
    }
    {
        QSignalBlocker b(text_);
        if (!text_->hasFocus()) text_->setText(QString::fromStdString(c->generator.s("text")));
        show(text_, title);
    }
    {
        QSignalBlocker b(look_);
        const std::string look = simple::lookOf(*s, c->id);
        const bool ours = c->effects.empty() || !look.empty();
        look_->setCurrentIndex(ours ? std::max(0, look_->findData(QString::fromStdString(look))) : -1);
        show(look_, picture && !title);
        look_->setEnabled(look_->isEnabled() && ours);
    }
    {
        QSignalBlocker b1(fadeIn_), b2(fadeOut_), b3(toNext_);
        fadeIn_->setChecked(story && simple::fadeOf(*s, c->id, edit::Edge::In));
        fadeOut_->setChecked(story && simple::fadeOf(*s, c->id, edit::Edge::Out));
        show(fadeIn_, story && simple::openEdge(*s, c->id, edit::Edge::In));
        show(fadeOut_, story && simple::openEdge(*s, c->id, edit::Edge::Out));
        // (a fade other than a dissolve was made in Full mode: shown unticked, and left)
        fadeIn_->setEnabled(fadeIn_->isEnabled() && !simple::fullModeFade(*s, c->id, edit::Edge::In));
        fadeOut_->setEnabled(fadeOut_->isEnabled() && !simple::fullModeFade(*s, c->id, edit::Edge::Out));
        const Id next = story ? simple::nextInStory(*s, c->id) : 0;
        // (a transition other than a dissolve was made in Full mode: shown as neither, and left)
        bool other = false;
        if (next)
            for (const Transition& t : s->videoTracks[0].transitions)
                if (t.clipA == c->id && t.clipB == next && t.type != "cross_dissolve") other = true;
        toNext_->setCurrentIndex(other ? -1 : simple::dissolveAfter(*s, c->id) ? 1 : 0);
        show(toNext_, next != 0);
        toNext_->setEnabled(toNext_->isEnabled() && !other);
    }
}

}  // namespace montage
