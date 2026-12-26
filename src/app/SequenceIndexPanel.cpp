#include "SequenceIndexPanel.h"
#include "Language.h"
#include "media/ImageSequence.h"

#include <QCheckBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>

#include "EditorState.h"
#include "Theme.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/History.h"
#include "core/WorkCount.h"

namespace montage {

SequenceIndexPanel::SequenceIndexPanel(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(4, 4, 4, 4);
    auto* top = new QHBoxLayout;
    filter_ = new QLineEdit(this);
    filter_->setObjectName(QStringLiteral("indexFilter"));
    filter_->setPlaceholderText(tr("Search clips and markers (name, colour, track, media, effects…)"));
    filter_->setClearButtonEnabled(true);
    top->addWidget(filter_, 1);
    count_ = new QLabel(this);
    count_->setObjectName(QStringLiteral("indexCount"));
    top->addWidget(count_);
    lay->addLayout(top);
    rolesBar_ = new QWidget(this);
    rolesBar_->setObjectName(QStringLiteral("indexRoles"));
    rolesBar_->setToolTip(tr("Audio roles: untick one to mute every clip with it"));
    auto* rolesLay = new QHBoxLayout(rolesBar_);
    rolesLay->setContentsMargins(0, 0, 0, 0);
    lay->addWidget(rolesBar_);
    table_ = new QTableWidget(0, Columns, this);
    table_->setObjectName(QStringLiteral("sequenceIndex"));
    table_->setHorizontalHeaderLabels(
        {tr("Name"), tr("Kind"), tr("Colour"), tr("Role"), tr("Track"), tr("Start"), tr("End"), tr("Duration"), tr("Source In"), tr("Media"), tr("Effects")});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::EditKeyPressed | QAbstractItemView::SelectedClicked);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setAlternatingRowColors(true);
    table_->setSortingEnabled(true);
    lay->addWidget(table_, 1);
    connect(filter_, &QLineEdit::textChanged, this, [this] { applyFilter(); });
    connect(table_, &QTableWidget::itemDoubleClicked, this, [this](QTableWidgetItem* item) {
        // As a row index among those shown.
        int shown = 0;
        for (int r = 0; r < item->row(); ++r) shown += !table_->isRowHidden(r);
        activateShown(shown);
    });
    connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (building_ || item->column() != Name) return;
        int shown = 0;
        for (int r = 0; r < item->row(); ++r) shown += !table_->isRowHidden(r);
        renameShown(shown, item->text());
    });
    soon_ = new QTimer(this);
    soon_->setSingleShot(true);
    soon_->setInterval(150);
    connect(soon_, &QTimer::timeout, this, [this] { ensureBuilt(); });
    connect(state_, &EditorState::projectChanged, this, &SequenceIndexPanel::rebuild);
    connect(state_, &EditorState::sequenceSwitched, this, &SequenceIndexPanel::rebuild);
    rebuild();
}

void SequenceIndexPanel::rebuild() {
    stale_ = true;
    if (isVisible()) soon_->start();
}

void SequenceIndexPanel::ensureBuilt() const {
    if (stale_) const_cast<SequenceIndexPanel*>(this)->build();
}

void SequenceIndexPanel::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    ensureBuilt();
}

void SequenceIndexPanel::build() {
    stale_ = false;
    soon_->stop();
    // The rows as the sequence is now: each clip, its markers where it shows them, the sequence's markers.
    std::vector<std::pair<Row, QStringList>> fresh;
    const Sequence* s = state_->sequence();
    if (s) {
        const Project& p = state_->project();
        auto tc = [&](FrameTime f) { return QString::fromStdString(formatTimecode(f, s->fps)); };
        auto addRow = [&](const Row& row, QStringList cells) {
            cells.insert(Color, row.color > 0 ? language::engine(theme::labelName(row.color)) : QString());
            cells.insert(Role, row.role);
            fresh.emplace_back(row, std::move(cells));
        };
        auto addTrack = [&](const montage::Track& t, const QString& label, bool video) {
            for (const Clip& c : t.clips) {
                const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
                QString name = QString::fromStdString(c.name);
                const QString media = m ? QFileInfo(QString::fromStdString(mediaFileOnDisk(m->path))).fileName() : QString();
                if (name.isEmpty()) name = media;
                QString kind = c.isGenerator() ? (c.generator.type.rfind("title", 0) == 0 ? tr("Title") : tr("Generator")) : video ? tr("Video") : tr("Audio");
                if (!c.enabled) kind += tr(" (off)");
                QStringList fx;
                for (const Effect& e : c.effects)
                    if (const EffectInfo* info = findEffectInfo(e.type)) fx << language::engine(info->displayName);
                Row row;
                row.clip = c.id;
                row.start = c.start;
                row.color = c.colorLabel;
                if (!video) row.role = QString::fromStdString(c.role);
                addRow(row, {name, kind, label, tc(c.start), tc(c.end()), tc(c.duration), c.isGenerator() ? QString() : tc(FrameTime(std::llround(c.sourceIn))),
                             media, fx.join(QStringLiteral(", "))});
                // The clip's markers, where the clip shows them.
                for (size_t i = 0; i < c.markers.size(); ++i) {
                    const Marker& mk = c.markers[i];
                    const FrameTime at = c.markerFrame(mk);
                    if (at < 0) continue;
                    Row mr;
                    mr.marker = true;
                    mr.clip = c.id;
                    mr.markerIndex = int(i);
                    mr.start = at;
                    mr.color = mk.color;
                    addRow(mr, {QString::fromStdString(mk.name), tr("Clip Marker"), label, tc(at), tc(at + mk.duration), tc(mk.duration), tc(mk.t), media,
                                QString::fromStdString(mk.comment)});
                }
            }
        };
        for (size_t i = 0; i < s->videoTracks.size(); ++i) addTrack(s->videoTracks[i], QStringLiteral("V%1").arg(i + 1), true);
        for (size_t i = 0; i < s->audioTracks.size(); ++i) addTrack(s->audioTracks[i], QStringLiteral("A%1").arg(i + 1), false);
        for (size_t i = 0; i < s->markers.size(); ++i) {
            const Marker& mk = s->markers[i];
            Row row;
            row.marker = true;
            row.markerIndex = int(i);
            row.start = mk.t;
            row.color = mk.color;
            addRow(row, {QString::fromStdString(mk.name), mk.chapter ? tr("Chapter") : tr("Marker"), QString(), tc(mk.t), tc(mk.t + mk.duration), tc(mk.duration), QString(),
                         QString(), QString::fromStdString(mk.comment)});
        }
    }
    const Id seq = s ? s->id : 0;
    auto keyOf = [](const Row& r) { return Key{r.marker, r.clip, r.markerIndex}; };

    // Most edits change a few rows of many: those are changed in place (a row whose sort column changes moves by
    // itself), rows gone are taken out and new ones put in. A table made for another sequence, or one changed through
    // and through, is made again whole.
    if (seq == builtFor_ && !keys_.empty()) {
        std::map<Key, size_t> now;
        for (size_t i = 0; i < fresh.size(); ++i) now.emplace(keyOf(fresh[i].first), i);
        size_t gone = 0, added = 0;
        for (const auto& [k, idx] : keys_) gone += !now.count(k);
        for (const auto& [k, i] : now) added += !keys_.count(k);
        if (gone + added <= std::max<size_t>(64, fresh.size() / 8)) {
            building_ = true;
            std::vector<QTableWidgetItem*> touched;  // (rows changed or put in: the filter looks at them again)
            std::vector<int> out;
            for (auto it = keys_.begin(); it != keys_.end();) {
                if (now.count(it->first)) {
                    ++it;
                    continue;
                }
                out.push_back(items_[it->second][Name]->row());
                items_[it->second] = {};
                free_.push_back(it->second);
                it = keys_.erase(it);
            }
            std::sort(out.begin(), out.end(), std::greater<>());
            for (int r : out) table_->removeRow(r);
            int changed = int(out.size());
            for (auto& [row, cells] : fresh) {
                const auto it = keys_.find(keyOf(row));
                if (it == keys_.end()) {
                    size_t idx = rows_.size();
                    if (free_.empty()) {
                        rows_.emplace_back();
                        cells_.emplace_back();
                        items_.emplace_back();
                    } else {
                        idx = free_.back();
                        free_.pop_back();
                    }
                    const int r = table_->rowCount();
                    table_->insertRow(r);
                    std::array<QTableWidgetItem*, Columns> items{};
                    for (int c = 0; c < Columns; ++c) items[size_t(c)] = makeItem(row, cells, c, idx);
                    // The sort column's item goes in last: with it the row moves to its place at once, and an item put
                    // in at r after that would take the place of another row's, which the table then deletes.
                    const int sorted = table_->horizontalHeader()->sortIndicatorSection();
                    for (int c = 0; c < Columns; ++c)
                        if (c != sorted) table_->setItem(r, c, items[size_t(c)]);
                    if (sorted >= 0 && sorted < Columns) table_->setItem(r, sorted, items[size_t(sorted)]);
                    rows_[idx] = row;
                    cells_[idx] = cells;
                    items_[idx] = items;
                    keys_.emplace(keyOf(row), idx);
                    touched.push_back(items[Name]);
                    ++changed;
                    continue;
                }
                const size_t idx = it->second;
                rows_[idx] = row;
                if (cells_[idx] == cells) continue;
                for (int c = 0; c < Columns; ++c) {
                    if (cells_[idx].value(c) == cells.value(c)) continue;
                    QTableWidgetItem* item = items_[idx][size_t(c)];
                    item->setText(cells.value(c));
                    if (c == Color) item->setData(Qt::DecorationRole, row.color > 0 ? QVariant(theme::labelColor(row.color)) : QVariant());
                }
                cells_[idx] = std::move(cells);
                touched.push_back(items_[idx][Name]);
                ++changed;
            }
            work::add(work::Kind::ClipListRowsChanged, changed);
            building_ = false;
            if (!filter_->text().trimmed().isEmpty())
                for (QTableWidgetItem* item : touched) filterRow(item->row());
            countShown();
            rebuildRoles();
            return;
        }
    }

    work::add(work::Kind::ClipListsBuilt);
    building_ = true;
    table_->setSortingEnabled(false);
    table_->setRowCount(0);
    rows_.clear();
    cells_.clear();
    items_.clear();
    keys_.clear();
    free_.clear();
    builtFor_ = seq;
    table_->setRowCount(int(fresh.size()));
    for (size_t i = 0; i < fresh.size(); ++i) {
        const auto& [row, cells] = fresh[i];
        std::array<QTableWidgetItem*, Columns> items{};
        for (int c = 0; c < Columns; ++c) {
            items[size_t(c)] = makeItem(row, cells, c, i);
            table_->setItem(int(i), c, items[size_t(c)]);
        }
        rows_.push_back(row);
        cells_.push_back(cells);
        items_.push_back(items);
        keys_.emplace(keyOf(row), i);
    }
    table_->setSortingEnabled(true);
    building_ = false;
    applyFilter();
    rebuildRoles();
}

QTableWidgetItem* SequenceIndexPanel::makeItem(const Row& row, const QStringList& cells, int c, size_t index) const {
    auto* item = new QTableWidgetItem(cells.value(c));
    if (c == Color && row.color > 0) item->setData(Qt::DecorationRole, theme::labelColor(row.color));
    if (c != Name) item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    if (c == Name) item->setData(Qt::UserRole, int(index));
    return item;
}

void SequenceIndexPanel::rebuildRoles() {
    auto* lay = static_cast<QHBoxLayout*>(rolesBar_->layout());
    while (QLayoutItem* item = lay->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->hide();
            w->deleteLater();  // a box may be the one whose toggle brought us here
        }
        delete item;
    }
    const Sequence* s = state_->sequence();
    rolesBar_->setVisible(s && !s->audioTracks.empty());
    if (!s) return;
    lay->addWidget(new QLabel(tr("Roles:"), rolesBar_));
    for (const std::string& r : edit::sequenceRoles(*s)) {
        const QString name = QString::fromStdString(r);
        auto* box = new QCheckBox(name, rolesBar_);
        box->setObjectName(QStringLiteral("role_") + name);
        language::keepUntranslated(box);  // (the project's own names for its roles)
        box->setChecked(!edit::roleMuted(*s, r));
        connect(box, &QCheckBox::toggled, this, [this, name](bool on) { setRoleHeard(name, on); });
        lay->addWidget(box);
    }
    lay->addStretch(1);
}

QStringList SequenceIndexPanel::roles() const {
    ensureBuilt();
    QStringList out;
    if (const Sequence* s = state_->sequence())
        for (const std::string& r : edit::sequenceRoles(*s)) out << QString::fromStdString(r);
    return out;
}

bool SequenceIndexPanel::roleHeard(const QString& role) const {
    const Sequence* s = state_->sequence();
    return s && !edit::roleMuted(*s, role.toStdString());
}

bool SequenceIndexPanel::setRoleHeard(const QString& role, bool heard) {
    const std::string r = role.toStdString();
    return state_->edit(heard ? tr("Unmute Role %1").arg(role) : tr("Mute Role %1").arg(role), [&](Project&, Sequence& s) {
        if (edit::roleMuted(s, r) == !heard) return false;
        edit::setRoleMuted(s, r, !heard);
        return true;
    });
}

void SequenceIndexPanel::applyFilter() {
    for (int r = 0; r < table_->rowCount(); ++r) filterRow(r);
    countShown();
}

void SequenceIndexPanel::filterRow(int r) {
    const QString f = filter_->text().trimmed();
    bool match = f.isEmpty();
    for (int c = 0; c < Columns && !match; ++c)
        if (const QTableWidgetItem* item = table_->item(r, c)) match = item->text().contains(f, Qt::CaseInsensitive);
    if (table_->isRowHidden(r) == match) table_->setRowHidden(r, !match);
}

void SequenceIndexPanel::countShown() {
    int shown = 0;
    for (int r = 0; r < table_->rowCount(); ++r) shown += !table_->isRowHidden(r);
    count_->setText(tr("%1 of %2").arg(shown).arg(table_->rowCount()));
}

void SequenceIndexPanel::setFilter(const QString& text) {
    ensureBuilt();
    filter_->setText(text);
}

int SequenceIndexPanel::rowCount() const {
    ensureBuilt();
    int n = 0;
    for (int r = 0; r < table_->rowCount(); ++r) n += !table_->isRowHidden(r);
    return n;
}

namespace {
int tableRow(const QTableWidget* t, int shown) {
    for (int r = 0; r < t->rowCount(); ++r)
        if (!t->isRowHidden(r) && shown-- == 0) return r;
    return -1;
}
}  // namespace

QString SequenceIndexPanel::cell(int row, int column) const {
    ensureBuilt();
    const int r = tableRow(table_, row);
    const QTableWidgetItem* item = r >= 0 ? table_->item(r, column) : nullptr;
    return item ? item->text() : QString();
}

void SequenceIndexPanel::activate(int row) {
    ensureBuilt();
    activateShown(row);
}

void SequenceIndexPanel::activateShown(int row) {
    const int r = tableRow(table_, row);
    if (r < 0) return;
    const Row& info = rows_[size_t(table_->item(r, Name)->data(Qt::UserRole).toInt())];
    if (!info.marker) state_->setSelection({info.clip});
    state_->setPlayhead(info.start);
}

bool SequenceIndexPanel::rename(int row, const QString& name) {
    ensureBuilt();
    return renameShown(row, name);
}

bool SequenceIndexPanel::renameShown(int row, const QString& name) {
    const int r = tableRow(table_, row);
    if (r < 0) return false;
    const Row info = rows_[size_t(table_->item(r, Name)->data(Qt::UserRole).toInt())];
    const std::string text = name.toStdString();
    return state_->edit(info.marker ? tr("Rename Marker") : tr("Rename Clip"), [&](Project&, Sequence& s) {
        if (info.marker) {
            std::vector<Marker>* list = &s.markers;
            if (info.clip) {
                Clip* c = edit::clipById(s, info.clip);
                if (!c) return false;
                list = &c->markers;
            }
            if (info.markerIndex < 0 || info.markerIndex >= int(list->size()) || (*list)[size_t(info.markerIndex)].name == text) return false;
            (*list)[size_t(info.markerIndex)].name = text;
            return true;
        }
        Clip* c = edit::clipById(s, info.clip);
        if (!c || c->name == text) return false;
        c->name = text;
        return true;
    });
}

}  // namespace montage
