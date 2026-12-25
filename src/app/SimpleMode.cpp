#include "SimpleMode.h"

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListView>
#include <QLocale>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QRandomGenerator>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QSlider>
#include <QSplitter>
#include <QStatusBar>
#include <QStyle>
#include <QTabBar>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <set>

#include "Accessibility.h"
#include "EditorState.h"
#include "GettingStarted.h"
#include "IdeaSource.h"
#include "IdeasPanel.h"
#include "Keymap.h"
#include "MediaBinModel.h"
#include "MonitorPanel.h"
#include "PlaybackController.h"
#include "Settings.h"
#include "SimpleAnalysis.h"
#include "SimpleExportButton.h"
#include "StartWindow.h"
#include "StarterPackMenu.h"
#include "StoryRow.h"
#include "core/StarterPack.h"

namespace montage {

namespace {

constexpr const char* kModeKey = "simple/mode";
constexpr const char* kAskedKey = "simple/asked";
constexpr const char* kOwn = "montageSimpleOwn";  // a command of Simple mode's own (its keys are never put away)

// The media as big tiles: files dropped on them are added; Enter or a double-click puts one in the story.
class MediaTiles : public QListView {
public:
    explicit MediaTiles(QWidget* parent) : QListView(parent) {}
    std::function<void(const QStringList&)> dropped;
    std::function<void(const QModelIndex&)> opened;

protected:
    void keyPressEvent(QKeyEvent* e) override {
        if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && currentIndex().isValid() && opened) {
            opened(currentIndex());
            e->accept();
            return;
        }
        QListView::keyPressEvent(e);
    }
    static QStringList files(const QMimeData* m) {
        QStringList out;
        if (!m || !m->hasUrls()) return out;
        for (const QUrl& u : m->urls())
            if (u.isLocalFile()) out << u.toLocalFile();
        return out;
    }
    void dragEnterEvent(QDragEnterEvent* e) override {
        if (!files(e->mimeData()).isEmpty()) e->acceptProposedAction();
        else QListView::dragEnterEvent(e);
    }
    void dragMoveEvent(QDragMoveEvent* e) override {
        if (!files(e->mimeData()).isEmpty()) e->acceptProposedAction();
        else QListView::dragMoveEvent(e);
    }
    void dropEvent(QDropEvent* e) override {
        const QStringList f = files(e->mimeData());
        if (f.isEmpty()) {
            QListView::dropEvent(e);
            return;
        }
        e->acceptProposedAction();
        if (dropped) dropped(f);
    }
};

QString clock(double seconds) {
    const int s = std::max(0, int(std::floor(seconds)));
    return QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
}

QAction* command(QWidget* window, const char* id) { return keymap::find(window, QString::fromLatin1(id)); }

// The panel a tab of one of the window's groups of tabbed panels stands for (Qt keeps the panel's address as the
// tab's data), or null when that names none of the window's panels.
QDockWidget* tabPanel(QMainWindow* window, const QTabBar* bar, int i) {
    const quintptr id = bar->tabData(i).value<quintptr>();
    if (!id) return nullptr;
    for (QDockWidget* d : window->findChildren<QDockWidget*>())
        if (reinterpret_cast<quintptr>(d) == id) return d;
    return nullptr;
}

}  // namespace

// ---- The Simple view ------------------------------------------------------------------------------------------------

SimpleView::SimpleView(EditorState* state, PlaybackController* program, std::function<void()> restoreProgram, QAction* fullScreen, QWidget* parent)
    : QWidget(parent), state_(state), program_(program) {
    setObjectName(QStringLiteral("simpleView"));
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(8, 8, 8, 8);
    auto* split = new QSplitter(Qt::Vertical, this);
    split->setObjectName(QStringLiteral("simpleSplit"));
    split->setChildrenCollapsible(false);
    outer->addWidget(split);
    auto* top = new QWidget(split);
    auto* row = new QHBoxLayout(top);
    row->setContentsMargins(0, 0, 0, 0);

    // Media: big tiles, the Add button, drag and drop.
    auto* media = new QWidget(top);
    media->setObjectName(QStringLiteral("simpleMediaPart"));
    auto* mv = new QVBoxLayout(media);
    mv->setContentsMargins(0, 0, 0, 0);
    auto* mediaTitle = new QLabel(tr("Your media"), media);
    QFont bold = mediaTitle->font();
    bold.setBold(true);
    mediaTitle->setFont(bold);
    mv->addWidget(mediaTitle);
    auto* tiles = new MediaTiles(media);
    tiles_ = tiles;
    tiles_->setObjectName(QStringLiteral("simpleMedia"));
    tiles_->setAccessibleName(tr("Your media"));
    tiles_->setAccessibleDescription(tr("Drag a tile to the story row, or press Enter to add it to the end of the story"));
    tiles_->setViewMode(QListView::IconMode);
    tiles_->setResizeMode(QListView::Adjust);
    tiles_->setMovement(QListView::Static);
    tiles_->setIconSize(QSize(MediaBinModel::kThumbW, MediaBinModel::kThumbH));
    tiles_->setGridSize(QSize(MediaBinModel::kThumbW + 24, MediaBinModel::kThumbH + 40));
    tiles_->setWordWrap(true);
    tiles_->setUniformItemSizes(true);
    tiles_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tiles_->setDragDropMode(QAbstractItemView::DragOnly);
    tiles_->setAcceptDrops(true);  // (files from the desktop)
    tiles_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    model_ = new MediaBinModel(state_, this);
    tiles_->setModel(model_);
    tiles->dropped = [this](const QStringList& f) { addFiles(f); };
    tiles->opened = [this](const QModelIndex& i) {
        if (const Id id = model_->mediaAt(i.row())) emit tileActivated(id);
    };
    connect(tiles_, &QListView::doubleClicked, this, [tiles](const QModelIndex& i) { tiles->opened(i); });
    mv->addWidget(tiles_, 1);
    empty_ = new QLabel(tr("Add photos, videos and music, or drag them here from your computer."), media);
    empty_->setObjectName(QStringLiteral("simpleMediaEmpty"));
    empty_->setWordWrap(true);
    empty_->setAlignment(Qt::AlignCenter);
    mv->addWidget(empty_);
    auto* buttons = new QHBoxLayout;
    add_ = new QPushButton(tr("Add photos, videos and music"), media);
    add_->setObjectName(QStringLiteral("simpleAdd"));
    add_->setAccessibleName(tr("Add photos, videos and music"));
    add_->setToolTip(tr("Choose files to add (Ctrl+I); you can also drag them onto your media"));
    connect(add_, &QPushButton::clicked, this, [this] { addDialog(); });
    buttons->addWidget(add_);
    starter_ = new StarterPackMenu(state_, this);
    auto* starter = new QPushButton(tr("Starter pack"), media);
    starter->setObjectName(QStringLiteral("simpleStarter"));
    starter->setAccessibleName(tr("Starter pack"));
    starter->setToolTip(tr("Free music, sounds and title styles to use in your video"));
    starter->setMenu(starter_);
    buttons->addWidget(starter);
    export_ = new QWidget(media);
    export_->setObjectName(QStringLiteral("simpleExportPlace"));
    auto* exportRow = new QHBoxLayout(export_);
    exportRow->setContentsMargins(0, 0, 0, 0);
    exportRow->addWidget(new SimpleExportButton(state_, export_));  // (Phone, Widescreen or Square)
    buttons->addWidget(export_);
    buttons->addStretch(1);
    mv->addLayout(buttons);
    row->addWidget(media, 3);

    // The player: one viewer with play, a scrub bar and full screen.
    auto* playerPart = new QWidget(top);
    playerPart->setObjectName(QStringLiteral("simplePlayerPart"));
    auto* pv = new QVBoxLayout(playerPart);
    pv->setContentsMargins(0, 0, 0, 0);
    player_ = new ViewerWidget(playerPart);
    player_->setObjectName(QStringLiteral("simplePlayer"));
    player_->setAccessibleName(tr("Player"));
    player_->setMinimumSize(320, 180);
    connect(program_, &PlaybackController::frameRendered, player_, [this](const QImage& img, FrameTime t) { player_->setImage(img, t); });
    program_->shownBy(player_, [v = player_] { return v->shownWidth(); });
    pv->addWidget(player_, 1);
    auto* transport = new QHBoxLayout;
    play_ = new QToolButton(playerPart);
    play_->setObjectName(QStringLiteral("simplePlay"));
    play_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    play_->setAutoRaise(true);
    play_->setIconSize(QSize(24, 24));
    connect(play_, &QToolButton::clicked, program_, &PlaybackController::togglePlay);
    transport->addWidget(play_);
    scrub_ = new QSlider(Qt::Horizontal, playerPart);
    scrub_->setObjectName(QStringLiteral("simpleScrub"));
    scrub_->setAccessibleName(tr("Position"));
    scrub_->setToolTip(tr("Drag to move through the video"));
    connect(scrub_, &QSlider::valueChanged, this, [this](int v) {
        if (!scrubbing_) program_->seek(FrameTime(v));
    });
    transport->addWidget(scrub_, 1);
    time_ = new QLabel(playerPart);
    time_->setObjectName(QStringLiteral("simpleTime"));
    transport->addWidget(time_);
    fullScreen_ = new QToolButton(playerPart);
    fullScreen_->setObjectName(QStringLiteral("simpleFullScreen"));
    fullScreen_->setAutoRaise(true);
    fullScreen_->setIcon(style()->standardIcon(QStyle::SP_TitleBarMaxButton));
    fullScreen_->setAccessibleName(tr("Full screen"));
    fullScreen_->setToolTip(tr("Play full screen (Esc to come back)"));
    if (fullScreen) connect(fullScreen_, &QToolButton::clicked, fullScreen, &QAction::trigger);
    transport->addWidget(fullScreen_);
    pv->addLayout(transport);
    row->addWidget(playerPart, 4);

    // The Ideas panel's place.
    ideasPlace_ = new QWidget(top);
    ideasPlace_->setObjectName(QStringLiteral("simpleIdeas"));
    ideasPlace_->setAccessibleName(tr("Ideas"));
    auto* iv = new QVBoxLayout(ideasPlace_);
    iv->setContentsMargins(0, 0, 0, 0);
    ideas_ = new IdeasPanel(state_, program_, std::move(restoreProgram), ideasPlace_);
    iv->addWidget(ideas_);
    moreIdeas_ = new QPushButton(ideasPlace_);
    moreIdeas_->setObjectName(QStringLiteral("simpleMoreIdeas"));
    moreIdeas_->setToolTip(tr("Download the optional models (what is said, what each shot shows, titles in words) for more ideas"));
    connect(moreIdeas_, &QPushButton::clicked, this, [this] {
        if (offerModelsHook) offerModelsHook();
        else offerSimpleModels(window());
        refreshModelsOffer();
        ideas_->refresh(true);
    });
    iv->addWidget(moreIdeas_, 0, Qt::AlignLeft);
    row->addWidget(ideasPlace_, 3);

    // The story row's place (and the selected clip's settings beside it).
    auto* bottom = new QWidget(split);
    auto* brow = new QHBoxLayout(bottom);
    brow->setContentsMargins(0, 0, 0, 0);
    storyRow_ = new QWidget(bottom);
    storyRow_->setObjectName(QStringLiteral("simpleStoryRow"));
    storyRow_->setAccessibleName(tr("Story row"));
    storyRow_->setMinimumHeight(120);
    auto* sv = new QVBoxLayout(storyRow_);
    sv->setContentsMargins(0, 0, 0, 0);
    story_ = new StoryRow(state_, storyRow_);
    sv->addWidget(story_);
    brow->addWidget(storyRow_, 1);
    clipSettings_ = new QWidget(bottom);
    clipSettings_->setObjectName(QStringLiteral("simpleClipSettings"));
    auto* cv = new QVBoxLayout(clipSettings_);
    cv->setContentsMargins(0, 0, 0, 0);
    settings_ = new StoryClipSettings(state_, clipSettings_);
    cv->addWidget(settings_);
    brow->addWidget(clipSettings_);
    // A tile opened, and the starter pack's titles and music: into the story's rows.
    connect(this, &SimpleView::tileActivated, story_, [this](Id m) { story_->addMedia({m}); });
    connect(starter_, &StarterPackMenu::titleChosen, story_, &StoryRow::addTitleStyle);
    connect(starter_, &StarterPackMenu::mediaAdded, story_, [this](Id m, bool music) {
        if (music) story_->addMedia({m});  // (to the music row; a sound waits in your media to be dragged where it goes)
    });
    split->addWidget(top);
    split->addWidget(bottom);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    // The split between the top parts and the story row is kept between runs: where it was last left.
    if (const QByteArray was = appSettings().value(QStringLiteral("simple/split")).toByteArray(); !was.isEmpty())
        split->restoreState(was);
    connect(split, &QSplitter::splitterMoved, this,
            [split] { appSettings().setValue(QStringLiteral("simple/split"), split->saveState()); });

    // Simple's own commands: Play / Pause while the media, the player or the story row has the focus (elsewhere Space
    // presses the focused button), and Add anywhere in the view.
    playAction_ = new QAction(tr("Play / Pause"), this);
    playAction_->setObjectName(QStringLiteral("simplePlayPause"));
    playAction_->setProperty(kOwn, true);
    playAction_->setShortcut(QKeySequence(Qt::Key_Space));
    playAction_->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(playAction_, &QAction::triggered, program_, &PlaybackController::togglePlay);
    for (QWidget* w : {static_cast<QWidget*>(tiles_), playerPart, storyRow_}) w->addAction(playAction_);
    addAction_ = new QAction(tr("Add Photos, Videos and Music…"), this);
    addAction_->setObjectName(QStringLiteral("simpleAddMedia"));
    addAction_->setProperty(kOwn, true);
    addAction_->setShortcut(QKeySequence(QStringLiteral("Ctrl+I")));
    addAction_->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(addAction_, &QAction::triggered, this, [this] { addDialog(); });
    QWidget::addAction(addAction_);

    auto showPlaying = [this](bool playing) {
        play_->setIcon(style()->standardIcon(playing ? QStyle::SP_MediaPause : QStyle::SP_MediaPlay));
        play_->setAccessibleName(playing ? tr("Pause") : tr("Play"));
        play_->setToolTip(playing ? tr("Pause (Space)") : tr("Play (Space)"));
    };
    showPlaying(program_->isPlaying());
    connect(program_, &PlaybackController::playingChanged, this, showPlaying);
    connect(program_, &PlaybackController::positionChanged, this, [this](FrameTime t) { showPosition(t); });

    refresh_.setSingleShot(true);
    refresh_.setInterval(0);
    connect(&refresh_, &QTimer::timeout, this, [this] {
        refreshMedia();
        refreshScrub();
    });
    connect(state_, &EditorState::projectChanged, &refresh_, qOverload<>(&QTimer::start));
    connect(state_, &EditorState::sequenceSwitched, &refresh_, qOverload<>(&QTimer::start));
    connect(state_, &EditorState::mediaReady, model_, [this] { model_->refreshThumbnails(); });
    refreshMedia();
    refreshScrub();

    // Ideas from the recipes over the open project; what the editor turns down or uses is learned for this user.
    // (made off the window's thread, on a copy of the generator and a snapshot of the project; app/IdeaSource)
    ideaSource_ = new IdeaSource(state_, QRandomGenerator::global()->generate64(), this);
    connect(ideaSource_, &IdeaSource::retitled, ideas_, [this](const QString& key, const QString& title) {
        ideas_->retitle(key.toStdString(), title.toStdString());
    });
    ideas_->setSource(ideaSource_->source());
    forget_ = new QAction(tr("Forget My Idea Preferences"), this);
    forget_->setObjectName(QStringLiteral("forgetIdeaPreferences"));
    forget_->setProperty(kOwn, true);
    connect(forget_, &QAction::triggered, this, [this] {
        ideas::IdeaPreferences::forget();
        ideaSource_->generator()->setPreferences({}, true);
        access::announce(this, tr("What Montage learned from your choices of ideas is forgotten"));
    });
    refreshModelsOffer();
}

void SimpleView::refreshModelsOffer() {
    const bool missing = simpleModelsMissing();
    if (missing) {
        const QString size = QLocale().formattedDataSize(missingSimpleModelBytes(), 0);
        moreIdeas_->setText(tr("Get more ideas (%1)").arg(size));
        moreIdeas_->setAccessibleName(tr("Get more ideas: download %1 of models").arg(size));
    }
    moreIdeas_->setVisible(missing);
}

SimpleView::~SimpleView() = default;

ideas::IdeaGenerator* SimpleView::generator() const { return ideaSource_->generator(); }

std::vector<Id> SimpleView::shownMedia() const {
    std::vector<Id> ids;
    for (const MediaItem& m : state_->project().media)
        if (m.kind != MediaKind::Sequence) ids.push_back(m.id);
    return ids;
}

void SimpleView::refreshMedia() {
    const std::vector<Id> ids = shownMedia();
    if (ids != model_->media()) model_->setMedia(ids);
    empty_->setVisible(ids.empty());
}

void SimpleView::refreshScrub() {
    const Sequence* s = program_->sequence();
    const FrameTime length = s ? s->duration() : 0;
    {
        QSignalBlocker b(scrub_);
        scrub_->setRange(0, int(std::max<FrameTime>(0, length - 1)));
        scrub_->setPageStep(s ? std::max(1, int(std::lround(s->fpsValue() * 5))) : 1);
        scrub_->setSingleStep(s ? std::max(1, int(std::lround(s->fpsValue()))) : 1);
    }
    scrub_->setEnabled(length > 0);
    showPosition(program_->position());
}

void SimpleView::showPosition(FrameTime t) {
    const Sequence* s = program_->sequence();
    if (scrub_->maximum() + 1 != (s ? s->duration() : 0) && s && s->duration() > 0) {
        refreshScrub();  // (a preview or another sequence: its own length)
        return;
    }
    scrubbing_ = true;
    scrub_->setValue(int(t));
    scrubbing_ = false;
    const double fps = s ? s->fpsValue() : 0;
    time_->setText(fps > 0 ? tr("%1 of %2").arg(clock(double(t) / fps), clock(double(s->duration()) / fps)) : QString());
    time_->setAccessibleName(time_->text());
}

std::vector<Id> SimpleView::addFiles(const QStringList& paths) {
    if (paths.isEmpty()) return {};
    QStringList errors;
    const std::vector<Id> ids = state_->importFiles(paths, &errors);
    if (!errors.isEmpty()) QMessageBox::warning(this, tr("Add Photos, Videos and Music"), errors.join(QLatin1Char('\n')));
    if (!ids.empty()) state_->message(tr("Added %n file(s)", "", int(ids.size())));
    refreshMedia();
    return ids;
}

void SimpleView::addDialog() {
    QStringList files;
    if (chooseFilesHook) {
        files = chooseFilesHook();
    } else {
        QSettings settings = appSettings();
        files = QFileDialog::getOpenFileNames(
            this, tr("Add Photos, Videos and Music"), settings.value("lastImportDir").toString(),
            tr("Photos, videos and music (*.mp4 *.mov *.mkv *.avi *.webm *.m4v *.mts *.m2ts *.mpg *.mpeg *.wmv *.gif *.wav *.mp3 "
               "*.aac *.m4a *.flac *.ogg *.opus *.aif *.aiff *.png *.jpg *.jpeg *.heic *.tif *.tiff *.bmp *.webp);;All files (*)"));
        if (!files.isEmpty()) settings.setValue("lastImportDir", QFileInfo(files.first()).absolutePath());
    }
    addFiles(files);
}

// ---- The switch ---------------------------------------------------------------------------------------------------

const QStringList& SimpleMode::basicCommands() {
    static const QStringList ids{QStringLiteral("File/New Project"), QStringLiteral("File/Open Project"), QStringLiteral("File/Save"),
                                 QStringLiteral("File/Save As"),     QStringLiteral("File/Quit"),         QStringLiteral("Edit/Undo"),
                                 QStringLiteral("Edit/Redo"),        QStringLiteral("Playback/Full Screen Program"),
                                 QStringLiteral("View/Simple Mode")};
    return ids;
}

SimpleMode::SimpleMode(QMainWindow* window, EditorState* state, PlaybackController* program, std::function<void()> restoreProgram)
    : QObject(window), window_(window), state_(state), program_(program), restoreProgram_(std::move(restoreProgram)) {
    // View › Simple Mode, before the Window menu.
    QAction* before = nullptr;
    for (QAction* a : window_->menuBar()->actions())
        if (a->menu() && a->menu()->property("sourceTitle").toString() == QLatin1String("&Window")) before = a;
    auto* view = new QMenu(tr("&View"), window_->menuBar());
    view->setObjectName(QStringLiteral("viewMenu"));
    view->setProperty("sourceTitle", QStringLiteral("&View"));
    window_->menuBar()->insertMenu(before, view);
    action_ = view->addAction(tr("&Simple Mode"));
    action_->setObjectName(QStringLiteral("simpleMode"));
    action_->setCheckable(true);
    action_->setShortcutContext(Qt::WindowShortcut);
    action_->setToolTip(tr("Simple: your media, a player, the story row and ideas. Full: every panel and command."));
    window_->addAction(action_);
    keymap::registerAction(action_, QStringLiteral("&View"), QStringLiteral("&Simple Mode"));
    connect(action_, &QAction::triggered, this, [this](bool on) { setSimple(on); });

    // The switch at the top right.
    switch_ = new QWidget(window_->menuBar());
    switch_->setObjectName(QStringLiteral("modeSwitch"));
    switch_->setAccessibleName(tr("Simple or Full mode"));
    auto* row = new QHBoxLayout(switch_);
    row->setContentsMargins(4, 0, 4, 0);
    row->setSpacing(0);
    buttons_ = new QButtonGroup(switch_);
    buttons_->setExclusive(true);
    for (const bool simple : {true, false}) {
        auto* b = new QToolButton(switch_);
        b->setObjectName(simple ? QStringLiteral("modeSimple") : QStringLiteral("modeFull"));
        b->setText(simple ? tr("Simple") : tr("Full"));
        b->setAccessibleName(simple ? tr("Simple mode") : tr("Full mode"));
        b->setToolTip(simple ? tr("Your media, a player, the story row and ideas") : tr("Every panel and command"));
        b->setCheckable(true);
        b->setAutoRaise(true);
        buttons_->addButton(b, simple ? 1 : 0);
        row->addWidget(b);
    }
    window_->menuBar()->setCornerWidget(switch_, Qt::TopRightCorner);
    connect(buttons_, &QButtonGroup::idClicked, this, [this](int id) { setSimple(id == 1); });
    sync();
}

SimpleMode::~SimpleMode() = default;

bool SimpleMode::rememberedSimple() { return appSettings().value(QString::fromLatin1(kModeKey)).toString() == QLatin1String("simple"); }

void SimpleMode::applyRemembered() {
    if (rememberedSimple()) setSimple(true);
}

bool SimpleMode::asked() { return appSettings().value(QString::fromLatin1(kAskedKey), false).toBool(); }

void SimpleMode::askIn(StartWindow* w) {
    if (!w || asked() || !w->startChoice()) return;
    appSettings().setValue(QString::fromLatin1(kAskedKey), true);  // (asked once, answered or not)
    QWidget* place = w->startChoice();
    auto* v = qobject_cast<QVBoxLayout*>(place->layout());
    if (!v) return;
    auto* question = new QLabel(tr("How would you like to start? You can switch at any time at the top right."), place);
    question->setObjectName(QStringLiteral("startQuestion"));
    question->setWordWrap(true);
    v->addWidget(question);
    auto* row = new QHBoxLayout;
    auto* simple = new QPushButton(tr("Just want to make a video?"), place);
    simple->setObjectName(QStringLiteral("startSimple"));
    simple->setToolTip(tr("Simple: your media, a player, the story row and ideas"));
    auto* full = new QPushButton(tr("I know editing"), place);
    full->setObjectName(QStringLiteral("startFull"));
    full->setToolTip(tr("Full: every panel and command"));
    row->addWidget(simple);
    row->addWidget(full);
    row->addStretch(1);
    v->addLayout(row);
    QPointer<QWidget> p = place;
    auto answer = [this, p](bool on) {
        setSimple(on);
        if (p) p->hide();
    };
    connect(simple, &QPushButton::clicked, this, [answer] { answer(true); });
    connect(full, &QPushButton::clicked, this, [answer] { answer(false); });
    place->show();
}

QByteArray SimpleMode::fullState() const { return simple_ ? fullState_ : window_->saveState(1); }

bool SimpleMode::previewing() const { return view_ && view_->ideas()->previewing(); }

void SimpleMode::sync() {
    {
        QSignalBlocker b(action_);
        action_->setChecked(simple_);
    }
    if (QAbstractButton* b = buttons_->button(simple_ ? 1 : 0)) {
        QSignalBlocker block(buttons_);
        b->setChecked(true);
    }
}

void SimpleMode::setSimple(bool on) {
    appSettings().setValue(QString::fromLatin1(kModeKey), on ? QStringLiteral("simple") : QStringLiteral("full"));
    if (on == simple_) {
        sync();
        return;
    }
    if (on) enter();
    else leave();
    simple_ = on;
    sync();
    access::announce(window_, on ? tr("Simple mode") : tr("Full mode"));
    emit modeChanged(on);
}

void SimpleMode::build() {
    view_ = new SimpleView(state_, program_, restoreProgram_, command(window_, "Playback/Full Screen Program"), window_);
    view_->hide();
    if (auto* button = view_->findChild<SimpleExportButton*>()) button->before = [this] { return !beforeExport || beforeExport(); };
    // Simple's three menus, made of the window's own commands (and Simple's Add).
    auto menu = [this](const QString& title, const char* name) {
        auto* m = new QMenu(title, window_->menuBar());
        m->setObjectName(QString::fromLatin1(name));
        return m;
    };
    auto put = [this](QMenu* m, const char* id) {
        if (QAction* a = command(window_, id)) m->addAction(a);
    };
    file_ = menu(tr("&File"), "simpleFileMenu");
    put(file_, "File/New Project");
    put(file_, "File/Open Project");
    for (QMenu* m : window_->findChildren<QMenu*>())
        if (m->property("sourceTitle").toString() == QLatin1String("Open &Recent")) {
            file_->addMenu(m);
            break;
        }
    put(file_, "File/Save");
    put(file_, "File/Save As");
    file_->addSeparator();
    file_->addAction(view_->addMediaAction());
    file_->addMenu(view_->starterMenu());
    file_->addSeparator();
    file_->addAction(action_);
    file_->addSeparator();
    put(file_, "File/Quit");
    edit_ = menu(tr("&Edit"), "simpleEditMenu");
    put(edit_, "Edit/Undo");
    put(edit_, "Edit/Redo");
    edit_->addSeparator();
    edit_->addAction(view_->forgetPreferencesAction());
    help_ = menu(tr("&Help"), "simpleHelpMenu");
    help_->addAction(tr("&Getting Started"), window_, [w = window_] { showGettingStarted(w); })->setObjectName("simpleGettingStarted");
    put(help_, "Help/Start Window");
    help_->addSeparator();
    put(help_, "Help/Licences");
    put(help_, "Help/About Montage");
    // The project's media looked through in the background while Simple is shown; new results may make ideas.
    analysis_ = new SimpleAnalysis(state_, window_);
    connect(analysis_, &SimpleAnalysis::analysedBatch, view_, [this] { view_->ideas()->refresh(true); });  // (once for a look's results)
    connect(analysis_, &SimpleAnalysis::modelsChecked, view_, &SimpleView::refreshModelsOffer);
    // A cut too complex for the story row: "Open in Full mode".
    connect(view_->storyRow(), &StoryRow::openInFullMode, this, [this] { setSimple(false); });
}

void SimpleMode::enter() {
    if (!view_) build();
    // The panels as they are (to put back exactly), then out of the way. Besides the layout, the window's widgets'
    // stacking order and the tab shown in each group of panels: hiding the tab shown makes Qt (6.12) raise another,
    // and raising a panel both moves it to the top of the stack and makes it its group's tab, which restoreState
    // does not undo.
    fullState_ = window_->saveState(1);
    stack_.clear();
    for (QObject* o : window_->children())
        if (auto* w = qobject_cast<QWidget*>(o); w && !w->isWindow()) stack_.emplace_back(w);
    tabsShown_.clear();
    for (QTabBar* bar : window_->findChildren<QTabBar*>(QString(), Qt::FindDirectChildrenOnly))
        if (bar->isVisible() && bar->currentIndex() >= 0)
            tabsShown_.push_back({tabPanel(window_, bar, bar->currentIndex()), bar->tabText(bar->currentIndex())});
    for (QDockWidget* d : window_->findChildren<QDockWidget*>())
        if (!d->isHidden()) d->hide();
    for (QToolBar* t : window_->findChildren<QToolBar*>())
        if (!t->isHidden()) t->hide();
    statusBarShown_ = !window_->statusBar()->isHidden();
    window_->statusBar()->hide();
    // The Full view kept in the window, hidden; the Simple view in its place.
    if (QWidget* full = window_->takeCentralWidget()) {
        full_ = full;
        full->setParent(window_);
        full->hide();
    }
    window_->setCentralWidget(view_);
    view_->show();
    // File, Edit and Help: Simple's own three menus in place of the window's.
    menusShown_.clear();
    for (QAction* a : window_->menuBar()->actions()) {
        menusShown_.emplace_back(a, a->isVisible());
        a->setVisible(false);
    }
    for (QMenu* m : {file_, edit_, help_}) window_->menuBar()->addMenu(m);
    // The basic shortcuts only: every other command's keys put away until Full mode.
    keys_.clear();
    shortcuts_.clear();
    std::set<QAction*> all;
    for (QAction* a : window_->findChildren<QAction*>()) all.insert(a);
    for (QAction* a : window_->actions()) all.insert(a);
    auto ours = [this](QObject* o) {
        for (; o; o = o->parent())
            if (o == view_) return true;
        return false;
    };
    for (QAction* a : all) {
        if (a->shortcuts().isEmpty() || a->property(kOwn).toBool() || ours(a) || basicCommands().contains(keymap::idOf(a))) continue;
        keys_.emplace_back(a, a->shortcuts());
        a->setShortcuts({});
    }
    // (the window's own shortcuts lose their keys rather than being turned off: some are turned on and off as the
    // focus moves)
    for (QShortcut* s : window_->findChildren<QShortcut*>()) {
        if (ours(s) || s->keys().isEmpty()) continue;
        shortcuts_.emplace_back(s, s->keys());
        s->setKeys({});
    }
    program_->requestFrame();
    analysis_->setActive(analyseMedia);
    view_->refreshModelsOffer();
    view_->mediaTiles()->setFocus();
}

void SimpleMode::leave() {
    view_->ideas()->stopPreview();
    analysis_->setActive(false);
    // Keys, menus, the Full view and the panels, each put back as it was.
    for (auto& [a, keys] : keys_)
        if (a) a->setShortcuts(keys);
    keys_.clear();
    for (auto& [s, keys] : shortcuts_)
        if (s) s->setKeys(keys);
    shortcuts_.clear();
    for (QMenu* m : {file_, edit_, help_}) window_->menuBar()->removeAction(m->menuAction());
    for (auto& [a, shown] : menusShown_)
        if (a) a->setVisible(shown);
    menusShown_.clear();
    if (QWidget* simple = window_->takeCentralWidget()) {
        simple->setParent(window_);
        simple->hide();
    }
    if (full_) {
        window_->setCentralWidget(full_);
        full_->show();
    }
    window_->statusBar()->setVisible(statusBarShown_);
    window_->restoreState(fullState_, 1);
    fullState_.clear();
    // Each group's tab as it was (by its panel; by its title only where Qt names no panel), then the stack as it was:
    // lowering each widget in turn from the top puts them back in their order, and a panel lowered never becomes its
    // group's tab.
    for (QTabBar* bar : window_->findChildren<QTabBar*>(QString(), Qt::FindDirectChildrenOnly))
        for (int i = 0; i < bar->count(); ++i) {
            QDockWidget* panel = tabPanel(window_, bar, i);
            const bool shown = std::any_of(tabsShown_.begin(), tabsShown_.end(), [&](const auto& t) {
                return t.first && panel ? t.first == panel : t.second == bar->tabText(i);
            });
            if (shown && bar->currentIndex() != i) bar->setCurrentIndex(i);
        }
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        if (QWidget* w = *it; w && w->parentWidget() == window_ && !w->isWindow()) w->lower();
    stack_.clear();
    tabsShown_.clear();
}

}  // namespace montage
