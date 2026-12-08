#include "IdeasPanel.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <set>

#include "EditorState.h"
#include "PlaybackController.h"
#include "ThumbnailCache.h"

namespace montage {

namespace {

constexpr int kThumbW = 64, kThumbH = 36, kThumbs = 6;

QString lengthText(double seconds) {
    const int s = int(std::lround(seconds));
    if (s < 60 || s % 60) return IdeasPanel::tr("%n second(s)", "", s);
    return IdeasPanel::tr("%n minute(s)", "", s / 60);
}

QString paceText(ideas::Pace p) {
    switch (p) {
        case ideas::Pace::Calm: return IdeasPanel::tr("Calm");
        case ideas::Pace::Lively: return IdeasPanel::tr("Lively");
        case ideas::Pace::Steady: break;
    }
    return IdeasPanel::tr("Steady");
}

QString titleOf(const ideas::Idea& i) {
    if (!i.plan.title.empty()) return QString::fromStdString(i.plan.title);
    return QString::fromStdString(i.recipeName);
}

}  // namespace

// ---- A card -----------------------------------------------------------------------------------------------------

IdeaCard::IdeaCard(IdeasPanel* panel, int slot, QWidget* parent) : QFrame(parent), panel_(panel), slot_(slot) {
    setObjectName(QStringLiteral("ideaCard%1").arg(slot));
    setFrameShape(QFrame::StyledPanel);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(8, 6, 8, 6);
    v->setSpacing(4);

    auto* nav = new QHBoxLayout;
    back_ = new QToolButton(this);
    back_->setObjectName(QStringLiteral("ideaBack"));
    back_->setArrowType(Qt::LeftArrow);
    back_->setAutoRaise(true);
    back_->setAccessibleName(tr("Previous idea"));
    back_->setToolTip(tr("The idea shown here before (Left)"));
    nav->addWidget(back_);
    position_ = new QLabel(this);
    position_->setObjectName(QStringLiteral("ideaPosition"));
    nav->addWidget(position_, 1, Qt::AlignCenter);
    forward_ = new QToolButton(this);
    forward_->setObjectName(QStringLiteral("ideaForward"));
    forward_->setArrowType(Qt::RightArrow);
    forward_->setAutoRaise(true);
    forward_->setAccessibleName(tr("Next idea"));
    forward_->setToolTip(tr("The idea shown here after this one (Right)"));
    nav->addWidget(forward_);
    v->addLayout(nav);

    title_ = new QLabel(this);
    title_->setObjectName(QStringLiteral("ideaTitle"));
    title_->setTextFormat(Qt::PlainText);
    QFont bold = title_->font();
    bold.setBold(true);
    title_->setFont(bold);
    v->addWidget(title_);
    why_ = new QLabel(this);
    why_->setObjectName(QStringLiteral("ideaWhy"));
    why_->setTextFormat(Qt::PlainText);
    why_->setWordWrap(true);
    v->addWidget(why_);
    thumbs_ = new QLabel(this);
    thumbs_->setObjectName(QStringLiteral("ideaThumbs"));
    thumbs_->setAccessibleName(tr("Shots in this idea"));
    thumbs_->setMinimumHeight(kThumbH);
    v->addWidget(thumbs_);

    auto* buttons = new QHBoxLayout;
    play_ = new QPushButton(tr("Play"), this);
    play_->setObjectName(QStringLiteral("ideaPlay"));
    play_->setCheckable(true);
    play_->setIcon(style()->standardIcon(QStyle::SP_MediaPlay));
    play_->setToolTip(tr("Play this idea in the player; your video stays as it is"));
    use_ = new QPushButton(tr("Use this"), this);
    use_->setObjectName(QStringLiteral("ideaUse"));
    use_->setAccessibleName(tr("Use this idea"));
    use_->setToolTip(tr("Make this idea a new version of your video, beside the one you have (you can undo it)"));
    notThis_ = new QPushButton(tr("Not this"), this);
    notThis_->setObjectName(QStringLiteral("ideaNotThis"));
    notThis_->setAccessibleName(tr("Not this idea"));
    notThis_->setToolTip(tr("Show another idea here; this one will not be suggested again"));
    adjust_ = new QPushButton(tr("Adjust"), this);
    adjust_->setObjectName(QStringLiteral("ideaAdjust"));
    adjust_->setCheckable(true);
    adjust_->setAccessibleName(tr("Adjust this idea"));
    adjust_->setToolTip(tr("Change the length, pace or music, then get a new idea with those settings"));
    for (QPushButton* b : {play_, use_, notThis_, adjust_}) {
        b->setAutoDefault(false);
        buttons->addWidget(b);
    }
    v->addLayout(buttons);

    // The reasons, all optional, offered after Not this.
    reasons_ = new QWidget(this);
    reasons_->setObjectName(QStringLiteral("ideaReasons"));
    auto* rv = new QHBoxLayout(reasons_);
    rv->setContentsMargins(0, 0, 0, 0);
    auto* rl = new QLabel(tr("What was wrong with the last one?"), reasons_);
    rl->setWordWrap(true);
    rv->addWidget(rl, 1);
    const std::pair<ideas::Reason, const char*> reasons[] = {
        {ideas::TooLong, QT_TR_NOOP("Too long")}, {ideas::WrongMusic, QT_TR_NOOP("Wrong music")},
        {ideas::Boring, QT_TR_NOOP("Boring")},    {ideas::WrongPeople, QT_TR_NOOP("Wrong people")}};
    const char* names[] = {"ideaReasonTooLong", "ideaReasonWrongMusic", "ideaReasonBoring", "ideaReasonWrongPeople"};
    int k = 0;
    for (const auto& [bit, text] : reasons) {
        auto* b = new QPushButton(tr(text), reasons_);
        b->setObjectName(QString::fromLatin1(names[k++]));
        b->setAccessibleName(tr(text));
        b->setAutoDefault(false);
        b->setFlat(true);
        b->setProperty("reason", unsigned(bit));
        connect(b, &QPushButton::clicked, this, [this, b] {
            panel_->giveReason(slot_, b->property("reason").toUInt());
            b->setEnabled(false);
        });
        reasonButtons_.push_back(b);
        rv->addWidget(b);
    }
    reasons_->hide();
    v->addWidget(reasons_);

    // Adjust: length, pace and music.
    adjustBox_ = new QWidget(this);
    adjustBox_->setObjectName(QStringLiteral("ideaAdjustBox"));
    auto* av = new QHBoxLayout(adjustBox_);
    av->setContentsMargins(0, 0, 0, 0);
    auto combo = [this, av](const QString& label, const char* name) {
        auto* l = new QLabel(label, adjustBox_);
        auto* c = new QComboBox(adjustBox_);
        c->setObjectName(QString::fromLatin1(name));
        c->setAccessibleName(QString(label).remove(QLatin1Char('&')));
        l->setBuddy(c);
        av->addWidget(l);
        av->addWidget(c);
        connect(c, &QComboBox::currentIndexChanged, this, [this] { adjustChanged(); });
        return c;
    };
    length_ = combo(tr("&Length"), "ideaLength");
    pace_ = combo(tr("&Pace"), "ideaPace");
    music_ = combo(tr("&Music"), "ideaMusic");
    adjustGo_ = new QPushButton(tr("Get a new idea"), adjustBox_);
    adjustGo_->setObjectName(QStringLiteral("ideaAdjustGo"));
    adjustGo_->setAccessibleName(tr("Get a new idea with these settings"));
    adjustGo_->setToolTip(tr("Change the length, pace or music first"));
    adjustGo_->setAutoDefault(false);
    av->addWidget(adjustGo_);
    adjustBox_->hide();
    v->addWidget(adjustBox_);

    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("ideaStatus"));
    status_->setTextFormat(Qt::PlainText);  // (it names a sequence, which may be any text)
    status_->setWordWrap(true);
    v->addWidget(status_);

    connect(back_, &QToolButton::clicked, this, [this] { panel_->back(slot_); });
    connect(forward_, &QToolButton::clicked, this, [this] { panel_->forward(slot_); });
    connect(play_, &QPushButton::clicked, this, [this](bool on) { panel_->play(slot_, on); });
    connect(use_, &QPushButton::clicked, this, [this] { panel_->use(slot_); });
    connect(notThis_, &QPushButton::clicked, this, [this] { panel_->notThis(slot_); });
    connect(adjust_, &QPushButton::toggled, this, [this](bool on) {
        adjustBox_->setVisible(on);
        panel_->equalise();
        if (on) length_->setFocus();
    });
    connect(adjustGo_, &QPushButton::clicked, this, [this] { panel_->adjust(slot_, adjustSettings()); });
    connect(&ThumbnailCache::instance(), &ThumbnailCache::ready, this, [this] {
        if (isVisible()) drawThumbs();
    });
}

void IdeaCard::present(const IdeasPanel::Entry* entry, int at, int count, bool reasons, bool previewing, bool waiting) {
    if (!entry) {
        idea_.reset();
        hide();
        return;
    }
    const ideas::Idea& idea = entry->idea;
    idea_ = idea;
    const QString title = titleOf(idea);
    title_->setText(title);
    title_->setAccessibleName(title);
    why_->setText(QString::fromStdString(idea.why));
    why_->setAccessibleName(why_->text());
    position_->setText(tr("%1 of %2").arg(at + 1).arg(count));
    position_->setAccessibleName(tr("Idea %1 of %2 shown here").arg(at + 1).arg(count));
    back_->setEnabled(at > 0);
    forward_->setEnabled(at + 1 < count);
    setAccessibleName(tr("Idea %1: %2").arg(slot_ + 1).arg(title));
    setAccessibleDescription(why_->text());
    play_->setChecked(previewing);
    play_->setText(previewing ? tr("Stop") : tr("Play"));
    play_->setIcon(style()->standardIcon(previewing ? QStyle::SP_MediaStop : QStyle::SP_MediaPlay));
    play_->setAccessibleName(previewing ? tr("Stop playing this idea") : tr("Play this idea"));
    notThis_->setEnabled(!entry->dismissed);
    if (waiting) status_->setText(tr("Finding a new idea…"));
    else if (entry->dismissed) status_->setText(tr("You turned this one down. You can still use it."));
    else if (!entry->usedAs.isEmpty()) status_->setText(tr("Made as “%1”.").arg(entry->usedAs));
    else status_->setText(QString());
    status_->setAccessibleName(status_->text());
    status_->setVisible(!status_->text().isEmpty());
    reasons_->setVisible(reasons);
    if (!reasons)
        for (QPushButton* b : reasonButtons_) b->setEnabled(true);

    // Adjust starts from the idea's own settings.
    {
        const ideas::Settings& s = idea.settings;
        QSignalBlocker b1(length_), b2(pace_), b3(music_);
        length_->clear();
        std::set<int> lengths{15, 30, 45, 60, 90, 120};
        lengths.insert(std::max(1, int(std::lround(s.seconds))));
        for (const int l : lengths) length_->addItem(lengthText(l), l);
        length_->setCurrentIndex(length_->findData(std::max(1, int(std::lround(s.seconds)))));
        pace_->clear();
        for (const ideas::Pace p : {ideas::Pace::Calm, ideas::Pace::Steady, ideas::Pace::Lively}) pace_->addItem(paceText(p), int(p));
        pace_->setCurrentIndex(pace_->findData(int(s.pace)));
        music_->clear();
        music_->addItem(tr("No music"), QVariant::fromValue<qlonglong>(0));
        for (const MediaItem& m : panel_->state_->project().media)
            if (m.kind == MediaKind::Audio) music_->addItem(QString::fromStdString(m.name), QVariant::fromValue<qlonglong>(m.id));
        if (music_->findData(QVariant::fromValue<qlonglong>(s.music)) < 0)
            music_->addItem(tr("The music this idea uses"), QVariant::fromValue<qlonglong>(s.music));
        music_->setCurrentIndex(music_->findData(QVariant::fromValue<qlonglong>(s.music)));
    }
    adjustChanged();
    drawThumbs();
    QFrame::show();
}

ideas::Settings IdeaCard::adjustSettings() const {
    ideas::Settings s = idea_ ? idea_->settings : ideas::Settings{};
    if (!idea_) return s;
    // Only what the editor changed: a setting left as it was keeps the idea's own value exactly.
    if (length_->currentIndex() >= 0 && length_->currentData().toInt() != int(std::lround(s.seconds))) s.seconds = length_->currentData().toInt();
    if (pace_->currentIndex() >= 0) s.pace = ideas::Pace(pace_->currentData().toInt());
    if (music_->currentIndex() >= 0) s.music = Id(music_->currentData().toLongLong());
    return s;
}

void IdeaCard::adjustChanged() {
    const bool changed = idea_ && !(adjustSettings() == idea_->settings);
    adjustGo_->setEnabled(changed);
    adjustGo_->setToolTip(changed ? tr("A new idea with these settings") : tr("Change the length, pace or music first"));
}

void IdeaCard::drawThumbs() {
    if (!idea_) {
        thumbs_->clear();
        return;
    }
    const Project& p = panel_->state_->project();
    const auto& moments = idea_->plan.moments;
    const int n = int(std::min<size_t>(moments.size(), kThumbs));
    QPixmap strip(std::max(1, n * (kThumbW + 2)), kThumbH);
    strip.fill(Qt::transparent);
    QPainter painter(&strip);
    for (int i = 0; i < n; ++i) {
        const proposal::Moment& m = moments[size_t(i)];
        const QRect r(i * (kThumbW + 2), 0, kThumbW, kThumbH);
        const MediaItem* item = p.findMedia(m.media);
        QImage img;
        if (item && item->hasVideo)
            img = ThumbnailCache::instance().get(QString::fromStdString(item->path), (m.in + m.out) / 2, kThumbW, kThumbH, 0.5, item->colorSpace);
        if (!img.isNull()) {
            painter.drawImage(r, img.scaled(r.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
        } else {
            painter.fillRect(r, palette().color(QPalette::Mid));
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(r, Qt::AlignCenter, item && !item->hasVideo ? QStringLiteral("♪") : QString());
        }
    }
    painter.end();
    thumbs_->setPixmap(strip);
    thumbs_->setAccessibleDescription(tr("%n shot(s)", "", int(moments.size())));
}

void IdeaCard::keyPressEvent(QKeyEvent* e) {
    switch (e->key()) {
        case Qt::Key_Left:
            if (back_->isEnabled()) panel_->back(slot_);
            e->accept();
            return;
        case Qt::Key_Right:
            if (forward_->isEnabled()) panel_->forward(slot_);
            e->accept();
            return;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            if (auto* b = qobject_cast<QAbstractButton*>(focusWidget()); b && b->isEnabled() && isAncestorOf(b)) {
                b->animateClick();
                e->accept();
                return;
            }
            break;
        default: break;
    }
    QFrame::keyPressEvent(e);
}

// ---- The panel ------------------------------------------------------------------------------------------------------

IdeasPanel::IdeasPanel(EditorState* state, PlaybackController* program, std::function<void()> restoreProgram, QWidget* parent)
    : QWidget(parent), state_(state), program_(program), restoreProgram_(std::move(restoreProgram)) {
    setObjectName(QStringLiteral("ideasPanel"));
    setAccessibleName(tr("Ideas"));
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    auto* heading = new QLabel(tr("Ideas"), this);
    QFont bold = heading->font();
    bold.setBold(true);
    heading->setFont(bold);
    v->addWidget(heading);
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* inner = new QWidget(scroll);
    auto* iv = new QVBoxLayout(inner);
    iv->setContentsMargins(0, 0, 0, 0);
    empty_ = new QLabel(tr("Ideas for your video appear here once you add photos, videos or music."), inner);
    empty_->setObjectName(QStringLiteral("ideasEmpty"));
    empty_->setWordWrap(true);
    iv->addWidget(empty_);
    slots_.resize(ideas::kMaxOnScreen);
    for (int i = 0; i < ideas::kMaxOnScreen; ++i) {
        auto* c = new IdeaCard(this, i, inner);
        c->hide();
        cards_.push_back(c);
        iv->addWidget(c);
    }
    iv->addStretch(1);
    scroll->setWidget(inner);
    v->addWidget(scroll, 1);
    // An edit, another sequence or another project ends a preview (the player follows the project again), and ideas
    // whose media went are dropped.
    auto ended = [this] {
        if (previewSlot_ < 0) return;
        const int was = previewSlot_;
        previewSlot_ = -1;
        showSlot(was);
        emit previewChanged(false);
    };
    connect(state_, &EditorState::projectChanged, this, ended);
    connect(state_, &EditorState::sequenceSwitched, this, ended);
    connect(state_, &EditorState::projectChanged, this, [this] { QTimer::singleShot(0, this, [this] { refresh(); }); });
    // Another sequence or project: an idea being made for the one before is stopped, and asked for again. (A project
    // that replaces this one with the same sequence active, as remote grading's or one read again from disk does, says
    // so only by its generation.)
    auto another = [this] {
        if (!asking_) return;
        stopAsking(true);
        QTimer::singleShot(0, this, [this] { pump(); });
    };
    connect(state_, &EditorState::sequenceSwitched, this, another);
    connect(state_, &EditorState::projectChanged, this, [this, another] {
        if (asking_ && asking_->generation != state_->projectGeneration()) another();
    });
}

IdeasPanel::~IdeasPanel() { stopAsking(false); }

void IdeasPanel::setSource(Source source) {
    stopPreview();
    stopAsking(false);
    wanted_.clear();
    source_ = std::move(source);
    for (Slot& s : slots_) s = Slot{};
    for (int i = 0; i < int(slots_.size()); ++i) showSlot(i);
    stale_ = true;
    triedFor_.clear();
    if (isVisible()) refresh();
}

void IdeasPanel::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    // (asks wait while the panel is hidden: those queued then start now, with no edit needed)
    QTimer::singleShot(0, this, [this] {
        if (stale_) refresh();
        pump();
    });
}

std::vector<ideas::Idea> IdeasPanel::onScreen(int except) const {
    std::vector<ideas::Idea> out;
    for (int i = 0; i < int(slots_.size()); ++i)
        if (i != except && slots_[size_t(i)].at >= 0) out.push_back(slots_[size_t(i)].history[size_t(slots_[size_t(i)].at)].idea);
    return out;
}

namespace {

// What ideas are made from: the media and what is known about them (analysis, transcript, shot descriptions), and the
// cut they are for (the active sequence, as proposal::stateOf has it: a polish idea is checked against that).
QByteArray materialSignature(const Project& p) {
    QByteArray sig;
    for (const MediaItem& m : p.media)
        sig += QByteArray::number(qlonglong(m.id)) + ':' + QByteArray::number(m.analysis != nullptr) + QByteArray::number(m.transcript != nullptr) +
               QByteArray::number(qlonglong(m.shots.size())) + ';';
    sig += QByteArray::number(qulonglong(p.activeSequence));
    if (const Sequence* s = p.findSequence(p.activeSequence)) sig += ' ' + QByteArray::fromStdString(proposal::stateOf(*s));
    return sig;
}

}  // namespace

void IdeasPanel::fill() {
    if (source_.ask) {
        for (int i = 0; i < int(slots_.size()); ++i)
            if (slots_[size_t(i)].at < 0 && !waiting(i)) want({i, AskFor::Fill, std::nullopt, {}, 0, {}});
        pump();
        return;
    }
    if (!source_.next) return;
    bool empty = false;
    for (int i = 0; i < int(slots_.size()); ++i) {
        Slot& s = slots_[size_t(i)];
        if (s.at >= 0) continue;
        if (auto idea = source_.next(onScreen(i))) {
            added(s, std::move(*idea));
            showSlot(i);
        } else {
            empty = true;
        }
    }
    triedFor_ = empty ? materialSignature(state_->project()) : QByteArray();
    equalise();
}

void IdeasPanel::refresh(bool force) {
    if (!isVisible()) {
        stale_ = true;
        return;
    }
    stale_ = false;
    for (int i = 0; i < int(slots_.size()); ++i) {
        Slot& s = slots_[size_t(i)];
        // (a version an idea was made as and then undone is no longer said to be made)
        for (Entry& e : s.history)
            if (!e.usedAs.isEmpty() &&
                std::none_of(state_->project().sequences.begin(), state_->project().sequences.end(), [&](const auto& q) { return QString::fromStdString(q.name) == e.usedAs; }))
                e.usedAs.clear();
        const size_t before = s.history.size();
        const Entry* current = s.at >= 0 ? &s.history[size_t(s.at)] : nullptr;
        const std::string currentKey = current ? current->idea.key : std::string();
        std::erase_if(s.history, [this](const Entry& e) { return !proposal::check(state_->project(), e.idea.plan).empty(); });
        if (s.history.size() == before) continue;
        if (previewSlot_ == i) stopPreview();
        s.reasonsFor = -1;
        s.at = s.history.empty() ? -1 : int(s.history.size()) - 1;
        for (size_t k = 0; k < s.history.size(); ++k)
            if (s.history[k].idea.key == currentKey) s.at = int(k);
        showSlot(i);
    }
    // (an edit that changes nothing the ideas are made from does not ask again for ideas that could not be made)
    if (force || triedFor_.isEmpty() || triedFor_ != materialSignature(state_->project())) fill();
}

int IdeasPanel::cardCount() const {
    int n = 0;
    for (const Slot& s : slots_) n += s.at >= 0;
    return n;
}

IdeaCard* IdeasPanel::card(int slot) const { return valid(slot) ? cards_[size_t(slot)] : nullptr; }

const ideas::Idea* IdeasPanel::shown(int slot) const {
    if (!valid(slot) || slots_[size_t(slot)].at < 0) return nullptr;
    return &slots_[size_t(slot)].history[size_t(slots_[size_t(slot)].at)].idea;
}

int IdeasPanel::historySize(int slot) const { return valid(slot) ? int(slots_[size_t(slot)].history.size()) : 0; }
int IdeasPanel::position(int slot) const { return valid(slot) ? slots_[size_t(slot)].at : -1; }

void IdeasPanel::showSlot(int slot) {
    if (!valid(slot)) return;
    const Slot& s = slots_[size_t(slot)];
    IdeaCard* c = cards_[size_t(slot)];
    const bool hadFocus = c->isAncestorOf(QApplication::focusWidget()) || c->hasFocus();
    c->present(s.at >= 0 ? &s.history[size_t(s.at)] : nullptr, s.at, int(s.history.size()), s.reasonsFor >= 0, previewSlot_ == slot,
               waiting(slot));
    // (a control that turned off keeps the focus on its card, for the keys)
    if (hadFocus && c->isVisible() && (!QApplication::focusWidget() || !QApplication::focusWidget()->isEnabled() || !QApplication::focusWidget()->isVisible()))
        c->setFocus();
    empty_->setText(waiting() ? tr("Finding ideas for your video…") : tr("Ideas for your video appear here once you add photos, videos or music."));
    empty_->setVisible(cardCount() == 0);
    equalise();
}

void IdeasPanel::equalise() {
    // Every card the same size: the tallest one's height for all.
    int h = 0;
    for (IdeaCard* c : cards_)
        if (!c->isHidden()) {
            c->setMinimumHeight(0);
            c->setMaximumHeight(QWIDGETSIZE_MAX);
            h = std::max(h, c->sizeHint().height());
        }
    for (IdeaCard* c : cards_)
        if (!c->isHidden()) c->setFixedHeight(h);
}

bool IdeasPanel::back(int slot) {
    if (!valid(slot) || slots_[size_t(slot)].at <= 0) return false;
    if (previewSlot_ == slot) stopPreview();
    Slot& s = slots_[size_t(slot)];
    --s.at;
    s.reasonsFor = -1;
    showSlot(slot);
    return true;
}

bool IdeasPanel::forward(int slot) {
    if (!valid(slot)) return false;
    Slot& s = slots_[size_t(slot)];
    if (s.at < 0 || s.at + 1 >= int(s.history.size())) return false;  // (the newest: forward makes nothing)
    if (previewSlot_ == slot) stopPreview();
    ++s.at;
    s.reasonsFor = -1;
    showSlot(slot);
    return true;
}

bool IdeasPanel::play(int slot, bool on) {
    if (!on) {
        if (previewSlot_ == slot) stopPreview();
        else showSlot(slot);
        return true;
    }
    const ideas::Idea* idea = shown(slot);
    if (!idea) return false;
    if (previewSlot_ >= 0 && previewSlot_ != slot) stopPreview();
    Project cut;
    Id seq = 0;
    std::string err;
    if (!proposal::preview(state_->project(), idea->plan, cut, &seq, &err)) {
        state_->message(QString::fromStdString(err), 6000);
        showSlot(slot);
        return false;
    }
    const bool was = previewSlot_ >= 0;
    previewSlot_ = slot;
    program_->setProject(cut, seq);
    program_->seek(0);
    program_->play();
    showSlot(slot);
    if (!was) emit previewChanged(true);
    return true;
}

void IdeasPanel::stopPreview() {
    if (previewSlot_ < 0) return;
    const int was = previewSlot_;
    const FrameTime keep = state_->playhead();
    program_->pause();
    previewSlot_ = -1;
    if (restoreProgram_) restoreProgram_();
    program_->seek(keep);  // (where the editor was: a preview never moves the playhead)
    state_->setPlayhead(keep);
    showSlot(was);
    emit previewChanged(false);
}

Id IdeasPanel::use(int slot) {
    if (!shown(slot)) return 0;
    stopPreview();
    Slot& s = slots_[size_t(slot)];
    const ideas::Idea idea = s.history[size_t(s.at)].idea;
    const size_t at = size_t(s.at);
    Id made = 0;
    std::string err;
    state_->edit(tr("Use This Idea"), [&](Project& p, Sequence&) {
        const Id active = p.activeSequence;
        made = proposal::apply(p, idea.plan, &err);
        p.activeSequence = active;  // (switched to below, as the window switches to any sequence)
        if (made && made != active && p.findSequence(active)) p.findSequence(made)->playhead = p.findSequence(active)->playhead;
        return made != 0;
    });
    if (!made) {
        state_->message(err.empty() ? tr("This idea could not be made") : QString::fromStdString(err), 6000);
        return 0;
    }
    state_->setActiveSequence(made);
    if (at < s.history.size()) {
        if (const Sequence* q = state_->project().findSequence(made)) s.history[at].usedAs = QString::fromStdString(q->name);
    }
    s.reasonsFor = -1;
    if (source_.used) source_.used(idea);
    state_->message(tr("Your idea is now “%1”: Edit › Undo takes it back").arg(QString::fromStdString(state_->sequence() ? state_->sequence()->name : "")), 6000);
    showSlot(slot);
    return made;
}

bool IdeasPanel::notThis(int slot) {
    if (!shown(slot)) return false;
    Slot& s = slots_[size_t(slot)];
    Entry& e = s.history[size_t(s.at)];
    if (e.dismissed) return false;
    if (previewSlot_ == slot) stopPreview();
    e.dismissed = true;
    const ideas::Idea old = e.idea;
    const int oldAt = s.at;
    if (source_.dismissed) source_.dismissed(old);
    s.reasonsFor = oldAt;
    if (source_.ask) {
        // (the new idea comes when it is made; the card says so meanwhile)
        want({slot, AskFor::NotThis, std::nullopt, {}, 0, {}});
        showSlot(slot);
        pump();
        return true;
    }
    // A new idea in its place at once (added after the newest), the reasons offered for the one turned down.
    bool got = false;
    if (source_.next)
        if (auto idea = source_.next(onScreen(slot))) {
            added(s, std::move(*idea));
            got = true;
        }
    showSlot(slot);
    if (!got) state_->message(tr("No new idea right now: try Adjust, or add more photos, videos or music"), 6000);
    return true;
}

void IdeasPanel::giveReason(int slot, unsigned reason) {
    if (!valid(slot)) return;
    const Slot& s = slots_[size_t(slot)];
    if (s.reasonsFor < 0 || s.reasonsFor >= int(s.history.size())) return;
    if (source_.reasons) source_.reasons(s.history[size_t(s.reasonsFor)].idea, reason);
    state_->message(tr("Thanks: later ideas will take that into account"), 4000);
}

bool IdeasPanel::adjust(int slot, const ideas::Settings& settings) {
    const ideas::Idea* current = shown(slot);
    // Adjust acts only on a setting the editor changed.
    if (!current || settings == current->settings || !(source_.adjusted || source_.ask)) return false;
    const ideas::Idea from = *current;
    if (previewSlot_ == slot) stopPreview();
    if (source_.ask) {
        want({slot, AskFor::Adjust, from, settings, 0, {}});
        cards_[size_t(slot)]->adjust_->setChecked(false);
        showSlot(slot);
        pump();
        return true;
    }
    auto idea = source_.adjusted(from, settings, onScreen(slot));
    if (!idea) {
        state_->message(tr("No idea with these settings yet: try another length, pace or music"), 6000);
        return false;
    }
    Slot& s = slots_[size_t(slot)];
    added(s, std::move(*idea));
    s.reasonsFor = -1;
    cards_[size_t(slot)]->adjust_->setChecked(false);
    showSlot(slot);
    return true;
}

void IdeasPanel::added(Slot& s, ideas::Idea idea) {
    s.history.push_back(Entry{std::move(idea), false, QString()});
    // (a card keeps its newest ideas; the oldest go, and what pointed at them moves with the rest)
    if (int(s.history.size()) > kMostKept) {
        const int drop = int(s.history.size()) - kMostKept;
        s.history.erase(s.history.begin(), s.history.begin() + drop);
        s.reasonsFor = s.reasonsFor >= drop ? s.reasonsFor - drop : -1;
    }
    s.at = int(s.history.size()) - 1;
}

bool IdeasPanel::waiting(int slot) const {
    if (asking_ && (slot < 0 || asking_->slot == slot)) return true;
    return std::any_of(wanted_.begin(), wanted_.end(), [&](const Wanted& w) { return slot < 0 || w.slot == slot; });
}

void IdeasPanel::retitle(const std::string& key, const std::string& title) {
    if (title.empty()) return;
    for (int i = 0; i < int(slots_.size()); ++i) {
        bool changed = false;
        for (Entry& e : slots_[size_t(i)].history)
            if (e.idea.key == key && e.idea.plan.title != title) e.idea.plan.title = title, changed = true;
        if (changed) showSlot(i);
    }
}

void IdeasPanel::want(Wanted w) {
    if (!valid(w.slot)) return;
    wanted_.push_back(std::move(w));
}

void IdeasPanel::pump() {
    if (asking_ || wanted_.empty() || !source_.ask || !isVisible()) return;
    Wanted w = std::move(wanted_.front());
    wanted_.pop_front();
    Source::Ask a;
    a.onScreen = onScreen(w.slot);
    if (w.kind == AskFor::Adjust) a.from = w.from, a.settings = w.settings;
    w.token = ++askToken_;
    w.material = materialSignature(state_->project());
    w.generation = state_->projectGeneration();
    const int slot = w.slot, token = w.token;
    asking_ = std::move(w);
    showSlot(slot);
    QPointer<IdeasPanel> self(this);
    source_.ask(a, [self, token](std::optional<ideas::Idea> idea) {
        if (self) self->answered(token, std::move(idea));
    });
}

void IdeasPanel::answered(int token, std::optional<ideas::Idea> idea) {
    if (!asking_ || asking_->token != token) return;  // (an ask stopped since: its answer is for what was)
    const Wanted w = std::move(*asking_);
    asking_.reset();
    Slot& s = slots_[size_t(w.slot)];
    const QByteArray now = materialSignature(state_->project());
    // (made for the project as it was: an idea it no longer takes counts as none)
    if (idea && !proposal::check(state_->project(), idea->plan).empty()) idea.reset();
    if (!idea && now != w.material) {
        // Nothing for what the project was, and what ideas are made from has changed since (an edit to the cut a polish
        // idea was made for, media added): asked for again.
        Wanted again = w;
        wanted_.push_front(std::move(again));
        showSlot(w.slot);
        pump();
        return;
    }
    switch (w.kind) {
    case AskFor::Fill:
        if (idea) {
            added(s, std::move(*idea));
        } else {
            // Nothing new from this material: the other empty cards wait for it to change too.
            triedFor_ = materialSignature(state_->project());
            std::erase_if(wanted_, [](const Wanted& x) { return x.kind == AskFor::Fill; });
        }
        break;
    case AskFor::NotThis:
        if (idea) added(s, std::move(*idea));
        else state_->message(tr("No new idea right now: try Adjust, or add more photos, videos or music"), 6000);
        break;
    case AskFor::Adjust:
        if (idea) {
            added(s, std::move(*idea));
            s.reasonsFor = -1;
        } else {
            state_->message(tr("No idea with these settings yet: try another length, pace or music"), 6000);
        }
        break;
    }
    for (int i = 0; i < int(slots_.size()); ++i) showSlot(i);
    pump();
}

void IdeasPanel::stopAsking(bool again) {
    if (!asking_) return;
    ++askToken_;
    if (source_.cancel) source_.cancel();
    if (again) wanted_.push_front(std::move(*asking_));
    asking_.reset();
}

}  // namespace montage
