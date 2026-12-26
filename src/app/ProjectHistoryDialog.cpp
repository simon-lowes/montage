#include "ProjectHistoryDialog.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <set>

#include "EditorState.h"
#include "core/History.h"
#include "core/ProjectCompat.h"
#include "core/ProjectIO.h"
#include "media/Decoder.h"

namespace montage {

namespace {

int clipCount(const Project& p) {
    int n = 0;
    for (const Sequence& s : p.sequences)
        for (TrackRef r : allTracks(s)) n += int(trackAt(s, r)->clips.size());
    return n;
}

QString changeText(const VersionDifference& d) {
    // The kind of change as the editor reads it.
    static const std::map<std::string, const char*> changes = {{"Added", QT_TRANSLATE_NOOP("montage::ProjectHistoryDialog", "Added")},
                                                               {"Removed", QT_TRANSLATE_NOOP("montage::ProjectHistoryDialog", "Removed")},
                                                               {"Trimmed", QT_TRANSLATE_NOOP("montage::ProjectHistoryDialog", "Trimmed")},
                                                               {"Moved", QT_TRANSLATE_NOOP("montage::ProjectHistoryDialog", "Moved")},
                                                               {"Changed", QT_TRANSLATE_NOOP("montage::ProjectHistoryDialog", "Changed")}};
    const auto it = changes.find(d.change);
    const QString change = it == changes.end() ? QString::fromStdString(d.change) : ProjectHistoryDialog::tr(it->second);
    switch (d.area) {
        case VersionDifference::SequenceArea: return ProjectHistoryDialog::tr("Sequence %1").arg(change.toLower());
        case VersionDifference::MarkerArea: return ProjectHistoryDialog::tr("Marker %1").arg(change.toLower());
        case VersionDifference::MediaArea: return ProjectHistoryDialog::tr("Media %1").arg(change.toLower());
        case VersionDifference::OtherArea: return ProjectHistoryDialog::tr("Other changes");
        case VersionDifference::ClipArea: break;
    }
    return change;
}

}  // namespace

ProjectHistoryDialog::ProjectHistoryDialog(EditorState* state, RecoveryManager* recovery, QWidget* parent)
    : QDialog(parent), state_(state), recovery_(recovery) {
    setObjectName(QStringLiteral("projectHistoryDialog"));
    setWindowTitle(tr("Project History"));
    resize(920, 620);
    auto* lay = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Versions of this project: each save, an auto-save every few minutes of editing, and versions kept "
                                "under a name. Pick one to compare it with the project now, or two to compare them."),
                             this);
    intro->setWordWrap(true);
    lay->addWidget(intro);
    where_ = new QLabel(this);
    where_->setObjectName(QStringLiteral("historyWhere"));
    where_->setWordWrap(true);
    where_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(where_);
    auto* split = new QSplitter(Qt::Vertical, this);
    list_ = new QTableWidget(0, VersionColumns, split);
    list_->setObjectName(QStringLiteral("historyVersions"));
    list_->setHorizontalHeaderLabels({tr("When"), tr("Kind"), tr("Name"), tr("Sequences"), tr("Clips")});
    list_->setSelectionBehavior(QAbstractItemView::SelectRows);
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list_->verticalHeader()->hide();
    list_->horizontalHeader()->setStretchLastSection(false);
    list_->horizontalHeader()->setSectionResizeMode(Name, QHeaderView::Stretch);
    auto* lower = new QWidget(split);
    auto* lowerLay = new QVBoxLayout(lower);
    lowerLay->setContentsMargins(0, 0, 0, 0);
    summary_ = new QLabel(lower);
    summary_->setObjectName(QStringLiteral("historySummary"));
    summary_->setWordWrap(true);
    table_ = new QTableWidget(0, DifferenceColumns, lower);
    table_->setObjectName(QStringLiteral("historyDifferences"));
    table_->setHorizontalHeaderLabels({tr("Change"), tr("Sequence"), tr("Item"), tr("Track"), tr("Timecode"), tr("Details")});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setStretchLastSection(true);
    lowerLay->addWidget(summary_);
    lowerLay->addWidget(table_, 1);
    split->addWidget(list_);
    split->addWidget(lower);
    lay->addWidget(split, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    compare_ = buttons->addButton(tr("Compare"), QDialogButtonBox::ActionRole);
    compare_->setObjectName(QStringLiteral("historyCompare"));
    compare_->setToolTip(tr("Compare the picked version with the project now, or two picked versions with each other"));
    restore_ = buttons->addButton(tr("Restore"), QDialogButtonBox::ActionRole);
    restore_->setObjectName(QStringLiteral("historyRestore"));
    restore_->setToolTip(tr("Bring the picked version back as the project, in one undo step; the project as it is now is kept "
                            "in the history first"));
    keep_ = buttons->addButton(tr("Keep Version…"), QDialogButtonBox::ActionRole);
    keep_->setObjectName(QStringLiteral("historyKeep"));
    keep_->setToolTip(tr("Keep the project as it is now as a version with a name of its own"));
    lay->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(list_, &QTableWidget::itemSelectionChanged, this, &ProjectHistoryDialog::updateButtons);
    connect(compare_, &QPushButton::clicked, this, [this] {
        std::set<int> rows;
        for (const QModelIndex& i : list_->selectionModel()->selectedRows()) rows.insert(i.row());
        if (rows.empty()) return;
        const int a = *rows.begin(), b = rows.size() > 1 ? *std::next(rows.begin()) : 0;
        compare(a, b);
    });
    connect(list_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) { compare(row, 0); });
    connect(restore_, &QPushButton::clicked, this, [this] {
        const QModelIndexList rows = list_->selectionModel()->selectedRows();
        if (rows.size() != 1) return;
        QString err;
        if (!restore(rows.first().row(), &err)) QMessageBox::warning(this, tr("Restore Version"), err);
    });
    connect(keep_, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Keep Version"), tr("Name:"), QLineEdit::Normal, QString(), &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        keep_->setEnabled(false);  // (until it is kept, in the background)
        recovery_->saveVersionSoon(QStringLiteral("named"), name, [self = QPointer<ProjectHistoryDialog>(this)](const QString& file, const QString& why) {
            if (!self) return;
            self->keep_->setEnabled(true);
            self->reload();
            if (file.isEmpty()) QMessageBox::warning(self, tr("Keep Version"), why);
        });
    });
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) { goTo(row); });
    reload();
}

void ProjectHistoryDialog::reload() {
    versions_ = recovery_->versions();
    const QString dir = QDir::toNativeSeparators(recovery_->historyDir());
    if (state_->filePath().isEmpty())
        where_->setText(tr("Kept on this computer, in %1, until the project is saved.").arg(dir));
    else if (!recovery_->historyFallback().isEmpty())
        where_->setText(tr("Kept on this computer, in %1, as the folder beside the project could not be used (%2).").arg(dir, recovery_->historyFallback()));
    else
        where_->setText(tr("Kept beside the project, in %1, so it moves with it. Auto-saves stay on this computer.").arg(dir));
    list_->setRowCount(0);
    for (int row = 0; row < versionCount(); ++row) {
        list_->insertRow(row);
        QString err;
        const Project* p = projectAt(row, &err);
        QStringList cells;
        if (row == 0) {
            cells << tr("Now") << tr("Current") << (state_->isModified() ? tr("with unsaved changes") : QString());
        } else {
            const RecoveryManager::Version& v = versions_[row - 1];
            cells << QLocale().toString(v.time, QLocale::ShortFormat) << RecoveryManager::kindText(v.kind)
                  << (v.kind == QLatin1String("restore") ? tr("before restoring the version of %1").arg(v.name) : v.name);
        }
        cells << (p ? QString::number(p->sequences.size()) : QString()) << (p ? QString::number(clipCount(*p)) : err);
        for (int col = 0; col < VersionColumns; ++col) list_->setItem(row, col, new QTableWidgetItem(cells.value(col)));
        if (row > 0) list_->item(row, When)->setToolTip(QDir::toNativeSeparators(versions_[row - 1].file));
    }
    list_->resizeColumnsToContents();
    updateButtons();
}

QString ProjectHistoryDialog::whereKept() const { return where_->text(); }

int ProjectHistoryDialog::versionCount() const { return int(versions_.size()) + 1; }

QString ProjectHistoryDialog::versionFile(int row) const { return row <= 0 || row > versions_.size() ? QString() : versions_[row - 1].file; }

QString ProjectHistoryDialog::versionCell(int row, int column) const {
    const QTableWidgetItem* item = list_->item(row, column);
    return item ? item->text() : QString();
}

const Project* ProjectHistoryDialog::projectAt(int row, QString* error) {
    if (row == 0) return &state_->project();
    const QString file = versionFile(row);
    if (file.isEmpty()) return nullptr;
    auto it = loaded_.find(file);
    if (it == loaded_.end()) {
        auto p = std::make_shared<Project>();
        std::string err;
        if (!loadProject(file.toStdString(), *p, &err, NewerProject::Read)) {
            if (error) *error = tr("Unreadable: %1").arg(QString::fromStdString(err));
            p.reset();
        } else {
            checkStereoMedia(*p);  // (saved by an older Montage: its media read as they were there, not relinked since)
        }
        it = loaded_.emplace(file, p).first;
    }
    if (!it->second && error && error->isEmpty()) *error = tr("Unreadable");
    return it->second.get();
}

bool ProjectHistoryDialog::compare(int rowA, int rowB) {
    // The list is newest first: the higher row is the older version (the project now, row 0, the newest).
    const int older = std::max(rowA, rowB), newer = std::min(rowA, rowB);
    differences_.clear();
    table_->setRowCount(0);
    QString err;
    const Project* a = projectAt(older, &err);
    const Project* b = projectAt(newer, &err);
    if (!a || !b || older == newer) {
        summary_->setText(older == newer ? tr("Pick two different versions to compare") : err);
        return false;
    }
    newerIsNow_ = newer == 0;
    differences_ = compareProjectVersions(*a, *b);
    for (const VersionDifference& d : differences_) {
        const int r = table_->rowCount();
        table_->insertRow(r);
        const QString tc = d.at >= 0 ? QString::fromStdString(formatTimecode(d.at, d.fps)) : QString();
        const QStringList cells{changeText(d),
                                QString::fromStdString(d.sequenceName),
                                QString::fromStdString(d.name),
                                QString::fromStdString(d.track),
                                tc,
                                QString::fromStdString(d.details)};
        for (int col = 0; col < DifferenceColumns; ++col) table_->setItem(r, col, new QTableWidgetItem(cells[col]));
    }
    table_->resizeColumnsToContents();
    auto label = [this](int row) { return row == 0 ? tr("now") : versionCell(row, When); };
    std::map<std::string, int> counts;
    for (const VersionDifference& d : differences_) ++counts[d.change];
    QStringList parts;
    for (const char* k : {"Added", "Removed", "Trimmed", "Moved", "Changed"})
        if (counts[k]) {
            VersionDifference probe;
            probe.change = k;
            parts << QStringLiteral("%1 %2").arg(counts[k]).arg(changeText(probe).toLower());
        }
    QString text = differences_.empty() ? tr("No differences between %1 and %2.").arg(label(older), label(newer))
                                        : tr("From %1 to %2: %3.").arg(label(older), label(newer), parts.join(QStringLiteral(", ")));
    for (const int row : {older, newer})
        if (row > 0 && projectFileIsNewer(versionFile(row).toStdString()))
            text += QLatin1Char(' ') + tr("A newer version of Montage saved the version of %1: what this one does not know of it is not compared.").arg(label(row));
    summary_->setText(text);
    return true;
}

int ProjectHistoryDialog::differenceCount() const { return table_->rowCount(); }

QString ProjectHistoryDialog::differenceCell(int row, int column) const {
    const QTableWidgetItem* item = table_->item(row, column);
    return item ? item->text() : QString();
}

QString ProjectHistoryDialog::summary() const { return summary_->text(); }

void ProjectHistoryDialog::goTo(int row) {
    if (!newerIsNow_ || row < 0 || row >= int(differences_.size())) return;
    const VersionDifference& d = differences_[size_t(row)];
    if (!d.sequence || !state_->project().findSequence(d.sequence)) return;
    if (state_->sequence() && state_->sequence()->id != d.sequence) state_->setActiveSequence(d.sequence);
    if (d.area == VersionDifference::ClipArea && d.after) state_->setSelection({d.after});
    if (d.at >= 0) state_->setPlayhead(d.at);
}

bool ProjectHistoryDialog::restore(int row, QString* error) {
    const QString file = versionFile(row);
    if (file.isEmpty()) {
        if (error) *error = tr("Pick a saved version to restore");
        return false;
    }
    if (!recovery_->restoreVersion(file, error)) return false;
    differences_.clear();
    table_->setRowCount(0);
    summary_->clear();
    reload();
    return true;
}

QString ProjectHistoryDialog::keepVersion(const QString& name, QString* error) {
    const QString file = recovery_->saveVersion(QStringLiteral("named"), name, error);
    reload();
    return file;
}

void ProjectHistoryDialog::updateButtons() {
    const QModelIndexList rows = list_->selectionModel()->selectedRows();
    compare_->setEnabled(!rows.isEmpty() && rows.size() <= 2 && !(rows.size() == 1 && rows.first().row() == 0));
    restore_->setEnabled(rows.size() == 1 && rows.first().row() > 0 && !state_->readOnly());
}

}  // namespace montage
