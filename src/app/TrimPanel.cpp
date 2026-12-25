#include "TrimPanel.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

#include "EditorState.h"
#include "FlowLayout.h"
#include "core/EditOps.h"
#include "render/ColorSpace.h"
#include "render/TrimPasses.h"

namespace montage {

TrimPanel::TrimPanel(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(4, 4, 4, 4);
    auto* top = new QHBoxLayout;
    targets_ = new QComboBox(this);
    targets_->setObjectName(QStringLiteral("trimTargetShown"));
    targets_->setToolTip(tr("The display the Program monitor shows the cut on, and the one the trims below are for"));
    add_ = new QToolButton(this);
    add_->setObjectName(QStringLiteral("addTrimTarget"));
    add_->setText(QStringLiteral("+"));
    add_->setToolTip(tr("Add a trim target"));
    add_->setPopupMode(QToolButton::InstantPopup);
    auto* presets = new QMenu(add_);
    for (const TrimTarget& t : trimTargetPresets()) {
        const QString id = QString::fromStdString(t.id);
        presets->addAction(QString::fromStdString(t.name), this, [this, id] { addTarget(id); });
    }
    add_->setMenu(presets);
    remove_ = new QToolButton(this);
    remove_->setObjectName(QStringLiteral("removeTrimTarget"));
    remove_->setText(QStringLiteral("−"));
    remove_->setToolTip(tr("Remove the target shown and its trims"));
    top->addWidget(targets_, 1);
    top->addWidget(add_);
    top->addWidget(remove_);
    v->addLayout(top);
    // An SDR target's tone mapping: Montage's roll-off, or a BT.2446 method.
    auto* mapping = new QFormLayout;
    toneMapping_ = new QComboBox(this);
    toneMapping_->setObjectName(QStringLiteral("trimToneMapping"));
    toneMapping_->addItem(tr("Montage (highlights rolled off)"), QString());
    toneMapping_->addItem(tr("BT.2446 Method A"), QStringLiteral("bt2446a"));
    toneMapping_->addItem(tr("BT.2446 Method C"), QStringLiteral("bt2446c"));
    toneMapping_->setToolTip(tr("How the HDR master is made into this SDR target, before its trims"));
    mapping->addRow(tr("Tone mapping:"), toneMapping_);
    v->addLayout(mapping);

    shotLabel_ = new QLabel(this);
    shotLabel_->setObjectName(QStringLiteral("trimShot"));
    shotLabel_->setWordWrap(true);
    v->addWidget(shotLabel_);
    auto* form = new QFormLayout;
    // (trimControls' names, for lupdate to find)
    [[maybe_unused]] static const char* const names[] = {QT_TR_NOOP("Lift"), QT_TR_NOOP("Gamma"), QT_TR_NOOP("Gain"), QT_TR_NOOP("Saturation"),
                                                         QT_TR_NOOP("Highlight Roll-off"), QT_TR_NOOP("Mid-tone Contrast"), QT_TR_NOOP("Shot Peak (nits)")};
    for (const TrimControl& c : trimControls()) {
        auto* box = new QDoubleSpinBox(this);
        box->setObjectName(QStringLiteral("trim_") + QLatin1String(c.name));
        box->setRange(c.min, c.max);
        box->setDecimals(3);
        box->setSingleStep((c.max - c.min) / 100);
        box->setValue(c.def);
        box->setKeyboardTracking(false);  // (typed values count once finished)
        const std::string name = c.name;
        connect(box, &QDoubleSpinBox::valueChanged, this, [this, name](double value) {
            if (!updating_) setControl(QString::fromStdString(name), value);
        });
        form->addRow(tr(c.label), box);
        controls_[c.name] = box;
    }
    v->addLayout(form);
    auto* buttons = new FlowLayout;
    key_ = new QToolButton(this);
    key_->setObjectName(QStringLiteral("trimKeyframe"));
    key_->setText(tr("Keyframe"));
    key_->setCheckable(true);
    key_->setToolTip(tr("Changes add keyframes at the playhead (a control with keyframes always does)"));
    buttons->addWidget(key_);
    reset_ = new QPushButton(tr("Reset"), this);
    reset_->setObjectName(QStringLiteral("resetTrim"));
    reset_->setToolTip(tr("Take the shot's trim for this target away"));
    copy_ = new QPushButton(tr("Copy to Selected"), this);
    copy_->setObjectName(QStringLiteral("copyTrim"));
    copy_->setToolTip(tr("Put this shot's trim for this target on the selected clips"));
    buttons->addWidget(reset_);
    buttons->addWidget(copy_);
    v->addLayout(buttons);
    auto* analysis = new FlowLayout;
    analyse_ = new QPushButton(tr("Analyse Trims"), this);
    analyse_->setObjectName(QStringLiteral("analyseTrims"));
    analyse_->setToolTip(tr("Measure each shot's light in the HDR master and give every shot with no trim of its own a starting "
                            "trim for each target (the In to Out marks, else the whole sequence)"));
    beside_ = new QToolButton(this);
    beside_->setObjectName(QStringLiteral("trimMasterBeside"));
    beside_->setText(tr("Master Beside"));
    beside_->setCheckable(true);
    beside_->setToolTip(tr("Split the Program monitor: the master on the left of the divider, the target on the right"));
    sideBySide_ = new QToolButton(this);
    sideBySide_->setObjectName(QStringLiteral("trimSideBySide"));
    sideBySide_->setText(tr("Side by Side"));
    sideBySide_->setCheckable(true);
    sideBySide_->setToolTip(tr("Master Beside as two whole pictures, the master on the left and the target on the right, rather than split by a divider"));
    analysis->addWidget(analyse_);
    analysis->addWidget(beside_);
    analysis->addWidget(sideBySide_);
    v->addLayout(analysis);
    queue_ = new QPushButton(tr("Queue Passes…"), this);
    queue_->setObjectName(QStringLiteral("queueTrimPasses"));
    queue_->setToolTip(tr("Render every target into a folder (the render queue): HDR ones as 10-bit HEVC with dynamic HDR metadata (ST 2094-40), SDR as H.264"));
    v->addWidget(queue_);
    v->addStretch(1);

    connect(targets_, &QComboBox::currentIndexChanged, this, [this] {
        if (updating_) return;
        refresh();
        emit shownChanged(shown());
    });
    connect(toneMapping_, &QComboBox::currentIndexChanged, this, [this] {
        const std::string target = shown().toStdString(), value = toneMapping_->currentData().toString().toStdString();
        if (updating_ || target.empty()) return;
        state_->apply(tr("Tone Mapping"), [target, value](Project&, Sequence& s) { return edit::setTrimTargetToneMapping(s, target, value); });
    });
    connect(remove_, &QToolButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Remove Trim Target"), tr("Remove %1 and every shot's trim for it?").arg(targets_->currentText())) ==
            QMessageBox::Yes)
            removeShown();
    });
    connect(reset_, &QPushButton::clicked, this, [this] { resetShot(); });
    connect(copy_, &QPushButton::clicked, this, [this] { copyToSelection(); });
    connect(queue_, &QPushButton::clicked, this, &TrimPanel::queueRequested);
    connect(analyse_, &QPushButton::clicked, this, &TrimPanel::analyseRequested);
    connect(beside_, &QToolButton::toggled, this, &TrimPanel::masterBesideToggled);
    connect(sideBySide_, &QToolButton::toggled, this, &TrimPanel::sideBySideToggled);
    for (auto sig : {&EditorState::projectChanged, &EditorState::sequenceSwitched}) connect(state_, sig, this, &TrimPanel::refresh);
    connect(state_, &EditorState::playheadChanged, this, [this] { refreshShot(); });
    refresh();
}

bool TrimPanel::masterBeside() const { return beside_->isChecked(); }

bool TrimPanel::sideBySide() const { return sideBySide_->isChecked(); }

void TrimPanel::setMasterBeside(bool on) {
    const QSignalBlocker b(beside_);
    beside_->setChecked(on);
}

QString TrimPanel::shown() const { return targets_->currentData().toString(); }

void TrimPanel::showTarget(const QString& target) {
    const int i = targets_->findData(target);
    targets_->setCurrentIndex(std::max(0, i));
}

Id TrimPanel::shot() const {
    const Sequence* s = state_->sequence();
    const Clip* c = s ? trimShot(*s, state_->playhead()) : nullptr;
    return c ? c->id : 0;
}

TrimPanel::Trimmed TrimPanel::trimmed() const {
    Trimmed out;
    const Sequence* s = state_->sequence();
    const std::string target = shown().toStdString();
    const Clip* c = s && !target.empty() ? trimShot(*s, state_->playhead()) : nullptr;
    if (!c) return out;
    out.sequence = s->id, out.clip = c->id, out.at = state_->playhead();
    // (the trim the picture shows: one made inside a nested sequence when this clip has none of its own)
    const ShotTrim st = trimFor(state_->project(), *s, state_->playhead(), target);
    if (st.trim && st.clip && st.in && st.in != s) {
        out.sequence = st.in->id, out.clip = st.clip->id, out.at = st.clip->start + st.local;
        out.inside = true;
    }
    return out;
}

void TrimPanel::refresh() {
    const Sequence* s = state_->sequence();
    const QString was = shown();
    updating_ = true;
    targets_->clear();
    targets_->addItem(tr("Master (as graded)"), QString());
    if (s)
        for (const TrimTarget& t : s->trimTargets) targets_->addItem(QString::fromStdString(t.name), QString::fromStdString(t.id));
    const int at = targets_->findData(was);
    targets_->setCurrentIndex(std::max(0, at));
    updating_ = false;
    refreshShot();
    if (at < 0 && !was.isEmpty()) emit shownChanged(QString());  // (its target was removed: the master shows again)
}

void TrimPanel::refreshShot() {
    const Sequence* s = state_->sequence();
    updating_ = true;
    const std::string target = shown().toStdString();
    const Clip* c = s ? trimShot(*s, state_->playhead()) : nullptr;
    const bool editing = s && c && !target.empty();
    // (the trim the picture shows: the shot's own, or one made inside it when it is a nested sequence with none)
    const Trimmed where = trimmed();
    const Sequence* in = where.inside ? state_->project().findSequence(where.sequence) : nullptr;
    const Clip* trimmedClip = in ? edit::clipById(*in, where.clip) : c;
    if (target.empty()) shotLabel_->setText(tr("The master shows: pick a target to trim for"));
    else if (!c) shotLabel_->setText(tr("No shot at the playhead"));
    else if (in && trimmedClip)
        shotLabel_->setText(tr("Shot: %1, trimmed inside %2 on %3").arg(QString::fromStdString(c->name), QString::fromStdString(in->name),
                                                                        QString::fromStdString(trimmedClip->name)));
    else shotLabel_->setText(tr("Shot: %1").arg(QString::fromStdString(c->name)));
    const Effect* trim = nullptr;
    if (editing && trimmedClip)
        if (const auto it = trimmedClip->trims.find(target); it != trimmedClip->trims.end()) trim = &it->second;
    const bool has = trim != nullptr;
    const FrameTime local = has ? where.at - trimmedClip->start : 0;
    for (const TrimControl& k : trimControls()) {
        QDoubleSpinBox* box = controls_[k.name];
        box->setEnabled(editing);
        if (!box->hasFocus())  // (not under someone typing)
            box->setValue(has ? trim->p(k.name, local, k.def) : k.def);
        const auto p = has ? trim->params.find(k.name) : decltype(trim->params)::const_iterator{};
        box->setToolTip(has && p != trim->params.end() && p->second.animated() ? tr("Keyframed: set at the playhead") : QString());
    }
    remove_->setEnabled(!target.empty());
    // (for an SDR target of an HDR master)
    const TrimTarget* shownTarget = s ? findTrimTarget(*s, target) : nullptr;
    const ColorSpace* targetSpace = shownTarget ? findColorSpace(shownTarget->colorSpace) : nullptr;
    toneMapping_->setEnabled(targetSpace && !targetSpace->hdr() && sequenceColorSpace(*s).hdr() && !sceneReferredWorking(*s));
    toneMapping_->setCurrentIndex(std::max(0, toneMapping_->findData(shownTarget ? QString::fromStdString(shownTarget->toneMapping) : QString())));
    reset_->setEnabled(has);
    copy_->setEnabled(editing);
    queue_->setEnabled(s && !s->trimTargets.empty());
    analyse_->setEnabled(s && !s->trimTargets.empty());
    beside_->setEnabled(!target.empty() || beside_->isChecked());
    updating_ = false;
}

bool TrimPanel::addTarget(const QString& preset) {
    const auto& all = trimTargetPresets();
    const auto it = std::find_if(all.begin(), all.end(), [&](const TrimTarget& t) { return t.id == preset.toStdString(); });
    if (it == all.end() || !state_->sequence()) return false;
    const size_t before = state_->sequence()->trimTargets.size();
    const TrimTarget target = *it;
    if (!state_->apply(tr("Add Trim Target"), [target](Project&, Sequence& s) { return edit::addTrimTarget(s, target); })) return false;
    showTarget(QString::fromStdString(state_->sequence()->trimTargets.at(before).id));
    return true;
}

bool TrimPanel::removeShown() {
    const std::string target = shown().toStdString();
    if (target.empty()) return false;
    return state_->apply(tr("Remove Trim Target"), [target](Project&, Sequence& s) { return edit::removeTrimTarget(s, target); });
}

bool TrimPanel::setControl(const QString& name, double value) {
    const std::string target = shown().toStdString(), control = name.toStdString();
    const Trimmed where = trimmed();
    if (target.empty() || !where.clip) return false;
    QString why;
    const bool ok = state_->edit(
        tr("Trim"),
        [&](Project& p, Sequence& s) {
            // (a trim made inside a nested sequence is changed there, where it is)
            Sequence* in = where.inside ? p.findSequence(where.sequence) : &s;
            const edit::Result r = in ? edit::setTrim(*in, where.clip, target, {{control, value}}, where.at, key_->isChecked())
                                      : edit::Result::fail("The nested sequence is gone");
            why = QString::fromStdString(r.error);
            return r.ok;
        },
        QStringLiteral("trim:%1:%2:%3").arg(where.clip).arg(shown(), name));
    if (!ok && !why.isEmpty()) state_->message(why, 4000);
    return ok;
}

bool TrimPanel::resetShot() {
    const std::string target = shown().toStdString();
    const Trimmed where = trimmed();
    if (target.empty() || !where.clip) return false;
    return state_->apply(tr("Reset Trim"), [where, target](Project& p, Sequence& s) {
        Sequence* in = where.inside ? p.findSequence(where.sequence) : &s;
        return in ? edit::resetTrims(*in, {where.clip}, target) : edit::Result::fail("The nested sequence is gone");
    });
}

bool TrimPanel::copyToSelection() {
    const std::string target = shown().toStdString();
    const Id clip = shot();
    const Trimmed where = trimmed();
    if (target.empty() || !clip) return false;
    std::vector<Id> to;
    for (Id id : state_->selectedClips())
        if (id != clip) to.push_back(id);
    if (to.empty()) {
        state_->message(tr("Select the clips to copy the trim onto"), 4000);
        return false;
    }
    if (!where.inside)
        return state_->apply(tr("Copy Trim"), [clip, to, target](Project&, Sequence& s) { return edit::copyTrim(s, clip, to, target); });
    // The trim made inside the nested sequence, as the picture shows it, onto the selected clips here.
    const Sequence* in = state_->project().findSequence(where.sequence);
    const Clip* from = in ? edit::clipById(*in, where.clip) : nullptr;
    const auto it = from ? from->trims.find(target) : decltype(from->trims)::const_iterator{};
    if (!from || it == from->trims.end()) return false;
    const Effect trim = it->second;
    return state_->apply(tr("Copy Trim"), [to, target, trim](Project&, Sequence& s) { return edit::putTrim(s, to, target, &trim); });
}

}  // namespace montage
