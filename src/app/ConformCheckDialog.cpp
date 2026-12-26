#include "ConformCheckDialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QSignalBlocker>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <map>
#include <memory>
#include <set>

#include "DialogJobs.h"
#include "DialogTasks.h"
#include "EditorState.h"
#include "Language.h"
#include "Theme.h"
#include "core/EditOps.h"
#include "core/History.h"
#include "core/ProjectIO.h"
#include "core/MediaLog.h"

namespace montage {

int ConformCheckDialog::labelFor(ConformVerdict v) {
    switch (v) {
        case ConformVerdict::Matches: return 0;
        case ConformVerdict::Reframed: return labelFromName("Cerulean");
        case ConformVerdict::Slipped: return labelFromName("Yellow");
        case ConformVerdict::OtherTake: return labelFromName("Violet");
        case ConformVerdict::NoMatch: return labelFromName("Red");
        case ConformVerdict::Missing: return labelFromName("Mango");
    }
    return 0;
}

ConformCheckDialog::ConformCheckDialog(EditorState* state, QWidget* parent) : QDialog(parent), state_(state) {
    setObjectName(QStringLiteral("conformCheckDialog"));
    setWindowTitle(tr("Conform Check"));
    resize(860, 500);
    const Sequence* seq = state_->sequence();
    sequence_ = seq ? seq->id : 0;
    auto* lay = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Each shot of this sequence against the offline cut's reference movie: what matches, what is "
                                "framed differently, slipped or another take. Grades and burnt-in timecode are not counted."),
                             this);
    intro->setWordWrap(true);
    lay->addWidget(intro);
    auto* form = new QFormLayout;
    reference_ = new QComboBox(this);
    reference_->setObjectName(QStringLiteral("conformReference"));
    // The video media of the project; first the ones this sequence does not use (a reference movie is not cut in),
    // the one nearest its length first among those.
    const Project& p = state_->project();
    std::set<Id> used;
    if (seq)
        for (const Track& tr : seq->videoTracks)
            for (const Clip& c : tr.clips) used.insert(c.mediaId);
    const double length = seq && seq->fpsValue() > 0 ? double(seq->duration()) / seq->fpsValue() : 0;
    std::vector<const MediaItem*> items;
    for (const MediaItem& m : p.media)
        if (m.hasVideo && m.kind == MediaKind::Video) items.push_back(&m);
    std::stable_sort(items.begin(), items.end(), [&](const MediaItem* a, const MediaItem* b) {
        const bool ua = used.count(a->id), ub = used.count(b->id);
        if (ua != ub) return !ua;
        return std::fabs(a->duration - length) < std::fabs(b->duration - length);
    });
    for (const MediaItem* m : items) reference_->addItem(QString::fromStdString(m->name), QVariant::fromValue<qint64>(m->id));
    form->addRow(tr("Reference movie:"), reference_);
    start_ = new QLineEdit(this);
    start_->setObjectName(QStringLiteral("conformStart"));
    start_->setText(QString::fromStdString(formatTimecode(0, seq ? seq->fps : Rational{25, 1})));
    start_->setToolTip(tr("Where in this sequence the reference movie's first frame belongs"));
    form->addRow(tr("Reference starts at:"), start_);
    lay->addLayout(form);
    auto* runRow = new QHBoxLayout;
    auto* run = new QPushButton(tr("Check"), this);
    run->setObjectName(QStringLiteral("conformRun"));
    run->setEnabled(reference_->count() > 0 && seq);
    connect(run, &QPushButton::clicked, this, [this] { runCheck(); });
    runRow->addWidget(run);
    auto* match = new QPushButton(tr("Match Transforms"), this);
    match->setObjectName(QStringLiteral("conformMatchTransforms"));
    match->setToolTip(tr("Find the position, scale and rotation of the clips selected in the timeline (else every shot) from the "
                         "reference, however little they differ"));
    match->setEnabled(run->isEnabled());
    connect(match, &QPushButton::clicked, this, [this] { runMatchTransforms(); });
    runRow->addWidget(match);
    runRow->addStretch(1);
    lay->addLayout(runRow);
    summary_ = new QLabel(reference_->count() ? tr("Pick the reference movie and check.") : tr("Import the offline cut's reference movie first."), this);
    summary_->setObjectName(QStringLiteral("conformSummary"));
    summary_->setWordWrap(true);
    lay->addWidget(summary_);
    table_ = new QTableWidget(0, 5, this);
    table_->setObjectName(QStringLiteral("conformShots"));
    table_->setHorizontalHeaderLabels({tr("Shot"), tr("Timecode"), tr("Verdict"), tr("Likeness"), tr("Details")});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setStretchLastSection(true);
    connect(table_, &QTableWidget::itemDoubleClicked, this, [this](QTableWidgetItem* item) { activate(item->row()); });
    connect(table_, &QTableWidget::itemSelectionChanged, this, &ConformCheckDialog::updateButtons);
    connect(table_, &QTableWidget::itemSelectionChanged, this, &ConformCheckDialog::showTakes);
    lay->addWidget(table_, 1);
    auto* below = new QFormLayout;
    take_ = new QComboBox(this);
    take_->setObjectName(QStringLiteral("conformTake"));
    take_->setToolTip(tr("The project's takes nearest the reference's picture for the selected shot, best first: the one picked is put in by Apply Fix"));
    connect(take_, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
        const QModelIndexList rows = table_->selectionModel()->selectedRows();
        if (rows.size() == 1) chooseTake(rows[0].row(), i);
    });
    below->addRow(tr("Take:"), take_);
    viewMode_ = new QComboBox(this);
    viewMode_->setObjectName(QStringLiteral("conformViewMode"));
    viewMode_->addItem(tr("Off"), int(ConformViewMode::Off));
    viewMode_->addItem(tr("Wipe"), int(ConformViewMode::Wipe));
    viewMode_->addItem(tr("Difference"), int(ConformViewMode::Difference));
    viewMode_->setToolTip(tr("The reference in the Program monitor in step with this sequence, wiped beside it or as their difference"));
    viewMode_->setEnabled(reference_->count() > 0 && seq);
    connect(viewMode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { requestView(); });
    below->addRow(tr("Reference in viewer:"), viewMode_);
    lay->addLayout(below);
    connect(reference_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        if (viewShown_ != ConformViewMode::Off) requestView();
    });
    connect(start_, &QLineEdit::editingFinished, this, [this] {
        if (viewShown_ != ConformViewMode::Off) requestView();
    });
    connect(this, &QDialog::finished, this, [this] {
        if (viewShown_ == ConformViewMode::Off) return;
        viewShown_ = ConformViewMode::Off;
        emit conformViewRequested(ConformView{});
    });
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    applyButton_ = buttons->addButton(tr("Apply Fix"), QDialogButtonBox::ActionRole);
    applyButton_->setObjectName(QStringLiteral("conformApply"));
    connect(applyButton_, &QPushButton::clicked, this, [this] { applyFixes(false); });
    applyAllButton_ = buttons->addButton(tr("Apply All"), QDialogButtonBox::ActionRole);
    applyAllButton_->setObjectName(QStringLiteral("conformApplyAll"));
    connect(applyAllButton_, &QPushButton::clicked, this, [this] { applyFixes(true); });
    markersButton_ = buttons->addButton(tr("Add as Markers"), QDialogButtonBox::ActionRole);
    markersButton_->setObjectName(QStringLiteral("conformMarkers"));
    connect(markersButton_, &QPushButton::clicked, this, [this] { addMarkers(); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(buttons);
    updateButtons();
    connect(state_, &EditorState::projectChanged, this, [this] {
        if (!editing_) changed_ = true;
        if (!editing_ && !shots_.empty()) forget();
    });
    // The last check of this sequence, where the project is still as it was checked (a check left to run in the
    // background, its dialog closed): its shots are listed again.
    QJsonObject result, input;
    QString now;  // (worked out only if there is a check of this sequence to compare with)
    if (seq && DialogJobs::of(this)->latestResult(QStringLiteral("conform-check"), [&](const QJsonObject& in) {
            if (in.value("sequence").toString() != QString::number(sequence_)) return false;
            if (now.isEmpty()) now = projectToken();
            return in.value("state").toString() == now;
        }, &result, &input)) {
        setReference(Id(input.value("reference").toString().toULongLong()));
        setReferenceStart(FrameTime(input.value("referenceStart").toDouble()));
        showResult(result);
    }
}

void ConformCheckDialog::forget() {
    shots_.clear();
    fixed_.clear();
    table_->setRowCount(0);
    summary_->setText(tr("The project has changed since the check: check again."));
    updateButtons();
    showTakes();
}

void ConformCheckDialog::setReference(Id media) {
    const int i = reference_->findData(QVariant::fromValue<qint64>(media));
    if (i >= 0) reference_->setCurrentIndex(i);
}

void ConformCheckDialog::setReferenceStart(FrameTime t) {
    const Sequence* seq = state_->project().findSequence(sequence_);
    start_->setText(QString::fromStdString(formatTimecode(t, seq ? seq->fps : Rational{25, 1})));
}

bool ConformCheckDialog::runCheck() { return runJob(QStringLiteral("conform-check"), {}); }

bool ConformCheckDialog::runMatchTransforms(std::vector<Id> clips) {
    if (clips.empty()) clips = state_->selectedClips();
    QJsonArray list;
    for (Id c : clips) list.append(QString::number(c));
    return runJob(QStringLiteral("conform-transforms"), QJsonObject{{"clips", list}});
}

bool ConformCheckDialog::runJob(const QString& kind, QJsonObject extra) {
    const Sequence* seq = state_->project().findSequence(sequence_);
    if (!seq || reference_->currentIndex() < 0) return false;
    ConformOptions o;
    if (!parseTimecode(start_->text().toStdString(), seq->fps, o.referenceStart)) {
        summary_->setText(tr("“%1” is not a timecode.").arg(start_->text()));
        return false;
    }
    const Id ref = Id(reference_->currentData().toLongLong());
    QJsonObject input = checkInput(ref, o.referenceStart);
    for (auto it = extra.begin(); it != extra.end(); ++it) input.insert(it.key(), it.value());
    // A background job (DialogJobs.h). Watched, its shots are listed when it ends. Left to run, they are listed when
    // it ends if this dialog is still open and nothing has changed, and are kept in the job store either way: the
    // dialog opened again on the project as it was checked lists them.
    DialogJobs* jobs = DialogJobs::of(this);
    const QString id = jobs->start(state_, kind,
                                   kind == QStringLiteral("conform-transforms") ? tr("Matching the shots' transforms to the reference…")
                                                                                : tr("Comparing the shots with the reference…"),
                                   input);
    changed_ = false;
    const TaskOutcome out = jobs->watch(id, this);
    if (out.how == TaskOutcome::Background) {
        summary_->setText(tr("Checking in the background: the shots are listed here when it is done."));
        connect(jobs, &DialogJobs::taskEnded, this, [this, id, jobs, kind](const QString& ended) {
            if (ended != id) return;
            QJsonObject result;
            const bool found = jobs->latestResult(kind, [&](const QJsonObject& in) { return in.value("job").toString() == jobToken_; }, &result);
            if (changed_) summary_->setText(tr("The project has changed since the check: check again."));
            else if (found) showResult(result);
        });
        return false;
    }
    if (!out.done()) return false;
    if (!state_->project().findSequence(sequence_)) return false;  // (deleted while it ran)
    return showResult(out.result);
}

QJsonObject ConformCheckDialog::checkInput(Id reference, FrameTime referenceStart) {
    // (what it was asked, and the project's state then: results are shown again only for the same state)
    jobToken_ = QStringLiteral("%1-%2").arg(QDateTime::currentMSecsSinceEpoch()).arg(quintptr(this));
    return QJsonObject{{"sequence", QString::number(sequence_)},
                       {"reference", QString::number(reference)},
                       {"referenceStart", double(referenceStart)},
                       {"state", projectToken()},
                       {"job", jobToken_}};
}

QString ConformCheckDialog::projectToken() const {
    return QString::fromLatin1(QCryptographicHash::hash(QByteArray::fromStdString(projectToJson(state_->project())), QCryptographicHash::Sha1).toHex());
}

bool ConformCheckDialog::showResult(const QJsonObject& result) {
    const Sequence* seq = state_->project().findSequence(sequence_);
    if (!seq) return false;
    shots_ = conformShotsFromJson(result.value("shots"));
    const std::string error = result.value("error").toString().toStdString();
    fixed_.assign(shots_.size(), false);
    marked_ = false;
    if (shots_.empty() && !error.empty()) {
        summary_->setText(QString::fromStdString(error));
        table_->setRowCount(0);
        updateButtons();
        return false;
    }
    std::map<ConformVerdict, int> n;
    table_->setRowCount(int(shots_.size()));
    for (int r = 0; r < int(shots_.size()); ++r) {
        ++n[shots_[size_t(r)].verdict];
        showRow(r);
    }
    table_->resizeColumnsToContents();
    showTakes();
    QStringList parts;
    for (ConformVerdict v : {ConformVerdict::Reframed, ConformVerdict::Slipped, ConformVerdict::OtherTake, ConformVerdict::NoMatch, ConformVerdict::Missing})
        if (n[v]) parts << QStringLiteral("%1 %2").arg(n[v]).arg(language::engine(conformVerdictName(v)).toLower());
    summary_->setText(shots_.empty()   ? tr("This sequence has no shots from media to check.")
                      : parts.isEmpty() ? tr("All %n shot(s) match the reference.", nullptr, int(shots_.size()))
                                        : tr("%1 of %2 shots match; %3. Double-click a shot to go to it.")
                                              .arg(n[ConformVerdict::Matches])
                                              .arg(shots_.size())
                                              .arg(parts.join(QStringLiteral(", "))));
    updateButtons();
    return true;
}

void ConformCheckDialog::showRow(int r) {
    const Sequence* seq = state_->project().findSequence(sequence_);
    if (!seq || r < 0 || r >= int(shots_.size())) return;
    const ConformShot& s = shots_[size_t(r)];
    const Clip* c = edit::clipById(*seq, s.clip);
    const QStringList cells{c ? QString::fromStdString(c->name) : tr("(none)"), QString::fromStdString(formatTimecode(s.start, seq->fps)),
                            language::engine(conformVerdictName(s.verdict)), QStringLiteral("%1 %").arg(int(std::lround(s.score * 100))),
                            QString::fromStdString(s.details)};
    for (int col = 0; col < 5; ++col) {
        auto* item = new QTableWidgetItem(cells[col]);
        if (col == 2 && labelFor(s.verdict)) item->setData(Qt::DecorationRole, theme::labelColor(labelFor(s.verdict)));
        table_->setItem(r, col, item);
    }
}

void ConformCheckDialog::showTakes() {
    take_->clear();
    const QModelIndexList rows = table_->selectionModel() ? table_->selectionModel()->selectedRows() : QModelIndexList{};
    const int r = rows.size() == 1 ? rows[0].row() : -1;
    const bool offered = r >= 0 && r < int(shots_.size()) && !fixed_[size_t(r)] && !shots_[size_t(r)].takes.empty();
    take_->setEnabled(offered);
    if (!offered) return;
    const ConformShot& s = shots_[size_t(r)];
    for (const ConformTake& t : s.takes) {
        const MediaItem* m = state_->project().findMedia(t.media);
        QString text = QStringLiteral("%1 (%2 %)").arg(m ? QString::fromStdString(m->name) : tr("(gone)")).arg(int(std::lround(t.score * 100)));
        if (!t.verified) text += tr(", not checked frame by frame");
        take_->addItem(text, QVariant::fromValue<qint64>(t.media));
    }
    // (the one a fix puts in is the first; a shot that matched none has none picked yet)
    take_->setCurrentIndex(s.verdict == ConformVerdict::OtherTake ? 0 : -1);
}

bool ConformCheckDialog::chooseTake(int row, int take) {
    if (row < 0 || row >= int(shots_.size()) || fixed_[size_t(row)] || take < 0) return false;
    ConformShot& s = shots_[size_t(row)];
    if (!s.useTake(size_t(take))) return false;
    const MediaItem* m = state_->project().findMedia(s.media);
    s.details = (m ? "the take picked: " + m->name : std::string("the take picked")) + (s.takes[0].verified ? "" : " (not checked frame by frame)");
    showRow(row);
    updateButtons();
    showTakes();
    return true;
}

void ConformCheckDialog::setViewMode(ConformViewMode mode) {
    const int i = viewMode_->findData(int(mode));
    if (i >= 0) viewMode_->setCurrentIndex(i);
}

void ConformCheckDialog::setConformViewShown(const ConformView& v) {
    if (!v.on() || v.sequence != sequence_) return;
    viewShown_ = v.mode;
    const QSignalBlocker b1(viewMode_), b2(reference_);
    setReference(v.reference);
    setReferenceStart(v.referenceStart);
    viewMode_->setCurrentIndex(viewMode_->findData(int(v.mode)));
}

void ConformCheckDialog::requestView() {
    const Sequence* seq = state_->project().findSequence(sequence_);
    const auto mode = ConformViewMode(viewMode_->currentData().toInt());
    ConformView v;
    if (mode != ConformViewMode::Off && seq && reference_->currentIndex() >= 0) {
        if (!parseTimecode(start_->text().toStdString(), seq->fps, v.referenceStart)) {
            summary_->setText(tr("“%1” is not a timecode.").arg(start_->text()));
            return;
        }
        v.mode = mode;
        v.sequence = sequence_;
        v.reference = Id(reference_->currentData().toLongLong());
    }
    viewShown_ = v.mode;
    emit conformViewRequested(v);
}

void ConformCheckDialog::activate(int row) {
    if (row < 0 || row >= int(shots_.size()) || !state_->project().findSequence(sequence_)) return;
    if (state_->sequence() && state_->sequence()->id != sequence_) state_->setActiveSequence(sequence_);
    if (shots_[size_t(row)].clip) state_->setSelection({shots_[size_t(row)].clip});
    state_->setPlayhead(shots_[size_t(row)].start);
}

int ConformCheckDialog::applyFixes(bool all) {
    std::set<int> rows;
    if (all) {
        for (int r = 0; r < int(shots_.size()); ++r) rows.insert(r);
    } else {
        for (const QModelIndex& i : table_->selectionModel()->selectedRows()) rows.insert(i.row());
    }
    std::vector<int> todo;
    for (int r : rows)
        if (r < int(shots_.size()) && !fixed_[size_t(r)] && shots_[size_t(r)].fixable()) todo.push_back(r);
    if (todo.empty() || !state_->project().findSequence(sequence_)) return 0;
    if (state_->sequence() && state_->sequence()->id != sequence_) state_->setActiveSequence(sequence_);
    if (!state_->sequence() || state_->sequence()->id != sequence_) return 0;
    std::vector<int> done;
    editing_ = true;
    state_->edit(todo.size() == 1 ? tr("Apply Conform Fix") : tr("Apply Conform Fixes"), [&](Project& p, Sequence& s) {
        for (int r : todo)
            if (applyConformFix(p, s, shots_[size_t(r)])) done.push_back(r);
        return !done.empty();
    });
    editing_ = false;
    for (int r : done) {
        fixed_[size_t(r)] = true;
        table_->item(r, 2)->setText(tr("Fixed (%1)").arg(language::engine(conformVerdictName(shots_[size_t(r)].verdict)).toLower()));
        table_->item(r, 2)->setData(Qt::DecorationRole, QVariant());
    }
    updateButtons();
    showTakes();
    return int(done.size());
}

int ConformCheckDialog::addMarkers() {
    std::vector<ConformShot> differ;
    for (size_t i = 0; i < shots_.size(); ++i)
        if (shots_[i].verdict != ConformVerdict::Matches && !fixed_[i]) differ.push_back(shots_[i]);
    if (differ.empty() || marked_ || !state_->project().findSequence(sequence_)) return 0;
    if (state_->sequence() && state_->sequence()->id != sequence_) state_->setActiveSequence(sequence_);
    if (!state_->sequence() || state_->sequence()->id != sequence_) return 0;
    int n = 0;
    editing_ = true;
    state_->edit(tr("Add Conform Markers"), [&](Project&, Sequence& s) {
        for (const ConformShot& c : differ) {
            edit::addMarker(s, Marker{c.start, c.length, std::string("Conform: ") + conformVerdictName(c.verdict), c.details, labelFor(c.verdict)});
            ++n;
        }
        return n > 0;
    });
    editing_ = false;
    marked_ = n > 0;
    updateButtons();
    return n;
}

void ConformCheckDialog::updateButtons() {
    bool any = false, selected = false, differs = false;
    for (size_t i = 0; i < shots_.size(); ++i) {
        if (fixed_[i]) continue;
        any = any || shots_[i].fixable();
        differs = differs || shots_[i].verdict != ConformVerdict::Matches;
    }
    if (table_->selectionModel())
        for (const QModelIndex& i : table_->selectionModel()->selectedRows())
            if (i.row() < int(shots_.size()) && !fixed_[size_t(i.row())] && shots_[size_t(i.row())].fixable()) selected = true;
    applyButton_->setEnabled(selected);
    applyAllButton_->setEnabled(any);
    markersButton_->setEnabled(differs && !marked_);
}

}  // namespace montage
