#include "ProposalBar.h"

#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QPushButton>

#include "EditorState.h"
#include "PlaybackController.h"

namespace montage {

ProposalBar::ProposalBar(EditorState* state, PlaybackController* program, std::function<void()> restoreProgram, QWidget* parent)
    : QFrame(parent), state_(state), program_(program), restoreProgram_(std::move(restoreProgram)) {
    setObjectName(QStringLiteral("proposalBar"));
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    QPalette pal = palette();
    pal.setColor(QPalette::Window, pal.color(QPalette::ToolTipBase));
    pal.setColor(QPalette::WindowText, pal.color(QPalette::ToolTipText));
    setPalette(pal);
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(8, 3, 4, 3);
    text_ = new QLabel(this);
    text_->setObjectName(QStringLiteral("proposalText"));
    text_->setWordWrap(true);
    text_->setTextFormat(Qt::PlainText);
    row->addWidget(text_, 1);
    preview_ = new QPushButton(tr("Preview"), this);
    preview_->setObjectName(QStringLiteral("proposalPreview"));
    preview_->setCheckable(true);
    preview_->setToolTip(tr("Play the proposed cut in the Program monitor; the project stays as it is"));
    use_ = new QPushButton(tr("Use this"), this);
    use_->setObjectName(QStringLiteral("proposalUse"));
    use_->setToolTip(tr("Make the proposed cut, in one step you can undo"));
    dismiss_ = new QPushButton(tr("Not this"), this);
    dismiss_->setObjectName(QStringLiteral("proposalDismiss"));
    dismiss_->setToolTip(tr("Dismiss it for good: it will not be offered again (Edit › Preferences lists what you dismissed)"));
    aside_ = new QPushButton(tr("Later"), this);
    aside_->setObjectName(QStringLiteral("proposalAside"));
    aside_->setFlat(true);
    aside_->setToolTip(tr("Put it aside without using or dismissing it"));
    for (QPushButton* b : {preview_, use_, dismiss_, aside_}) row->addWidget(b);
    connect(preview_, &QPushButton::toggled, this, [this](bool on) {
        if (on != previewing_) preview(on);
    });
    connect(use_, &QPushButton::clicked, this, [this] { use(); });
    connect(dismiss_, &QPushButton::clicked, this, [this] { dismiss(); });
    connect(aside_, &QPushButton::clicked, this, [this] { setAside(); });
    // An edit, another sequence or another project ends a preview (the Program monitor follows the project again).
    auto ended = [this] {
        if (!previewing_) return;
        previewing_ = false;
        QSignalBlocker b(preview_);
        preview_->setChecked(false);
    };
    connect(state_, &EditorState::projectChanged, this, ended);
    connect(state_, &EditorState::sequenceSwitched, this, ended);
    // Another project opened: what was offered in the last one is withdrawn (its media ids name other media here).
    // What is left is shown again, its sequence's name as it is now.
    connect(state_, &EditorState::sequenceSwitched, this, [this] { followProject(); });
    connect(state_, &EditorState::fileStateChanged, this, [this] { followProject(); });
    hide();
}

bool ProposalBar::sameProject(const Offered& o) const {
    if (o.generation == state_->projectGeneration()) return true;
    // (the same file read again: its ids are its own)
    const QString now = state_->filePath();
    if (o.file.isEmpty() || now.isEmpty()) return false;
    const QFileInfo a(o.file), b(now);
    return a.exists() && b.exists() ? a.canonicalFilePath() == b.canonicalFilePath() : QDir::cleanPath(a.absoluteFilePath()) == QDir::cleanPath(b.absoluteFilePath());
}

void ProposalBar::followProject() {
    bool dropped = false;
    for (auto it = queue_.begin(); it != queue_.end();) {
        if (sameProject(*it)) {
            it->generation = state_->projectGeneration();  // (the same project read again)
            ++it;
            continue;
        }
        if (it == queue_.begin()) preview(false);
        outcomes_[it->fingerprint] = QStringLiteral("withdrawn");
        it = queue_.erase(it);
        dropped = true;
    }
    if (!isHidden() || dropped) showFirst();
    if (dropped) emit changed();
}

bool ProposalBar::offer(const proposal::EditPlan& plan, QString* why) {
    if (const std::string bad = proposal::check(state_->project(), plan); !bad.empty()) {
        if (why) *why = QString::fromStdString(bad);
        return false;
    }
    const std::string fp = proposal::fingerprint(state_->project(), plan);
    if (proposal::isDismissed(fp)) {
        if (why) *why = tr("This plan was dismissed for good (Edit › Preferences can clear what was dismissed)");
        return false;
    }
    for (const Offered& o : queue_)
        if (o.fingerprint == fp) return true;  // (already waiting)
    // A plan for "the active sequence" is for the one active now: one switched to before it is used is not its cut.
    proposal::EditPlan pinned = plan;
    if (!pinned.sequence) pinned.sequence = state_->project().activeSequence;
    queue_.push_back({pinned, fp, state_->projectGeneration(), state_->filePath()});
    outcomes_[fp] = QStringLiteral("waiting");
    showFirst();
    emit changed();
    return true;
}

void ProposalBar::showFirst() {
    if (queue_.empty()) {
        hide();
        return;
    }
    const Offered& o = queue_.front();
    const QJsonObject cut = proposal::cutSummary(state_->project(), o.plan);
    const QString who = o.plan.proposer.empty() ? tr("an agent") : QString::fromStdString(o.plan.proposer);
    const QString title = o.plan.title.empty() ? tr("A proposed edit") : QString::fromStdString(o.plan.title);
    QString text = tr("%1, offered by %2: %n shot(s), %3 s", "", int(o.plan.moments.size()))
                       .arg(title, who)
                       .arg(cut.value("duration_seconds").toDouble(), 0, 'f', 1);
    text += QLatin1Char(' ') + (o.plan.applyAs == proposal::ApplyAs::Current ? tr("(replaces the cut of %1)") : tr("(a new version of %1)"))
                                   .arg(cut.value("sequence").toString());
    if (queue_.size() > 1) text += QLatin1Char(' ') + tr("%n more waiting.", "", int(queue_.size() - 1));
    text_->setText(text);
    show();
}

bool ProposalBar::preview(bool on) {
    if (!on || queue_.empty()) {
        const bool was = previewing_;
        previewing_ = false;
        {
            QSignalBlocker b(preview_);
            preview_->setChecked(false);
        }
        if (was && restoreProgram_) restoreProgram_();
        if (was) program_->seek(state_->playhead());  // (where the editor was: a preview never moves the playhead)
        return !on;
    }
    Project shown;
    Id seq = 0;
    std::string err;
    if (!proposal::preview(state_->project(), queue_.front().plan, shown, &seq, &err)) {
        state_->message(QString::fromStdString(err), 6000);
        QSignalBlocker b(preview_);
        preview_->setChecked(false);
        return false;
    }
    previewing_ = true;
    program_->setProject(shown, seq);
    program_->seek(0);
    QSignalBlocker b(preview_);
    preview_->setChecked(true);
    return true;
}

Id ProposalBar::use() {
    followProject();  // (never a plan from another project)
    if (queue_.empty()) return 0;
    preview(false);
    const proposal::EditPlan plan = queue_.front().plan;
    Id made = 0;
    std::string err;
    state_->edit(tr("Use Proposed Edit"), [&](Project& p, Sequence&) {
        const Id active = p.activeSequence;
        made = proposal::apply(p, plan, &err);
        p.activeSequence = active;  // (switched to below, as the window switches to any sequence)
        // A new version opens where the editor was (and undo, which keeps the playhead, comes back to the same place).
        if (made && made != active && p.findSequence(active)) p.findSequence(made)->playhead = p.findSequence(active)->playhead;
        return made != 0;
    });
    if (!made) {
        state_->message(err.empty() ? tr("The proposed edit could not be made") : QString::fromStdString(err), 6000);
        return 0;
    }
    state_->setActiveSequence(made);
    next(QStringLiteral("used"));
    return made;
}

void ProposalBar::dismiss() {
    if (queue_.empty()) return;
    preview(false);
    proposal::dismiss(queue_.front().fingerprint, queue_.front().plan.title);
    next(QStringLiteral("dismissed"));
}

void ProposalBar::setAside() {
    if (queue_.empty()) return;
    preview(false);
    next(QStringLiteral("set aside"));
}

void ProposalBar::next(const QString& outcome) {
    outcomes_[queue_.front().fingerprint] = outcome;
    queue_.pop_front();
    showFirst();
    emit changed();
}

QString ProposalBar::statusOf(const std::string& fingerprint) const {
    const auto it = outcomes_.find(fingerprint);
    if (it != outcomes_.end()) return it->second;
    return proposal::isDismissed(fingerprint) ? QStringLiteral("dismissed") : QString();
}

QByteArray ProposalBar::toolJson() {
    return QByteArrayLiteral(R"json({"name":"montage_offer_edit","title":"Offer an edit to the editor",
"description":"Puts an edit plan before the editor in Montage, as montage_propose_edit takes it: a bar over the timeline lets them preview it in the Program monitor (the project unchanged), use it (one undo step; a new version of the sequence unless apply_as is \"current\"), dismiss it for good, or set it aside. \"offer\" answers at once with the plan's fingerprint (a plan dismissed before is refused); \"status\" says what became of a fingerprint: waiting, used, dismissed, set aside, or withdrawn (another project was opened first).",
"inputSchema":{"type":"object","properties":{
"action":{"type":"string","enum":["offer","status"],"default":"offer"},
"plan":{"type":"object","description":"As montage_propose_edit's plan: title, proposer, sequence, apply_as, moments [{media, in, out}], title_text, title_seconds, music"},
"fingerprint":{"type":"string","description":"status: the fingerprint an offer gave"}}},
"annotations":{"readOnlyHint":false,"destructiveHint":false}})json");
}

QString ProposalBar::runTool(const QJsonObject& args, QJsonObject& structured, bool& isError) {
    isError = false;
    const QString action = args.value("action").toString(QStringLiteral("offer"));
    if (action == QLatin1String("status")) {
        const std::string fp = args.value("fingerprint").toString().toStdString();
        const QString status = statusOf(fp);
        if (status.isEmpty()) {
            isError = true;
            return QStringLiteral("No plan with that fingerprint was offered here");
        }
        structured = QJsonObject{{"fingerprint", QString::fromStdString(fp)}, {"status", status}};
        return status;
    }
    if (action != QLatin1String("offer")) {
        isError = true;
        return QStringLiteral("action is \"offer\" or \"status\"");
    }
    if (!state_->sequence()) {
        isError = true;
        return QStringLiteral("No project is open");
    }
    proposal::EditPlan plan;
    QString why;
    if (!proposal::planFromJson(args.value("plan").toObject(), state_->project(), plan, &why) || !offer(plan, &why)) {
        isError = true;
        return why;
    }
    const std::string fp = proposal::fingerprint(state_->project(), plan);
    structured = proposal::cutSummary(state_->project(), plan);
    structured["fingerprint"] = QString::fromStdString(fp);
    structured["status"] = statusOf(fp);
    structured["waiting"] = waiting();
    return QStringLiteral("Offered to the editor (%1): montage_offer_edit's \"status\" says what they did with it").arg(QString::fromStdString(fp));
}

}  // namespace montage
