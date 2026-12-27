#include "ClipStripPanel.h"

#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QPixmap>
#include <QDropEvent>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSlider>
#include <QTreeWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "EditorState.h"
#include "Language.h"
#include "core/ColorGroups.h"
#include "core/EditOps.h"
#include "core/GradeGraph.h"
#include "core/GradeVersions.h"
#include "core/History.h"
#include "core/MediaLog.h"
#include "core/ProjectIO.h"
#include "core/WorkCount.h"
#include "render/Compositor.h"

namespace montage {

namespace {

constexpr int kThumbWidth = 256;  // drawn once, shown smaller in the strip
constexpr int kAround = 24;               // thumbnails drawn to either side of those in sight
constexpr size_t kMostThumbnails = 400;   // rows that keep theirs

struct Listed {
    const Clip* clip = nullptr;
    int track = 0;
};

// The picture clips in timeline order (then bottom track first).
std::vector<Listed> pictureClips(const Sequence& s) {
    std::vector<Listed> out;
    for (int i = 0; i < int(s.videoTracks.size()); ++i)
        for (const Clip& c : s.videoTracks[size_t(i)].clips)
            if (!(c.isGenerator() && (c.generator.type == "adjustment" || c.generator.type == "audio_viz")))
                out.push_back({&c, i});
    std::stable_sort(out.begin(), out.end(), [](const Listed& a, const Listed& b) { return a.clip->start != b.clip->start ? a.clip->start < b.clip->start : a.track < b.track; });
    return out;
}

constexpr int kRowKind = Qt::UserRole + 1;  // 0 a clip, 1 a group, 2 Not Grouped

// A grade of its own: grade effects (its Color filters, node effects) or a shared node in its graph.
bool clipGraded(const Clip& c) {
    std::vector<Effect> effects;
    std::vector<int> anchors;
    gradeOf(c, effects, anchors);
    bool shared = false;  // (in compound nodes too)
    forEachGradeNode(c.grade, [&](const GradeNode& n) { shared = shared || n.shared != 0; });
    return !effects.empty() || shared;
}

// Whether the strip's filter lets the clip through.
bool passes(const Sequence& s, const Clip& c, const QString& key) {
    if (key == QLatin1String("graded")) return clipGraded(c);
    if (key == QLatin1String("ungraded")) return !clipGraded(c);
    if (key == QLatin1String("flagged")) return c.colorLabel != 0;
    if (key.startsWith(QLatin1String("label:"))) return c.colorLabel == key.mid(6).toInt();
    if (key.startsWith(QLatin1String("group:"))) {
        const Id group = Id(key.mid(6).toULongLong());
        for (const ColorGroup* g : colorGroupsOf(s, c))
            if (g->id == group) return true;
        return false;
    }
    return true;
}

// The strip, whose thumbnails can be dragged before one another in the lightbox (the clips are listed again from the
// project once moved).
class StripList : public QListWidget {
public:
    using QListWidget::QListWidget;
    std::function<void(Id, Id)> dropped;

protected:
    void dropEvent(QDropEvent* e) override {
        const QListWidgetItem* at = itemAt(e->position().toPoint());
        const QListWidgetItem* moved = currentItem();
        e->setDropAction(Qt::IgnoreAction);
        e->accept();
        if (moved && moved != at && dropped)
            dropped(Id(moved->data(Qt::UserRole).toULongLong()), at ? Id(at->data(Qt::UserRole).toULongLong()) : 0);
    }
};

// The group rows, which take clips and groups dropped on them.
class GroupTree : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;
    std::function<bool(const std::vector<Id>&, Id)> dropped;

protected:
    void dropEvent(QDropEvent* e) override {
        QTreeWidgetItem* at = itemAt(e->position().toPoint());
        // (onto a clip: into its group)
        while (at && at->data(0, kRowKind).toInt() == 0) at = at->parent();
        std::vector<Id> moved;
        for (QTreeWidgetItem* item : selectedItems())
            if (item->data(0, kRowKind).toInt() != 2) moved.push_back(Id(item->data(0, Qt::UserRole).toULongLong()));
        e->setDropAction(Qt::IgnoreAction);  // (the rows are listed again from the project)
        e->accept();
        if (at && dropped) dropped(moved, at->data(0, kRowKind).toInt() == 1 ? Id(at->data(0, Qt::UserRole).toULongLong()) : 0);
    }
};

}  // namespace

ClipStripPanel::ClipStripPanel(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(4, 4, 4, 4);
    auto* top = new QHBoxLayout;
    lightbox_ = new QToolButton(this);
    lightbox_->setObjectName(QStringLiteral("lightbox"));
    lightbox_->setText(tr("Lightbox"));
    lightbox_->setCheckable(true);
    lightbox_->setToolTip(tr("Show the clips as a grid of larger thumbnails"));
    groups_ = new QToolButton(this);
    groups_->setObjectName(QStringLiteral("clipGroups"));
    groups_->setText(tr("Groups"));
    groups_->setCheckable(true);
    groups_->setToolTip(tr("Show the colour groups as rows: scenes, the angles in them, and their clips"));
    top->addWidget(new QLabel(tr("Clips"), this));
    filter_ = new QComboBox(this);
    filter_->setObjectName(QStringLiteral("stripFilter"));
    filter_->setToolTip(tr("Show only some of the clips"));
    top->addWidget(filter_);
    top->addStretch(1);
    top->addWidget(groups_);
    top->addWidget(lightbox_);
    v->addLayout(top);
    // Group Shots and what it is done with.
    groupBar_ = new QWidget(this);
    auto* bar = new QHBoxLayout(groupBar_);
    bar->setContentsMargins(0, 0, 0, 0);
    auto* run = new QPushButton(tr("Group Shots"), groupBar_);
    run->setObjectName(QStringLiteral("groupShots"));
    run->setToolTip(tr("Group the shots by camera angle and scene (groups made by hand and locked ones stay)"));
    sensitivity_ = new QSlider(Qt::Horizontal, groupBar_);
    sensitivity_->setObjectName(QStringLiteral("groupSensitivity"));
    sensitivity_->setRange(0, 100);
    sensitivity_->setValue(50);
    sensitivity_->setToolTip(tr("Sensitivity: higher makes more, closer angle groups"));
    bar->addWidget(run);
    bar->addWidget(new QLabel(tr("Sensitivity"), groupBar_));
    bar->addWidget(sensitivity_, 1);
    for (const auto& [name, text, tip] : {std::tuple{"splitGroup", tr("Split"), tr("The selected clips into a group of their own")},
                                          std::tuple{"joinGroups", tr("Join"), tr("The selected groups into the first of them")},
                                          std::tuple{"lockGroup", tr("Lock"), tr("Lock the selected groups (Group Shots leaves them as they are)")},
                                          std::tuple{"unlockGroup", tr("Unlock"), tr("Unlock the selected groups")}}) {
        auto* b = new QToolButton(groupBar_);
        b->setObjectName(QString::fromLatin1(name));
        b->setText(text);
        b->setToolTip(tip);
        bar->addWidget(b);
        const QString which = QString::fromLatin1(name);
        connect(b, &QToolButton::clicked, this, [this, which] {
            if (which == "splitGroup") splitSelected();
            else if (which == "joinGroups") joinSelected();
            else lockSelected(which == "lockGroup");
        });
    }
    connect(run, &QPushButton::clicked, this, [this] { emit groupShotsRequested(sensitivity()); });
    v->addWidget(groupBar_);
    auto* tree = new GroupTree(this);
    tree_ = tree;
    tree_->setObjectName(QStringLiteral("colorGroupTree"));
    tree_->setHeaderHidden(true);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setDragDropMode(QAbstractItemView::InternalMove);
    tree_->setDefaultDropAction(Qt::MoveAction);
    tree->dropped = [this](const std::vector<Id>& items, Id group) { return moveInto(items, group); };
    connect(tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) {
        const Sequence* s = state_->sequence();
        if (!s || item->data(0, kRowKind).toInt() != 0) return;
        const Clip* c = edit::clipById(*s, Id(item->data(0, Qt::UserRole).toULongLong()));
        if (!c) return;
        state_->setSelection({c->id}, false);
        if (!c->contains(state_->playhead())) state_->setPlayhead(c->start);
    });
    v->addWidget(tree_, 1);
    connect(groups_, &QToolButton::toggled, this, [this](bool on) { setGroupsShown(on); });
    auto* strip = new StripList(this);
    list_ = strip;
    strip->dropped = [this](Id moved, Id before) { reorder(moved, before); };
    list_->setObjectName(QStringLiteral("clipStrip"));
    list_->setViewMode(QListView::IconMode);
    list_->setMovement(QListView::Static);
    list_->setWordWrap(true);
    list_->setUniformItemSizes(true);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    v->addWidget(list_, 1);
    QPixmap blank(kThumbWidth, kThumbWidth * 9 / 16);
    blank.fill(QColor(40, 40, 40));
    blank_ = QIcon(blank);
    thumbs_.setMaxCost(64 * 1024);  // (KB)

    later_ = new QTimer(this);
    later_->setSingleShot(true);
    connect(later_, &QTimer::timeout, this, [this] {
        if (stale_ && inSight()) rebuild();
    });
    scrolled_ = new QTimer(this);
    scrolled_->setSingleShot(true);
    scrolled_->setInterval(80);
    connect(scrolled_, &QTimer::timeout, this, [this] {
        if (stale_) return;
        if (inSight()) requestThumbnails();
        else thumbsWanted_ = true;
    });
    for (const QScrollBar* bar : {list_->horizontalScrollBar(), list_->verticalScrollBar()}) {
        connect(bar, &QScrollBar::valueChanged, scrolled_, qOverload<>(&QTimer::start));
        connect(bar, &QScrollBar::rangeChanged, scrolled_, qOverload<>(&QTimer::start));
    }
    setLightbox(false);
    setGroupsShown(false);
    auto changed = [this] {
        stale_ = true;
        later_->start(400);
    };
    for (auto sig : {&EditorState::projectChanged, &EditorState::sequenceSwitched}) connect(state_, sig, this, changed);
    connect(state_, &EditorState::mediaFileChanged, this, [this, changed] {  // (the same file, its picture changed)
        thumbs_.clear();
        ++*generation_;
        drawing_.clear();
        for (Row& r : rows_) r.shown.clear();
        withThumbnail_.clear();
        changed();
    });
    connect(state_, &EditorState::playheadChanged, this, [this] { markCurrent(); });
    connect(lightbox_, &QToolButton::toggled, this, [this](bool on) { setLightbox(on); });
    connect(filter_, &QComboBox::currentIndexChanged, this, [this] { rebuild(); });
    connect(list_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        const Id id = Id(item->data(Qt::UserRole).toULongLong());
        const Sequence* s = state_->sequence();
        const Clip* c = s ? edit::clipById(*s, id) : nullptr;
        if (!c) return;
        state_->setSelection({id}, false);
        if (!c->contains(state_->playhead())) state_->setPlayhead(c->start);
    });
    rebuild();
}

void ClipStripPanel::setLightbox(bool on) {
    {
        const QSignalBlocker b(lightbox_);
        lightbox_->setChecked(on);
    }
    // The strip: one row, scrolled across; the lightbox: rows that fill the panel.
    list_->setFlow(QListView::LeftToRight);
    list_->setWrapping(on);
    // (in the lightbox a thumbnail dragged before another moves its clip)
    list_->setMovement(on ? QListView::Snap : QListView::Static);
    list_->setDragEnabled(on);
    list_->setAcceptDrops(on);
    list_->setDropIndicatorShown(on);
    list_->setDragDropMode(on ? QAbstractItemView::InternalMove : QAbstractItemView::NoDragDrop);
    list_->setResizeMode(on ? QListView::Adjust : QListView::Fixed);
    list_->setHorizontalScrollBarPolicy(on ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded);
    const QSize icon = on ? QSize(kThumbWidth, kThumbWidth * 9 / 16) : QSize(128, 72);
    list_->setIconSize(icon);
    list_->setGridSize(QSize(icon.width() + 16, icon.height() + 44));
    list_->doItemsLayout();
    markCurrent(true);
}

bool ClipStripPanel::lightbox() const { return lightbox_->isChecked(); }

void ClipStripPanel::setGroupsShown(bool on) {
    {
        const QSignalBlocker b(groups_);
        groups_->setChecked(on);
    }
    list_->setVisible(!on);
    lightbox_->setEnabled(!on);
    groupBar_->setVisible(on);
    tree_->setVisible(on);
    if (on) rebuildGroups();
    else scrolled_->start();
}

bool ClipStripPanel::groupsShown() const { return groups_->isChecked(); }

double ClipStripPanel::sensitivity() const { return sensitivity_->value() / 100.0; }

void ClipStripPanel::rebuildGroups() {
    const Sequence* s = state_->sequence();
    // (the rows open and selected stay so)
    std::set<std::pair<int, qulonglong>> selected;
    for (QTreeWidgetItem* item : tree_->selectedItems()) selected.insert({item->data(0, kRowKind).toInt(), item->data(0, Qt::UserRole).toULongLong()});
    const QSignalBlocker b(tree_);
    tree_->clear();
    if (!s) return;
    std::map<Id, int> numbers;
    std::unordered_map<Id, const Clip*> clipOf;
    const std::vector<Listed> listed = pictureClips(*s);
    int n = 0;
    for (const Listed& c : listed) numbers[c.clip->id] = ++n, clipOf[c.clip->id] = c.clip;
    for (const Track& t : s->videoTracks)
        for (const Clip& c : t.clips) clipOf.emplace(c.id, &c);
    auto clipRow = [&](QTreeWidgetItem* parent, Id id) {
        const auto it = clipOf.find(id);
        if (it == clipOf.end()) return;
        const Clip* c = it->second;
        auto* item = new QTreeWidgetItem(parent, {QStringLiteral("%1  %2  %3").arg(numbers[id]).arg(QString::fromStdString(formatTimecode(c->start, s->fps)),
                                                                                                     QString::fromStdString(c->name))});
        item->setData(0, Qt::UserRole, QVariant::fromValue<qulonglong>(id));
        item->setData(0, kRowKind, 0);
        item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
        item->setSelected(selected.count({0, qulonglong(id)}) > 0);
    };
    // Each group's shots and those of the groups inside it, and its own, in timeline order.
    std::map<Id, int> shotCount;
    std::map<Id, std::vector<std::pair<FrameTime, Id>>> own;
    for (const Track& t : s->videoTracks)
        for (const Clip& c : t.clips) {
            for (const ColorGroup* g : colorGroupsOf(*s, c)) ++shotCount[g->id];
            if (c.colorGroup) own[c.colorGroup].push_back({c.start, c.id});
        }
    for (auto& [g, clips] : own) std::sort(clips.begin(), clips.end());
    std::function<void(QTreeWidgetItem*, const ColorGroup&)> groupRow = [&](QTreeWidgetItem* parent, const ColorGroup& g) {
        const int shots = shotCount[g.id];
        const QString kind = g.kind == "scene" ? tr("scene") : g.kind == "angle" ? tr("angle") : tr("by hand");
        const QString text = tr("%1  (%2, %n shot(s))", "", shots).arg(QString::fromStdString(g.name), kind) + (g.locked ? tr("  locked") : QString());
        auto* item = parent ? new QTreeWidgetItem(parent, {text}) : new QTreeWidgetItem(tree_, {text});
        item->setData(0, Qt::UserRole, QVariant::fromValue<qulonglong>(g.id));
        item->setData(0, kRowKind, 1);
        QFont f = item->font(0);
        f.setBold(true);
        item->setFont(0, f);
        item->setSelected(selected.count({1, qulonglong(g.id)}) > 0);
        for (const ColorGroup& inner : s->colorGroups)
            if (inner.parent == g.id && inner.id != g.id) groupRow(item, inner);
        for (const auto& [at, c] : own[g.id]) clipRow(item, c);
    };
    for (const ColorGroup& g : s->colorGroups)
        if (!findColorGroup(*s, g.parent)) groupRow(nullptr, g);
    auto* loose = new QTreeWidgetItem(tree_, {tr("Not grouped")});
    loose->setData(0, kRowKind, 2);
    loose->setData(0, Qt::UserRole, QVariant::fromValue<qulonglong>(0));
    loose->setFlags(loose->flags() & ~Qt::ItemIsDragEnabled);
    for (const Listed& c : listed)
        if (!colorGroupOf(*s, *c.clip)) clipRow(loose, c.clip->id);
    tree_->expandAll();
}

std::vector<Id> ClipStripPanel::selectedRows(int kind) const {
    std::vector<Id> out;
    // (in the order listed)
    for (QTreeWidgetItemIterator it(tree_); *it; ++it)
        if ((*it)->isSelected() && (*it)->data(0, kRowKind).toInt() == kind) out.push_back(Id((*it)->data(0, Qt::UserRole).toULongLong()));
    return out;
}

bool ClipStripPanel::splitSelected() {
    const std::vector<Id> clips = selectedRows(0);
    if (clips.empty()) return false;
    return state_->edit(tr("Split Colour Group"), [clips](Project& p, Sequence& s) { return edit::splitColorGroup(p, s, clips).ok; });
}

bool ClipStripPanel::joinSelected() {
    const std::vector<Id> groups = selectedRows(1);
    if (groups.size() < 2) return false;
    return state_->edit(tr("Join Colour Groups"), [groups](Project&, Sequence& s) {
        return edit::joinColorGroups(s, groups.front(), std::vector<Id>(groups.begin() + 1, groups.end())).ok;
    });
}

bool ClipStripPanel::lockSelected(bool locked) {
    const std::vector<Id> groups = selectedRows(1);
    if (groups.empty()) return false;
    return state_->edit(locked ? tr("Lock Colour Group") : tr("Unlock Colour Group"), [groups, locked](Project&, Sequence& s) {
        bool any = false;
        for (Id g : groups) any = edit::setColorGroupLocked(s, g, locked).ok || any;
        return any;
    });
}

bool ClipStripPanel::moveInto(const std::vector<Id>& items, Id group) {
    const Sequence* now = state_->sequence();
    if (!now || items.empty()) return false;
    std::vector<Id> clips, groups;
    for (Id id : items) (findColorGroup(*now, id) ? groups : clips).push_back(id);
    return state_->edit(tr("Move into Colour Group"), [clips, groups, group](Project&, Sequence& s) {
        bool any = false;
        if (!clips.empty()) any = (group ? edit::addToColorGroup(s, clips, group) : edit::removeFromColorGroup(s, clips)).ok || any;
        for (Id g : groups) any = edit::setColorGroupParent(s, g, group).ok || any;
        return any;
    });
}

void ClipStripPanel::rebuildFilters() {
    const Sequence* s = state_->sequence();
    std::vector<std::pair<QString, QString>> offered = {{tr("All clips"), QStringLiteral("all")},
                                                         {tr("Graded"), QStringLiteral("graded")},
                                                         {tr("Not graded"), QStringLiteral("ungraded")},
                                                         {tr("Flagged"), QStringLiteral("flagged")}};
    if (s) {
        std::set<int> labels;
        for (const Listed& c : pictureClips(*s))
            if (c.clip->colorLabel) labels.insert(c.clip->colorLabel);
        for (int l : labels) offered.push_back({tr("Label: %1").arg(language::engine(labelName(l))), QStringLiteral("label:%1").arg(l)});
        for (const ColorGroup& g : s->colorGroups)
            offered.push_back({tr("Group: %1").arg(QString::fromStdString(g.name)), QStringLiteral("group:%1").arg(g.id)});
    }
    bool same = filter_->count() == int(offered.size());
    for (int i = 0; same && i < filter_->count(); ++i) same = filter_->itemText(i) == offered[size_t(i)].first && filter_->itemData(i).toString() == offered[size_t(i)].second;
    if (same) return;
    const QString keep = filter();
    const QSignalBlocker b(filter_);
    filter_->clear();
    for (const auto& [text, key] : offered) filter_->addItem(text, key);
    filter_->setCurrentIndex(std::max(0, filter_->findData(keep)));
}

void ClipStripPanel::setFilter(const QString& key) {
    rebuildFilters();
    filter_->setCurrentIndex(std::max(0, filter_->findData(key)));  // (rebuilds the strip)
    rebuild();
}

QString ClipStripPanel::filter() const { return filter_->currentIndex() >= 0 ? filter_->currentData().toString() : QStringLiteral("all"); }

QStringList ClipStripPanel::filters() const {
    ensureListed();
    QStringList keys;
    for (int i = 0; i < filter_->count(); ++i) keys << filter_->itemData(i).toString();
    return keys;
}

bool ClipStripPanel::markedGraded(Id clip) const {
    ensureListed();
    const int row = rowOf_.value(clip, -1);
    return row >= 0 && rows_[size_t(row)].graded;
}

bool ClipStripPanel::reorder(Id clip, Id before) {
    const Sequence* now = state_->sequence();
    if (!now || !clip || clip == before) return false;
    const auto from = edit::locate(*now, clip);
    const auto to = before ? edit::locate(*now, before) : from;
    if (!from || !to) return false;
    if (!(from->track == to->track)) {
        state_->message(tr("A clip moves along its own track: drop it before a clip on the same track"), 4000);
        return false;
    }
    // Swapped with its neighbours along the track (gaps and linked clips going with them) until it is there.
    return state_->apply(tr("Reorder Clip"), [clip, before](Project& p, Sequence& s) -> edit::Result {
        auto index = [&](Id id) {
            const auto l = edit::locate(s, id);
            return l ? int(l->index) : -1;
        };
        auto target = [&] {
            const auto l = edit::locate(s, clip);
            const Track* t = l ? trackAt(s, l->track) : nullptr;
            return before ? index(before) : t ? int(t->clips.size()) : -1;
        };
        int i = index(clip);
        if (i < 0 || target() < 0) return edit::Result::fail("No such clip");
        if (i == target() || i + 1 == target()) return edit::Result::fail("The clip is there already");
        while (i > target() || i + 1 < target()) {
            const edit::Result r = edit::swapClip(p, s, clip, i + 1 < target());
            if (!r.ok) return r;
            const int was = i;
            i = index(clip);
            if (i == was || i < 0) return edit::Result::fail("The clip cannot move there");
        }
        return {};
    });
}

std::vector<Id> ClipStripPanel::clips() const {
    ensureListed();
    std::vector<Id> out;
    for (const Row& r : rows_) out.push_back(r.id);
    return out;
}

bool ClipStripPanel::inSight() const { return isVisible() && !visibleRegion().isEmpty(); }

void ClipStripPanel::ensureListed() const {
    if (stale_) const_cast<ClipStripPanel*>(this)->rebuild();
}

void ClipStripPanel::paintEvent(QPaintEvent* e) {
    QWidget::paintEvent(e);
    // (in sight again after the project changed without it: shown, or its tab brought to the front)
    if (stale_) {
        if (!later_->isActive()) later_->start(0);
    } else if (std::exchange(thumbsWanted_, false)) {
        scrolled_->start();
    }
}

QString ClipStripPanel::keyOf(const Sequence& s, const Clip& clip, int track) const {
    // What the thumbnail shows: the clip (as saved), its media's file, the shared nodes it shows, its track, the
    // sequence's size and colour.
    QCryptographicHash h(QCryptographicHash::Sha1);
    h.addData(QByteArray::fromStdString(clipToJsonString(clip)));
    if (const MediaItem* m = state_->project().findMedia(clip.mediaId))
        h.addData(QByteArray::fromStdString("|" + m->path + "|" + m->proxyPath + "|" + m->colorOverride + "|" + m->sdrExpand));
    for (const SharedNode& n : sharedNodesUsed(s, clip))
        for (const Effect& e : n.effects) h.addData(QByteArray::fromStdString(effectToJsonString(e)));
    for (const ColorGroup* g : colorGroupsOf(s, clip)) {  // (its groups' grades, in nodes or not)
        for (const auto* chain : {&g->pre, &g->post})
            for (const Effect& e : *chain) h.addData(QByteArray::fromStdString("|g" + effectToJsonString(e)));
        for (const GradeGraph* graph : {&g->preGrade, &g->postGrade})
            if (!graph->empty()) h.addData(QByteArray::fromStdString("|gn" + gradeGraphToJsonString(*graph)));
    }
    // (the files its matte nodes read)
    auto mattes = [&](const GradeGraph& graph) {
        forEachGradeNode(graph, [&](const GradeNode& n) {
            if (const MediaItem* m = n.kind == "matte" ? state_->project().findMedia(n.media) : nullptr) h.addData(QByteArray::fromStdString("|m" + m->path));
        });
    };
    mattes(clip.grade);
    for (const ColorGroup* g : colorGroupsOf(s, clip)) {
        mattes(g->preGrade);
        mattes(g->postGrade);
    }
    h.addData(QStringLiteral("|%1|%2|%3x%4|%5").arg(s.id).arg(track).arg(s.width).arg(s.height).arg(QString::fromStdString(s.colorSpace)).toUtf8());
    return QString::fromLatin1(h.result().toHex());
}

void ClipStripPanel::writeRow(int row) {
    const Row& r = rows_[size_t(row)];
    const Sequence* s = state_->sequence();
    QListWidgetItem* item = list_->item(row);
    if (!s || !item) return;
    work::add(work::Kind::ClipStripRowsWritten);
    const QString name = QString::fromStdString(r.name);
    item->setText(QStringLiteral("%1%2  V%3  %4\n%5").arg(r.number).arg(r.graded ? QStringLiteral(" \u25CF") : QString()).arg(r.track + 1)
                      .arg(QString::fromStdString(formatTimecode(r.start, s->fps)), name));
    item->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(r.id));
    item->setToolTip(r.graded ? tr("%1 (graded)").arg(name) : name);
}

void ClipStripPanel::rebuild() {
    stale_ = false;
    later_->stop();
    rebuildFilters();
    const QString shown = filter();
    const Sequence* s = state_->sequence();
    const QSignalBlocker b(list_);
    std::vector<Row> next;
    if (s) {
        int n = 0;
        for (const Listed& c : pictureClips(*s)) {
            ++n;  // (numbered as the sequence has them, whatever is shown)
            if (passes(*s, *c.clip, shown)) next.push_back({c.clip->id, n, c.track, c.clip->start, clipGraded(*c.clip), c.clip->name, {}});
        }
    }
    // The rows before and after those that came, went or changed places stay, with their thumbnails.
    const double fps = s ? s->fps.toDouble() : 0;
    const size_t had = rows_.size(), now = next.size(), most = std::min(had, now);
    size_t front = 0, back = 0;
    while (front < most && rows_[front].id == next[front].id) ++front;
    while (back < most - front && rows_[had - 1 - back].id == next[now - 1 - back].id) ++back;
    list_->setUpdatesEnabled(false);
    if (std::max(had, now) - front - back > 200) {
        list_->clear();
        front = back = 0;
        rows_.clear();
    }
    const int currentWas = list_->currentRow();
    const size_t gone = rows_.size() - front - back, came = now - front - back;
    for (size_t i = 0; i < gone; ++i) delete list_->takeItem(int(front + gone - 1 - i));
    for (size_t i = 0; i < came; ++i) list_->insertItem(int(front + i), new QListWidgetItem(blank_, QString()));
    std::vector<Row> was = std::exchange(rows_, std::move(next));
    rowOf_.clear();
    rowOf_.reserve(qsizetype(now));
    for (size_t i = 0; i < now; ++i) {
        const Row* old = i < front ? &was[i] : i >= now - back ? &was[was.size() - (now - i)] : nullptr;
        if (old) rows_[i].shown = old->shown;
        rowOf_.insert(rows_[i].id, int(i));
        if (!old || fps != fps_ || !old->sameText(rows_[i])) writeRow(int(i));
    }
    fps_ = fps;
    list_->setUpdatesEnabled(true);
    markCurrent(list_->currentRow() != currentWas);  // (rows before it came or went: kept in sight)
    requestThumbnails();
    if (groupsShown()) rebuildGroups();
}

void ClipStripPanel::setThumbnail(int row, const QString& key, const QImage& image) {
    Row& r = rows_[size_t(row)];
    if (r.shown.isEmpty()) withThumbnail_.push_back(r.id);
    r.shown = key;
    const QSignalBlocker b(list_);
    list_->item(row)->setIcon(QIcon(QPixmap::fromImage(image)));
}

void ClipStripPanel::requestThumbnails() {
    thumbsWanted_ = false;
    const Sequence* s = state_->sequence();
    if (!s || rows_.empty() || groupsShown()) return;
    // Those in sight first, then as many to either side, where the next look goes (from the start where none is).
    const int count = int(rows_.size());
    const QRect view = list_->viewport()->rect();
    int first = -1, last = -1;
    for (int i = 0; i < count; ++i)
        if (list_->visualItemRect(list_->item(i)).intersects(view)) {
            if (first < 0) first = i;
            last = i;
        }
    if (first < 0) first = 0, last = -1;
    std::vector<int> wanted;
    for (int i = first; i <= last; ++i) wanted.push_back(i);
    for (int k = 1; k <= kAround; ++k) {
        if (last + k < count) wanted.push_back(last + k);
        if (first - k >= 0) wanted.push_back(first - k);
    }
    std::unordered_map<Id, const Clip*> clips;
    for (const Listed& c : pictureClips(*s)) clips.emplace(c.clip->id, c.clip);
    struct Job {
        QString key;
        int track = 0;
        FrameTime at = 0;
    };
    std::vector<Job> jobs;
    bool more = false;
    waiting_.clear();
    for (const int i : wanted) {
        const Row& r = rows_[size_t(i)];
        const auto it = clips.find(r.id);
        if (it == clips.end()) continue;  // (gone since: listed again in a moment)
        const Clip& c = *it->second;
        const QString key = keyOf(*s, c, r.track);
        if (key == r.shown) continue;
        if (const QImage* had = thumbs_.object(key)) {
            setThumbnail(i, key, *had);
            continue;
        }
        std::vector<Id>& rows = waiting_[key];
        if (rows.empty()) {
            jobs.push_back({key, r.track, c.start + c.duration / 2});
            more = more || !drawing_.contains(key);
        }
        rows.push_back(r.id);
    }
    // As many rows out of sight keep theirs as fit in a few dozen megabytes.
    for (size_t left = withThumbnail_.size(); withThumbnail_.size() > kMostThumbnails && left > 0; --left) {
        const Id id = withThumbnail_.front();
        withThumbnail_.pop_front();
        const int row = rowOf_.value(id, -1);
        if (row < 0 || rows_[size_t(row)].shown.isEmpty()) continue;
        if (row >= first - kAround && row <= last + kAround) {
            withThumbnail_.push_back(id);
            continue;
        }
        const QSignalBlocker b(list_);
        rows_[size_t(row)].shown.clear();
        list_->item(row)->setIcon(blank_);
    }
    if (!more && !jobs.empty()) return;  // (those being drawn are the ones wanted)
    const int generation = ++*generation_;
    drawing_.clear();
    if (jobs.empty()) return;
    for (const Job& j : jobs) drawing_.insert(j.key);
    // Drawn from a copy, away from the interface; a newer listing makes these stale.
    auto project = std::make_shared<const Project>(state_->project());
    const Id seq = s->id;
    QPointer<ClipStripPanel> self(this);
    std::weak_ptr<std::atomic<int>> current = generation_;
    (void)QtConcurrent::run([project, seq, jobs, generation, self, current] {
        const Sequence* sq = project->findSequence(seq);
        for (const Job& j : jobs) {
            if (const auto g = current.lock(); !g || g->load() != generation || !sq) return;
            RenderOptions o;
            o.scale = std::min(1.0, double(kThumbWidth) / std::max(1, sq->width));
            o.displaySpace = "rec709";
            o.soloVideoTrack = j.track;
            const Image img = renderProgramFrame(*project, *sq, j.at, o);
            QImage q(img.width, img.height, QImage::Format_RGBA8888);
            if (img.width > 0) toRgba8(img, q.bits(), size_t(q.bytesPerLine()));
            QMetaObject::invokeMethod(
                qApp, [self, current, generation, key = j.key, q] {
                    const auto g = current.lock();
                    if (!self || !g || g->load() != generation) return;
                    self->thumbs_.insert(key, new QImage(q), std::max<qsizetype>(1, q.sizeInBytes() / 1024));
                    self->drawing_.remove(key);
                    for (const Id id : self->waiting_.take(key))
                        if (const int row = self->rowOf_.value(id, -1); row >= 0) self->setThumbnail(row, key, q);
                },
                Qt::QueuedConnection);
        }
    });
}

void ClipStripPanel::markCurrent(bool scroll) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    // The top picture clip at the playhead (not a track matte's hidden source).
    int row = -1;
    const std::vector<bool> mattes = hiddenMatteTracks(*s, state_->playhead());
    for (int i = int(s->videoTracks.size()) - 1; i >= 0 && row < 0; --i)
        if (!mattes[size_t(i)])
            if (const Clip* c = edit::clipAt(*s, TrackRef{TrackKind::Video, i}, state_->playhead())) row = rowOf_.value(c->id, -1);
    if (row == list_->currentRow() && (row < 0 || list_->item(row)->isSelected())) {
        if (scroll && row >= 0) list_->scrollToItem(list_->item(row));
        return;
    }
    const QSignalBlocker b(list_);
    if (row < 0) {
        list_->clearSelection();
        return;
    }
    list_->setCurrentRow(row);
    list_->scrollToItem(list_->item(row));
}

}  // namespace montage
