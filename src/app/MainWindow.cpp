#include "MainWindow.h"

#include "Accessibility.h"
#include "AfterPaint.h"
#include "Language.h"
#include "MonitorCalibrationDialog.h"
#include "PatchGenerator.h"
#include "SimpleMode.h"
#include "LiveBridge.h"
#include "LiveLink.h"
#include "WorkThreads.h"
#include "render/Fdl.h"
#include "render/ProRes.h"
#include "render/FilmLists.h"
#include "render/PaperworkOutput.h"
#include "render/ImageSubtitles.h"
#include "render/DcpSecurity.h"
#include "render/DcpFacilities.h"
#include "render/OGraf.h"
#include "render/Ofx.h"
#include "AnalysisTasks.h"
#include "AssistantPanel.h"
#include "ScriptConsole.h"
#include "ScriptPanelWidget.h"
#include "automation/ScriptHost.h"
#include "CleanFeed.h"
#include "Settings.h"

#include "CommandFinder.h"
#include "CompareDialog.h"
#include "MergeDialog.h"

#include "Keymap.h"
#include "LoudnessReadout.h"
#include "AudioAnalysisWidget.h"
#include "Voiceover.h"

#include <QStandardItemModel>
#include <QJsonDocument>
#include <QJsonObject>
#include <QAction>
#include <QCheckBox>
#include <QClipboard>
#include <QGuiApplication>
#include <QActionGroup>
#include <QApplication>
#include <QAbstractSpinBox>
#include <QCloseEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QComboBox>
#include <QRadioButton>
#include <QEventLoop>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFile>
#include <QDesktopServices>
#include <QFileDialog>
#include <QRegularExpression>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QFutureWatcher>
#include <QMenuBar>
#include <QPointer>
#include <QProgressDialog>
#include <QPromise>
#include <QPageSize>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QUuid>
#include <QTextDocument>
#include <QPdfWriter>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QKeySequenceEdit>
#include <QPushButton>
#include <QtConcurrent>
#include <QMessageBox>
#include <QScreen>
#include <QDir>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QSaveFile>
#include <QSettings>
#include <QShortcut>
#include <QStatusBar>
#include <QTableWidget>
#include <QSet>
#include <QTreeView>
#include <QTreeWidget>
#include <QChildEvent>
#include <QTabBar>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

extern "C" {
#include <libavcodec/avcodec.h>
}
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <utility>
#include <tuple>

#include "AudioMeterWidget.h"
#include "audio/PluginEffect.h"
#include "audio/SpectralRepair.h"
#include "audio/SpeechCleanup.h"
#include "audio/TapeRepair.h"
#include "core/Surround.h"
#include "BuildInfo.h"
#include "HelpManual.h"
#include "core/Folders.h"
#include "core/ColorGroups.h"
#include "core/GradeVersions.h"
#include "core/GradeGraph.h"
#include "core/AudioChannels.h"
#include "core/CrashReport.h"
#include "core/StartupTimes.h"
#include "render/ClipPlacement.h"
#include "core/Chapters.h"
#include "core/Ale.h"
#include "core/Cdl.h"
#include "core/ChapterSuggest.h"
#include "core/MarkerList.h"
#include "core/ReviewPage.h"
#include "render/AudioReactive.h"
#include "render/VfxPull.h"
#include "render/VfxShots.h"
#include "render/Jpeg2000.h"
#include "media/Exr.h"
#include "media/Jxl.h"
#include "render/Amf.h"
#include "render/LutExport.h"
#include "render/Crosstalk.h"
#include "render/GrainMatch.h"
#include "render/Av1GrainExport.h"
#include "render/LutToGrade.h"
#include "media/LtcTimecode.h"
#include "media/TextReader.h"
#include "media/Decoder.h"
#include "media/YcbcrExact.h"
#include "media/HwAccel.h"
#include "media/MediaPool.h"
#include "media/Faces.h"
#include "render/AutoMix.h"
#include "EditorState.h"
#include "EffectsBrowser.h"
#include "ExportDialog.h"
#include "ExportPath.h"
#include "InspectorWidget.h"
#include "AutoDuckDialog.h"
#include "AutoMixDialog.h"
#include "TrackGroupsDialog.h"
#include "core/TrackGroups.h"
#include "ScriptCutDialog.h"
#include "QualityCheckDialog.h"
#include "SoundSamplesDialog.h"
#include "ConformCheckDialog.h"
#include "OffloadDialog.h"
#include "PreferencesDialog.h"
#include "core/Preferences.h"
#include "CaptureDialog.h"
#include "TetherDialog.h"
#include "Multiviewer.h"
#include "media/Capture.h"
#include "DeckControl.h"
#include "ProductionPanel.h"
#include "core/AafImport.h"
#include "core/DawProject.h"
#include "core/AvidBinImport.h"
#include "core/Production.h"
#include "core/ProjectLock.h"
#include "core/ProjectIO.h"
#include "ProjectHistoryDialog.h"
#include "ProjectWriter.h"
#include "ProjectManagerDialog.h"
#include "ProposalBar.h"
#include "LinkMediaDialog.h"
#include "EffectPresetStore.h"
#include "media/Inference.h"
#include "media/Proxy.h"
#include "media/Relink.h"
#include "KeyframePanel.h"
#include "CompositeNodePanel.h"
#include "SceneViewPanel.h"
#include "GradeNodePanel.h"
#include "GradePanel.h"
#include "GalleryPanel.h"
#include "TrimPanel.h"
#include "render/AutoTrims.h"
#include "render/TrimPasses.h"
#include "ClipStripPanel.h"
#include "DialogFit.h"
#include "FittedScroll.h"
#include "MediaBinModel.h"
#include "MediaBinWidget.h"
#include "MetersPanel.h"
#include "DialogJobs.h"
#include "EncodeFoldersDialog.h"
#include "DialogTasks.h"
#include "RenderQueue.h"
#include "RenderQueuePanel.h"
#include "render/BackgroundJobs.h"
#include "MixerPanel.h"
#include "ControlSurface.h"
#include "MidiLearn.h"
#include "OscControl.h"
#include "SpeedEditorControl.h"
#include "TangentControl.h"
#include "control/Midi.h"
#include "MulticamPanel.h"
#include "AdrPanel.h"
#include "SamplerPanel.h"
#include "MonitoringPanel.h"
#include "CueSheetPanel.h"
#include "LinedScriptPanel.h"
#include "AudioDescriptionDialog.h"
#include "FootageNotesDialog.h"
#include "VfxShotsDialog.h"
#include "render/FootageWords.h"
#include "media/LanguageModel.h"
#include "media/ModelRest.h"
#include "CaptionsPanel.h"
#include "MaskOverlay.h"
#include "OfxOverlay.h"
#include "PaintOverlay.h"
#include "TransformOverlay.h"
#include "ReviewOverlay.h"
#include "ChartMatchDialog.h"
#include "LensCalibrationDialog.h"
#include "LensCorrectionDialog.h"
#include "LicencesDialog.h"
#include "SelfTestDialog.h"
#include "ReferenceOutputPanel.h"
#include "RemoteGradePanel.h"
#include "RemoteReviewPanel.h"
#include "SequenceIndexPanel.h"
#include "StackedTimelineWidget.h"
#include "PanFollowDialog.h"
#include "RedactFacesDialog.h"
#include "LearnEffectDialog.h"
#include "SpectralRepairDialog.h"
#include "ShotSearchPanel.h"
#include "SoundLibraryPanel.h"
#include "ModelPacks.h"
#include "WorkProgress.h"
#include "media/Breaths.h"
#include "media/VisualSearch.h"
#include "PeoplePanel.h"
#include "SpeechDialog.h"
#include "VoiceConvert.h"
#include "StemsDialog.h"
#include "GraphicsDialogs.h"
#include "TranscriptPanel.h"
#include "HdrSurface.h"
#include "MonitorPanel.h"
#include "PlaybackController.h"
#include "PluginFailureBar.h"
#include "PluginManagerDialog.h"
#include "ScopeGrading.h"
#include "ScopesWidget.h"
#include "SpellUi.h"
#include "SequenceSettingsDialog.h"
#include "Theme.h"
#include "core/Checkerboard.h"
#include "core/Effects.h"
#include "core/Interchange.h"
#include "media/Analysis.h"
#include "media/AudioSync.h"
#include "media/Loudness.h"
#include "media/MediaPool.h"
#include "render/AafExport.h"
#include "render/AvidMedia.h"
#include "render/ClipAnalysis.h"
#include "render/RenderCache.h"
#include "render/RenderFarm.h"
#include "render/Compositor.h"
#include "render/GpuCompositor.h"
#include "render/AutoBroll.h"
#include "render/Highlights.h"
#include "render/Shorts.h"
#include "render/Letterbox.h"
#include "render/LightLevel.h"
#include "render/Hdr10Plus.h"
#include "render/AdaptiveHdr.h"
#include "render/Versions.h"
#include "render/ShotGroups.h"
#include "media/MicBleed.h"
#include "media/Sofa.h"
#include "render/MusicEdit.h"
#include "render/VoiceMatch.h"
#include "render/EncodeCompare.h"
#include "render/Exporter.h"
#include "media/FieldRecorder.h"
#include "render/StreamingPackage.h"
#include "render/Processing.h"
#include "render/FrameRepair.h"

namespace montage {

namespace {
// File › Tethered Capture's dialog, made the first time it is wanted.
TetherDialog* tetherDialogOf(QWidget* window, EditorState* state) {
    auto* d = window->findChild<TetherDialog*>(QStringLiteral("tetherDialog"), Qt::FindDirectChildrenOnly);
    return d ? d : new TetherDialog(state, window);
}
// Whether a menu or dialog of the window may change a setting that it applies at once: not one that a facility's file
// locks or the environment overrides (said in the status bar). What is in effect then is the setting's, prefs::get.
bool mayChange(QMainWindow* window, const QString& key) {
    const QString why = prefs::fixedBy(key);
    if (why.isEmpty()) return true;
    const prefs::Setting* s = prefs::find(key);
    window->statusBar()->showMessage(QCoreApplication::translate("montage::MainWindow", "%1 is not changed: %2")
                                         .arg(s ? QCoreApplication::translate("montage::Preferences", s->label) : key, why),
                                     8000);
    return false;
}
// The key OSC senders on other computers send first (OscControl::setKey): made the first time, then remembered.
QString oscKey() {
    QString key = appSettings().value(QStringLiteral("osc/key")).toString();
    if (key.isEmpty()) appSettings().setValue(QStringLiteral("osc/key"), key = OscControl::makeKey());
    return key;
}
}  // namespace

namespace {
// `make`, timed as a part of the start (core/StartupTimes.h).
template <typename Make>
auto timed(const char* name, Make make) {
    startup::Part part(name);
    return make();
}
}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    access::install();
    dialogfit::install();
    state_ = new EditorState(this);
    state_->askBeforeExport = [this] { return goOnWithNewer(); };  // (ExportPath.h)
    state_->waitForWriter = [this](ProjectWriter& writer) { return waitForWriter(writer); };
    liveLink_ = new LiveLink(state_, this);
    program_ = new PlaybackController(this);
    program_->setObjectName(QStringLiteral("programPlayback"));
    source_ = new PlaybackController(this);
    source_->setObjectName(QStringLiteral("sourcePlayback"));
    setDockNestingEnabled(true);
    setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowTabbedDocks | QMainWindow::AllowNestedDocks);
    sizeToScreen();  // (first: the default layout is in shares of the window)
    timed("Panels", [this] { buildPanels(); });
    timed("Commands", [this] { buildActions(); });
    timed("Menus", [this] { buildMenus(); });
    readyForExports(this, [this] { startGraphicsNow(); });
    timed("Simple mode", [this] { simple_ = new SimpleMode(this, state_, program_, [this] { syncProgram(); }); });
    applyHdrViewer();
    timed("Keyboard shortcuts", [this] { keymap::load(this); });

    // How plug-ins run in host processes of their own (Tools › Audio Plugins › Hosting…).
    PluginManagerDialog::applySavedHosting();

    // Crash safety: find sessions that did not exit cleanly before starting ours.
    recovery_ = new RecoveryManager(state_, QString(), this);
    const auto crashed = recovery_->crashedSessions();
    timed("Recovery session", [this] { recovery_->beginSession(); });
    // Safe mode (core/CrashReport.h: --safe-mode, Shift held, two crashes in a row): no plug-ins this session.
    const crash::SafeStart safe = crash::safeStart();
    if (safe.on) plugins::Registry::instance().setEnabled(false);
    if (!crashed.empty() && !qEnvironmentVariableIsSet("MONTAGE_NO_RECOVERY_PROMPT")) {
        // Ask after the window is up; the plugin scan waits for the safe-mode answer.
        QTimer::singleShot(0, this, [this, crashed] { offerRecovery(crashed); });
    } else if (!safe.on) {
        scanPluginsInBackground();
    }
    // A crash report kept since the last start: offered to show or copy (nothing is sent anywhere).
    if (const QStringList reports = crash::unofferedReports(); !reports.isEmpty())
        QTimer::singleShot(0, this, [this, reports] { offerCrashReports(reports); });
    if (safe.on) {
        const QString why = safe.why == crash::SafeReason::Asked       ? tr("asked for as Montage started")
                            : safe.why == crash::SafeReason::ShiftHeld ? tr("Shift was held as Montage started")
                                                                       : tr("Montage closed unexpectedly twice in a row");
        auto* label = new QLabel(tr("Safe Mode"), this);
        label->setObjectName(QStringLiteral("safeModeLabel"));
        label->setToolTip(tr("Safe mode (%1): plug-ins, GPU rendering, the saved window layout and control surfaces are off until "
                             "Montage starts again")
                              .arg(why));
        statusBar()->addPermanentWidget(label);
        QTimer::singleShot(0, this, [this, label] { statusBar()->showMessage(label->toolTip(), 15000); });
    }

    // Scripts' panels open when Montage last closed, opened again once the window is up.
    QTimer::singleShot(0, this, [this] { restoreScriptPanels(); });

    // The agent link comes back on if it was on when Montage last closed.
    connect(liveLink_, &LiveLink::applied, this, [this](const QString& label) { statusBar()->showMessage(label, 5000); });
    if (prefs::toggle(QStringLiteral("agentLink/enabled"))) setAgentLink(true);

    syncTimer_.setSingleShot(true);
    syncTimer_.setInterval(0);
    connect(&syncTimer_, &QTimer::timeout, this, &MainWindow::syncProgram);
    connect(state_, &EditorState::projectChanged, &syncTimer_, qOverload<>(&QTimer::start));
    connect(state_, &EditorState::sequenceSwitched, this, [this] {
        syncProgram();
        program_->seek(state_->playhead());
        updateTitle();
    });
    connect(state_, &EditorState::playheadChanged, this, [this](FrameTime t) {
        if (t != program_->position()) program_->seek(t);
    });
    // The intelligibility lane and readout follow the playhead, the active sequence and its edits.
    connect(state_, &EditorState::playheadChanged, this, [this] { showIntelligibility(); });
    connect(state_, &EditorState::sequenceSwitched, this, [this] {
        showIntelligibility();
        showLoudnessLane();
        showQualityLane();
    });
    connect(state_, &EditorState::projectChanged, this, [this] {
        if (const Sequence* s = state_->sequence(); s && intelligibility_.count(s->id)) showIntelligibility();
        if (!loudnessRuns_.empty()) showLoudnessLane();
        if (!qualityRuns_.empty()) showQualityLane();
    });
    connect(program_, &PlaybackController::positionChanged, this, [this](FrameTime t) {
        if ((proposals_ && proposals_->previewing()) || simple_->previewing()) return;  // (a proposed cut playing: the editor's playhead stays)
        state_->setPlayhead(t);
        if (program_->isPlaying()) {
            timeline_->followPlayhead(t);
            if (mixer_) mixer_->playbackPosition(t);
        }
    });
    // Fader automation is written while the program plays.
    connect(program_, &PlaybackController::playingChanged, this, [this](bool playing) {
        if (!mixer_) return;
        if (playing) mixer_->playbackStarted(program_->position());
        else mixer_->playbackStopped(program_->position());
    });
    connect(state_, &EditorState::sourceChanged, this, &MainWindow::rebuildSourceProject);
    connect(state_, &EditorState::historyChanged, this, &MainWindow::updateActions);
    connect(state_, &EditorState::selectionChanged, this, &MainWindow::updateActions);
    // Clicking another clip ends Trim mode (its edit points remembered for Reselect Last Edit Points).
    connect(state_, &EditorState::selectionChanged, this, [this] {
        if (!trimEdit_ || trimShuttle_ || !state_->sequence()) return;
        // (the clips either side of the edit, and those linked to them, are not another clip)
        std::vector<Id> own = trimSelection_;
        for (Id id : edit::expandLinks(*state_->sequence(), {trimEdit_->outgoing, trimEdit_->incoming})) own.push_back(id);
        for (Id id : state_->selectedClips())
            if (std::find(own.begin(), own.end(), id) == own.end()) {
                endTrimMode();
                return;
            }
    });
    connect(state_, &EditorState::fileStateChanged, this, &MainWindow::updateTitle);
    connect(state_, &EditorState::fileStateChanged, this, [this] {
        if (state_->filePath().isEmpty()) notedFile_.clear();
    });
    connect(state_, &EditorState::projectSaved, this, &MainWindow::noteProjectFile);
    connect(state_, &EditorState::statusMessage, this, [this](const QString& text, int ms) {
        statusBar()->showMessage(text, ms);
        access::announce(this, text);
    });
    // Each edit said as it happens, with the clip it left selected.
    connect(state_, &EditorState::edited, this, [this](const QString& what) {
        QString text = what;
        if (const Sequence* s = state_->sequence(); s && state_->focusClip())
            if (const QString clip = access::clipDescription(*s, state_->focusClip()); !clip.isEmpty())
                text += QStringLiteral(". ") + clip;
        access::announce(this, text);
    });
    connect(state_, &EditorState::mediaReady, this, [this] { program_->requestFrame(); });
    connect(program_, &PlaybackController::scopeFrameRendered, scopes_, &ScopesWidget::setSignal);
    connect(scopes_, &ScopesWidget::readWorkingChanged, program_, &PlaybackController::setScopesReadWorking);
    connect(program_, &PlaybackController::audioLevels, this, [this](float l, float r, const QVector<float>& tracks) {
        meter_->setLevels(l, r);
        mixer_->setLevels(l, r, tracks);
    });
    connect(source_, &PlaybackController::audioLevels, this, [this](float l, float r, const QVector<float>&) { meter_->setLevels(l, r); });
    // Route J/K/L, I/O and friends to the monitor the user last touched.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
        for (QWidget* w = now; w; w = w->parentWidget()) {
            if (w == sourcePanel_) {
                active_ = Monitor::Source;
                return;
            }
            if (w == programPanel_ || w == timeline_) {
                active_ = Monitor::Program;
                return;
            }
        }
    });
    connect(sourcePanel_, &MonitorPanel::activated, this, [this] { active_ = Monitor::Source; });
    connect(programPanel_, &MonitorPanel::activated, this, [this] { active_ = Monitor::Program; });

    // The selection's length: how long the selected clips run, first start to last end.
    selectionInfo_ = new QLabel(this);
    selectionInfo_->setObjectName(QStringLiteral("selectionInfo"));
    selectionInfo_->setStyleSheet(QString("color: %1; padding-right: 8px;").arg(theme::kText.name()));
    statusBar()->addPermanentWidget(selectionInfo_);
    auto showSelection = [this] { selectionInfo_->setText(selectionSummary()); };
    connect(state_, &EditorState::selectionChanged, this, showSelection);
    connect(state_, &EditorState::projectChanged, this, showSelection);
    statusInfo_ = new QLabel(this);
    statusInfo_->setStyleSheet(QString("color: %1; padding-right: 8px;").arg(theme::kTextDim.name()));
    statusBar()->addPermanentWidget(statusInfo_);
    auto* cacheTimer = new QTimer(this);
    connect(cacheTimer, &QTimer::timeout, this, [this] {
        const Sequence* s = state_->sequence();
        const CleanupProgress cleaning = cleanupProgress();  // (a long recording's sound cleanup, as tape repair, in the background)
        statusInfo_->setText(tr("%1 · %2×%3 · %4 fps · cache %5 MB")
                                 .arg(QString::fromStdString(s ? s->name : ""))
                                 .arg(s ? s->width : 0)
                                 .arg(s ? s->height : 0)
                                 .arg(s ? s->fpsValue() : 0, 0, 'f', 3)
                                 .arg(MediaPool::instance().frameCacheBytes() / (1024 * 1024)) +
                             (cleaning.running > 0 ? tr(" · cleaning up sound %1 %").arg(int(std::lround(std::max(0.0, cleaning.fraction) * 100)))
                                                   : QString()));
    });
    cacheTimer->start(1000);
    // On-device models nothing has used for some minutes give their memory back (freed on a thread of their own).
    auto* modelTimer = new QTimer(this);
    connect(modelTimer, &QTimer::timeout, this, [] {
        auto taken = std::make_shared<std::vector<std::shared_ptr<void>>>(takeUnusedModels(kModelKept));
        if (!taken->empty()) longWork()->start([taken] { freeModels(std::move(*taken)); });
    });
    modelTimer->start(30'000);

    if (!crash::safeStart().on) timed("Saved layout", [this] { restoreLayout(); });  // (safe mode: the default layout, the saved one kept for next time)
    timed("Monitors", [this] {
        syncProgram();
        rebuildSourceProject();
    });
    updateTitle();
    updateActions();
    timeline_->zoomToFit();
    statusBar()->showMessage(tr("Welcome to Montage — import media with Ctrl+I or drag files onto the Media bin"), 8000);
    simple_->applyRemembered();  // (Simple mode, when this user left Montage in it)
}

MainWindow::~MainWindow() {
    readyForExports(this, {});
    stopPreparingGpu();
}

// ---------------------------------------------------------------------------
// Layout

void MainWindow::buildPanels() {
    timeline_ = timed("TimelineWidget", [this] { return new TimelineWidget(state_, this); });
    {
        auto* centre = new QWidget(this);
        auto* v = new QVBoxLayout(centre);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(0);
        sequenceTabs_ = new QTabBar(centre);
        sequenceTabs_->setObjectName(QStringLiteral("sequenceTabs"));
        sequenceTabs_->setTabsClosable(true);
        sequenceTabs_->setMovable(true);
        sequenceTabs_->setExpanding(false);
        sequenceTabs_->setDocumentMode(true);
        sequenceTabs_->setToolTip(tr("Open sequences: click to switch, drag to reorder, close to put away (double-click a sequence in the bin to open it)"));
        // A plug-in that failed in its host, named, with Restart and Disable (it never stops playback).
        auto* pluginFailures = new PluginFailureBar(centre);
        connect(pluginFailures, &PluginFailureBar::pluginsChanged, this, [this] { effects_->reload(); });
        v->addWidget(pluginFailures);
        // A proposed edit waiting (from a script or an assistant): hidden until one is offered.
        v->addWidget(makeProposalBar(centre));
        v->addWidget(sequenceTabs_);
        v->addWidget(timeline_, 1);
        setCentralWidget(centre);
        // Time runs left to right in every language: in Arabic or Hebrew the panels mirror, but not the timeline.
        centre->setLayoutDirection(Qt::LeftToRight);
        connect(sequenceTabs_, &QTabBar::currentChanged, this, [this](int i) {
            if (i >= 0 && i < int(openSequences_.size())) state_->setActiveSequence(openSequences_[size_t(i)]);
        });
        connect(sequenceTabs_, &QTabBar::tabMoved, this, [this](int from, int to) {
            if (from < 0 || to < 0 || from >= int(openSequences_.size()) || to >= int(openSequences_.size())) return;
            const Id id = openSequences_[size_t(from)];
            openSequences_.erase(openSequences_.begin() + from);
            openSequences_.insert(openSequences_.begin() + to, id);
        });
        connect(sequenceTabs_, &QTabBar::tabCloseRequested, this, [this](int i) {
            // The last open sequence stays: the timeline always shows one.
            if (openSequences_.size() <= 1 || i < 0 || i >= int(openSequences_.size())) return;
            const Id closing = openSequences_[size_t(i)];
            openSequences_.erase(openSequences_.begin() + i);
            if (state_->project().activeSequence == closing)
                state_->setActiveSequence(openSequences_[size_t(std::min<int>(i, int(openSequences_.size()) - 1))]);
            syncSequenceTabs();
        });
        for (auto sig : {&EditorState::projectChanged, &EditorState::sequenceSwitched}) connect(state_, sig, this, &MainWindow::syncSequenceTabs);
    }
    connect(timeline_, &TimelineWidget::clipActivated, this, [this](Id clip) {
        const Sequence* s = state_->sequence();
        const Clip* c = s ? edit::clipById(*s, clip) : nullptr;
        if (!c) return;
        if (const MediaItem* m = state_->project().findMedia(c->mediaId)) {
            if (m->kind == MediaKind::Sequence) state_->setActiveSequence(m->sequenceId);
            else openInSource(m->id);
        }
    });

    // Each panel is made inside the dock (and for one that scrolls, the scroll area) that will hold it: moved there once
    // made, every one of its controls would have its style worked out again, a good part of the program's start.
    auto dockFor = [this] { return new QDockWidget(this); };
    auto rowsFor = [dockFor] { return (new FittedScroll(nullptr, dockFor()))->viewport(); };
    auto makeDock = [this](const QString& title, const QString& name, QWidget* w) {
        auto* d = qobject_cast<QDockWidget*>(w->parentWidget());
        if (!d) d = new QDockWidget(this);
        d->setWindowTitle(title);
        d->setObjectName(name);
        d->setWidget(w);
        d->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable | QDockWidget::DockWidgetClosable);
        docks_.push_back(d);
        return d;
    };
    // A panel of many rows: docked short it scrolls, rather than hold the window (and the panels tabbed with it) tall.
    auto makeTallDock = [this, makeDock](const QString& title, const QString& name, QWidget* w) {
        auto* scroll = w->parentWidget() ? dynamic_cast<FittedScroll*>(w->parentWidget()->parentWidget()) : nullptr;
        if (!scroll) scroll = new FittedScroll(nullptr, this);
        scroll->setWidget(w);
        scroll->setFocusPolicy(Qt::NoFocus);  // (its controls take the keyboard, and it follows them)
        return makeDock(title, name, scroll);
    };
    sourcePanel_ = timed("MonitorPanel", [this, dockFor] { return new MonitorPanel(MonitorPanel::Mode::Source, state_, source_, dockFor()); });
    // A feed watched live, or no longer, or its recording so far shown: the recording's length as it is now, and the
    // multiviewer's tallies.
    connect(sourcePanel_, &MonitorPanel::liveChanged, this, [this] {
        rebuildSourceProject();
        if (multiviewer_) multiviewer_->sourceShowing(sourcePanel_->liveShowing() ? sourcePanel_->liveFeed() : nullptr);
    });
    programPanel_ = timed("MonitorPanel", [this, dockFor] { return new MonitorPanel(MonitorPanel::Mode::Program, state_, program_, dockFor()); });
    // The transform box first: mask and Corner Pin handles, installed after it, get the pointer before it.
    new TransformOverlay(state_, programPanel_->viewer());
    new MaskOverlay(state_, programPanel_->viewer());
    new OfxOverlay(state_, programPanel_->viewer());  // plugins' own controls (they take a press only on a handle)
    reviewOverlay_ = timed("ReviewOverlay", [this] { return new ReviewOverlay(state_, programPanel_->viewer()); });
    reviewOverlay_->setShown(appSettings().value("playback/reviewDrawings", true).toBool());
    new PaintOverlay(state_, programPanel_->viewer());  // last, so an armed brush gets the pointer first
    connect(programPanel_, &MonitorPanel::exportFrameRequested, this, &MainWindow::exportFrame);
    connect(timeline_, &TimelineWidget::trimViewChanged, this,
            [this](FrameTime left, FrameTime right, const QString& leftLabel, const QString& rightLabel) {
                if (trimView_ && !trimView_->isChecked()) return;
                // The program's copy of the project is brought up to date a moment later; the two-up needs this update.
                if (const Sequence* s = state_->sequence()) program_->setProject(state_->project(), s->id);
                programPanel_->showTrimView(left, right, leftLabel, rightLabel);
            });
    connect(timeline_, &TimelineWidget::trimViewEnded, programPanel_, &MonitorPanel::endTrimView);
    connect(timeline_, &TimelineWidget::trackGroupsRequested, this, &MainWindow::trackGroupsDialog);
    bin_ = timed("MediaBinWidget", [this, dockFor] { return new MediaBinWidget(state_, dockFor()); });
    connect(bin_, &MediaBinWidget::openInSource, this, &MainWindow::openInSource);
    connect(bin_, &MediaBinWidget::newTitleRequested, this, &MainWindow::addTitle);
    connect(bin_, &MediaBinWidget::newSequenceRequested, this, &MainWindow::newSequence);
    connect(bin_, &MediaBinWidget::findSimilarRequested, this, [this](Id media) {
        const MediaItem* m = state_->project().findMedia(media);
        if (!m) return;
        shotsDock_->show();
        shotsDock_->raise();
        shots_->searchSimilar(media, m->duration / 2);
    });
    connect(bin_, &MediaBinWidget::linkMediaRequested, this, [this] { showLinkMedia(); });
    connect(state_, &EditorState::mediaFileChanged, this, [this] {  // a file changed on disk: show it as it is now
        program_->requestFrame();
        source_->requestFrame();
    });
    connect(bin_, &MediaBinWidget::createMulticamRequested, this, [this](const std::vector<Id>& media) {
        if (MulticamPanel::createMulticamDialog(state_, media, this)) {
            multicamDock_->show();
            multicamDock_->raise();
        }
    });
    effects_ = timed("EffectsBrowser", [dockFor] { return new EffectsBrowser(dockFor()); });
    connect(effects_, &EffectsBrowser::applyRequested, this, &MainWindow::applyFromBrowser);
    // A video effect or preset pointed at in the Effects panel is shown on the Program monitor as it would look on
    // the selected clips: drawn from a copy of the project, which itself is not touched (no undo step, nothing to
    // save). The frame is the playhead's when it is on the clip, else the clip's middle one. Not while playing, and
    // not for plug-ins (one would have to be loaded to be looked at) or effects that ask something first.
    connect(effects_, &EffectsBrowser::previewRequested, this, [this](const QString& typeQ, EffectCategory category) {
        const Sequence* s = state_->sequence();
        const std::string type = typeQ.toStdString();
        EffectPreset preset;
        const bool isPreset = typeQ.startsWith(QStringLiteral("preset:"));
        bool can = s && !program_->isPlaying();
        if (can && isPreset) can = presets::load(typeQ.mid(7), preset) && preset.video;
        else if (can) can = category == EffectCategory::VideoFilter && findEffectInfo(type) && type != "lens_correction";
        std::vector<Id> targets;
        if (can)
            for (Id id : state_->selectedClips())
                if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Video) targets.push_back(id);
        if (targets.empty()) {
            program_->setPicturePreview(nullptr);
            return;
        }
        auto copy = std::make_shared<Project>(state_->project());
        Sequence* sq = copy->findSequence(s->id);
        bool added = false;
        for (Id id : targets)
            if (Clip* c = sq ? edit::clipById(*sq, id) : nullptr) {
                if (isPreset) {
                    added = applyPreset(*copy, *c, preset) > 0 || added;
                } else if (auto e = plugins::makeEffectOfType(*copy, type, nullptr)) {
                    c->effects.push_back(*e);
                    added = true;
                }
            }
        if (!added) {
            program_->setPicturePreview(nullptr);
            return;
        }
        const Clip* first = edit::clipById(*s, targets.front());
        const bool under = s->playhead >= first->start && s->playhead < first->end();
        program_->setPicturePreview(std::move(copy), under ? FrameTime(-1) : first->start + first->duration / 2);
    });
    connect(effects_, &EffectsBrowser::previewEnded, this, [this] { program_->setPicturePreview(nullptr); });
    inspector_ = timed("InspectorWidget", [this, dockFor] { return new InspectorWidget(state_, dockFor()); });
    scopes_ = timed("ScopesWidget", [dockFor] { return new ScopesWidget(dockFor()); });
    new ScopeGrading(state_, scopes_, this);  // (dragging on the traces grades)
    // The selected clip's Crosstalk shown moving the primaries on the chromaticity scope.
    auto showCrosstalk = [this] {
        std::vector<std::pair<QPointF, QPointF>> moves;
        const Sequence* s = state_->sequence();
        const auto& sel = state_->selectedClips();
        if (s && !sel.empty()) {
            auto addMoves = [&](const Clip& c) {
                for (const Effect& e : c.effects) {
                    if (e.type != "crosstalk" || !e.enabled) continue;
                    const FrameTime lt = std::clamp<FrameTime>(state_->playhead() - c.start, 0, std::max<FrameTime>(0, c.duration - 1));
                    for (const auto& [from, to] : crosstalkPrimaries(e, lt, workingColorSpace(*s)))
                        moves.push_back({{from.x, from.y}, {to.x, to.y}});
                    break;
                }
            };
            if (sel.size() > 8) {
                std::unordered_map<Id, const Clip*> withCrosstalk;
                for (TrackRef r : allTracks(*s))
                    for (const Clip& c : trackAt(*s, r)->clips) {
                        if (!state_->isSelected(c.id)) continue;
                        for (const Effect& e : c.effects)
                            if (e.enabled && e.type == "crosstalk") {
                                withCrosstalk.emplace(c.id, &c);
                                break;
                            }
                    }
                if (!withCrosstalk.empty()) {
                    for (Id id : sel) {
                        if (const auto it = withCrosstalk.find(id); it != withCrosstalk.end()) addMoves(*it->second);
                        if (!moves.empty()) break;
                    }
                }
            } else {
                for (Id id : sel) {
                    if (const Clip* c = edit::clipById(*s, id)) addMoves(*c);
                    if (!moves.empty()) break;
                }
            }
        }
        scopes_->setPrimaryMoves(moves);
    };
    connect(state_, &EditorState::selectionChanged, scopes_, showCrosstalk);
    connect(state_, &EditorState::projectChanged, scopes_, showCrosstalk);
    connect(state_, &EditorState::playheadChanged, scopes_, showCrosstalk);  // (keyed handles)
    mixer_ = timed("MixerPanel", [this, dockFor] { return new MixerPanel(state_, dockFor()); });
    connect(mixer_, &MixerPanel::liveMix, program_, &PlaybackController::setLiveMix);  // an automation pass heard
    // The EQ display's held Solo band heard, and what plays analysed for its spectrum.
    connect(state_, &EditorState::auditionChanged, program_, &PlaybackController::setAudition);
    connect(program_, &PlaybackController::audioAnalysis, state_, &EditorState::noteHeardAnalysis);
    connect(mixer_, &MixerPanel::effectsRequested, this, [this] {
        inspectorDock_->show();
        inspectorDock_->raise();
    });
    // The monitoring section (speakers, Listen As, Dim, calibration, the cue mix), kept in the app's settings.
    MonitoringPanel::restore(program_);
    monitoring_ = timed("MonitoringPanel", [this, dockFor] { return new MonitoringPanel(state_, program_, dockFor()); });
    mixer_->setMonitor(program_);
    // A hardware control surface (Mackie Control) works the mixer and transport.
    surface_ = timed("ControlSurface", [this] { return new ControlSurface(state_, mixer_, program_, this); });
    connect(program_, &PlaybackController::audioLevels, surface_, &ControlSurface::setLevels);
    // OSC (Bitfocus Companion's Stream Deck and Loupedeck buttons, TouchOSC, lighting desks) works them too.
    osc_ = timed("OscControl", [this] { return new OscControl(state_, mixer_, program_, liveLink_, this, this); });
    // Any MIDI controller, its knobs, faders and buttons mapped by MIDI Learn.
    midiLearn_ = timed("MidiLearn", [this] { return new MidiLearn(state_, mixer_, this, this); });
    if (!crash::safeStart().on) QTimer::singleShot(0, midiLearn_, [this] { midiLearn_->restore(); });  // (safe mode: no control surfaces)
    const std::pair<const char*, std::function<void()>> transportCommands[] = {
        {"marker", [this] { addMarker(); }},
        {"save", [this] { save(); }},
        {"record",
         [this] {
             if (QAction* a = findChild<QAction*>(QStringLiteral("recordVoiceover"))) a->trigger();
         }},
        {"previousEdit",
         [this] {
             if (const Sequence* s = state_->sequence()) program_->seek(edit::prevEdit(*s, state_->playhead()));
         }},
        {"nextEdit",
         [this] {
             if (const Sequence* s = state_->sequence()) program_->seek(edit::nextEdit(*s, state_->playhead()));
         }},
        {"loop",
         [this] {
             // From what playback does (ADR's takes set it without the button), the button kept in step.
             const bool on = !program_->loop();
             if (auto* loop = findChild<QToolButton*>(QStringLiteral("programLoop"))) loop->setChecked(on);
             program_->setLoop(on);
         }},
    };
    for (const auto& [name, fn] : transportCommands) {
        surface_->setCommand(QString::fromLatin1(name), fn);
        osc_->setCommand(QString::fromLatin1(name), fn);
    }
    // The monitor keys (F1 to F4 on a Mackie Control or HUI).
    surface_->setCommand(QStringLiteral("dim"), [this] { monitoring_->toggleDim(); });
    surface_->setCommand(QStringLiteral("mono"), [this] { monitoring_->toggleMono(); });
    surface_->setCommand(QStringLiteral("monitorMute"), [this] { monitoring_->toggleMute(); });
    surface_->setCommand(QStringLiteral("talkbackOn"), [this] { program_->setTalkback(program_->monitoring().cue.on); });
    surface_->setCommand(QStringLiteral("talkbackOff"), [this] { program_->setTalkback(false); });
    // (F5 and F6: a live package's ad break and chapter)
    for (const char* name : {"liveAdBreak", "liveChapter"})
        surface_->setCommand(QString::fromLatin1(name), [this, name] {
            if (QAction* a = findChild<QAction*>(QString::fromLatin1(name))) a->trigger();
        });
    osc_->setFeedbackPort(quint16(prefs::whole(QStringLiteral("osc/feedbackPort"))));
    osc_->setToolsAllowed(prefs::toggle(QStringLiteral("osc/tools")));
    if (prefs::toggle(QStringLiteral("osc/network"))) osc_->setKey(oscKey());
    if (prefs::toggle(QStringLiteral("osc/enabled")) && !crash::safeStart().on) {
        QString err;
        if (!osc_->start(quint16(prefs::whole(QStringLiteral("osc/port"))), prefs::toggle(QStringLiteral("osc/network")), &err))
            QTimer::singleShot(0, this, [this, err] { state_->message(tr("OSC: %1").arg(err), 8000); });  // (once the window is up)
    }
    surface_->setProtocol(appSettings().value(QStringLiteral("controlSurface/protocol")).toString() == QLatin1String("hui")
                              ? SurfaceProtocol::Hui
                              : SurfaceProtocol::MackieControl);
    if (appSettings().value(QStringLiteral("controlSurface/connect"), false).toBool() && !crash::safeStart().on) {
        // Reconnected at start-up, quietly: the surface may simply be unplugged today.
        const std::string in = appSettings().value(QStringLiteral("controlSurface/input")).toString().toStdString();
        const std::string out = appSettings().value(QStringLiteral("controlSurface/output")).toString().toStdString();
        if (!in.empty() || !out.empty()) surface_->connectPorts(in, out);
    }
    captions_ = timed("CaptionsPanel", [this, dockFor] { return new CaptionsPanel(state_, dockFor()); });
    connect(captions_, &CaptionsPanel::detectShotChangesWanted, this, [this] { detectScenes(true); });
    transcript_ = timed("TranscriptPanel", [this, dockFor] { return new TranscriptPanel(state_, dockFor()); });
    connect(transcript_, &TranscriptPanel::sourceSeekRequested, this, [this](FrameTime f) {
        source_->seek(f);
        sourceDock_->raise();
    });
    connect(source_, &PlaybackController::positionChanged, transcript_, &TranscriptPanel::setSourcePosition);
    shots_ = timed("ShotSearchPanel", [this, dockFor] { return new ShotSearchPanel(state_, dockFor()); });
    connect(shots_, &ShotSearchPanel::openRequested, this, [this](Id media, FrameTime in, FrameTime out, FrameTime at) {
        // The moment, marked in the Source monitor and ready to edit in.
        openInSource(media);
        state_->setSourceIn(in);
        state_->setSourceOut(out);
        source_->seek(at);
    });
    people_ = timed("PeoplePanel", [this, dockFor] { return new PeoplePanel(state_, dockFor()); });
    connect(people_, &PeoplePanel::openRequested, this, [this](Id media, FrameTime in, FrameTime out, FrameTime at) {
        openInSource(media);
        if (in >= 0 && out >= in) {
            state_->setSourceIn(in);
            state_->setSourceOut(out);
        }
        source_->seek(at);
    });
    connect(people_, &PeoplePanel::smartBinCreated, this, [this](Id id) {
        bin_->showSmartBin(id);
        binDock_->raise();
    });
    meter_ = timed("AudioMeterWidget", [this] { return new AudioMeterWidget(this); });
    multicam_ = timed("MulticamPanel", [this, dockFor] { return new MulticamPanel(state_, program_, dockFor()); });

    sourceDock_ = makeDock(tr("Source"), "source", sourcePanel_);
    programDock_ = makeDock(tr("Program"), "program", programPanel_);
    inspectorDock_ = makeDock(tr("Inspector"), "inspector", inspector_);
    binDock_ = makeDock(tr("Media"), "media", bin_);
    effectsDock_ = makeDock(tr("Effects"), "effects", effects_);
    scopesDock_ = makeDock(tr("Scopes"), "scopes", scopes_);
    mixerDock_ = makeDock(tr("Audio Mixer"), "mixer", mixer_);
    captionsDock_ = makeDock(tr("Captions"), "captions", captions_);
    transcriptDock_ = makeDock(tr("Transcript"), "transcript", transcript_);
    shotsDock_ = makeDock(tr("Find Shots"), "shots", shots_);
    soundLibrary_ = timed("SoundLibraryPanel", [this, dockFor] { return new SoundLibraryPanel(state_, nullptr, dockFor()); });
    soundLibraryDock_ = makeDock(tr("Sound Library"), "soundLibrary", soundLibrary_);
    peopleDock_ = makeDock(tr("People"), "people", people_);
    assistant_ = timed("AssistantPanel", [this, dockFor] { return new AssistantPanel(liveLink_, dockFor()); });
    assistantDock_ = makeDock(tr("Assistant"), "assistant", assistant_);
    scripts_ = timed("ScriptConsole", [this, dockFor] { return new ScriptConsole(state_, liveLink_, dockFor()); });
    scriptsDock_ = makeDock(tr("Script Console"), "scripts", scripts_);
    scripts_->setPanelHost(PanelHost{
        [this](const QString& key, const QString& name, const QString& code, const PanelSpec& spec) { openScriptPanel(key, name, code, spec); },
        [this](const QString& key, const QJsonObject& values, QString* error) {
            const auto it = scriptPanels_.find(key);
            if (it == scriptPanels_.end()) {
                *error = tr("its panel was closed");
                return false;
            }
            return it->second.widget->set(values, error);
        },
        [this](const QString& key, const QString& message, bool error) {
            const auto it = scriptPanels_.find(key);
            if (it == scriptPanels_.end()) return;
            it->second.widget->setBusy(false);
            it->second.widget->showMessage(message, error);
        },
        [this](const QString& key) -> std::optional<PanelSpec> {
            const auto it = scriptPanels_.find(key);
            if (it == scriptPanels_.end()) return std::nullopt;
            return it->second.widget->spec();
        }});
    indexDock_ = makeDock(tr("Sequence Index"), "index", timed("SequenceIndexPanel", [this, dockFor] { return new SequenceIndexPanel(state_, dockFor()); }));
    stacked_ = timed("StackedTimelineWidget", [this, dockFor] { return new StackedTimelineWidget(state_, dockFor()); });
    // (Left to right in every language, as the timeline, its rulers and the monitors are.)
    for (QWidget* w : std::initializer_list<QWidget*>{sourcePanel_, programPanel_, stacked_}) w->setLayoutDirection(Qt::LeftToRight);
    stackedDock_ = makeDock(tr("Stacked Timeline"), "stacked", stacked_);
    connect(bin_, &MediaBinWidget::openInStackedTimeline, this, [this](Id sequence) {
        stacked_->setSequence(sequence);
        stackedDock_->show();
        stackedDock_->raise();
    });
    multicamDock_ = makeDock(tr("Multicam"), "multicam", multicam_);
    adr_ = timed("AdrPanel", [this, rowsFor] { return new AdrPanel(state_, program_, programPanel_->viewer(), rowsFor()); });
    adrDock_ = makeTallDock(tr("ADR"), "adr", adr_);
    sampler_ = timed("SamplerPanel", [this, rowsFor] { return new SamplerPanel(state_, program_, rowsFor()); });
    samplerDock_ = makeTallDock(tr("Sampler"), "sampler", sampler_);
    monitoringDock_ = makeDock(tr("Monitoring"), "monitoring", monitoring_);
    cueSheet_ = timed("CueSheetPanel", [this, dockFor] { return new CueSheetPanel(state_, dockFor()); });
    cueSheetDock_ = makeDock(tr("Cue Sheet"), "cueSheet", cueSheet_);
    connect(cueSheet_, &CueSheetPanel::exportRequested, this, [this] { exportPaperworkDialog(QStringLiteral("cue_sheet")); });
    keyframesDock_ = makeDock(tr("Keyframes"), "keyframes", timed("KeyframePanel", [this, dockFor] { return new KeyframePanel(state_, dockFor()); }));
    keyframesDock_->widget()->setLayoutDirection(Qt::LeftToRight);  // (its own timeline)
    multicam_->setLayoutDirection(Qt::LeftToRight);                  // (monitors)
    gradeNodes_ = timed("GradeNodePanel", [this, dockFor] { return new GradeNodePanel(state_, dockFor()); });
    nodesDock_ = makeDock(tr("Nodes"), "nodes", gradeNodes_);
    // The picked clip's compositing node graph.
    compositeNodes_ = timed("CompositeNodePanel", [this, dockFor] { return new CompositeNodePanel(state_, dockFor()); });
    compositeDock_ = makeDock(tr("Composite"), "composite", compositeNodes_);
    // The 3D scene at the playhead from a free camera: what the camera solve found, cards, models and lights moved there.
    makeDock(tr("3D Scene"), "sceneView", timed("SceneViewPanel", [this, dockFor] { return new SceneViewPanel(state_, dockFor()); }));
    // The lined script (the screenplay with each take's line down what it reads).
    linedScript_ = timed("LinedScriptPanel", [this, dockFor] { return new LinedScriptPanel(state_, dockFor()); });
    linedScriptDock_ = makeDock(tr("Script"), "linedScript", linedScript_);
    connect(linedScript_, &LinedScriptPanel::openRequested, this, [this](Id media, FrameTime in, FrameTime out, FrameTime at) {
        // The take at the line, marked in the Source monitor and ready to edit in.
        openInSource(media);
        state_->setSourceIn(in);
        state_->setSourceOut(out);
        source_->seek(at);
    });
    // The colour page's stills and clips.
    gallery_ = timed("GalleryPanel", [this, dockFor] { return new GalleryPanel(state_, dockFor()); });
    galleryDock_ = makeDock(tr("Gallery"), "gallery", gallery_);
    clipStrip_ = timed("ClipStripPanel", [this, dockFor] { return new ClipStripPanel(state_, dockFor()); });
    clipsDock_ = makeDock(tr("Clips"), "clips", clipStrip_);
    connect(clipStrip_, &ClipStripPanel::groupShotsRequested, this, [this](double sensitivity) { groupShots(sensitivity); });
    connect(gallery_, &GalleryPanel::compareRequested, this, [this](const QImage& still, const QString& label) {
        if (masterBeside_) setMasterBeside(false);
        if (conformView().on()) setConformView({});
        if (compareRef_ && compareRef_->isChecked()) {
            const QSignalBlocker b(compareRef_);
            compareRef_->setChecked(false);
        }
        if (programPanel_) {
            programDock_->raise();
            programPanel_->viewer()->setCompare(still, label);
        }
    });
    connect(gallery_, &GalleryPanel::compareCleared, this, [this] {
        if (programPanel_ && !(compareRef_ && compareRef_->isChecked())) programPanel_->viewer()->clearCompare();
    });
    connect(gallery_, &GalleryPanel::dividerRequested, this, [this](double at) {
        if (programPanel_) programPanel_->viewer()->setSplit(at);
    });
    gradeDock_ = makeTallDock(tr("Grade"), "grade", timed("GradePanel", [this, rowsFor] { return new GradePanel(state_, rowsFor()); }));
    // Trim passes: the target the Program monitor and reference output show.
    trims_ = timed("TrimPanel", [this, rowsFor] { return new TrimPanel(state_, rowsFor()); });
    trimsDock_ = makeTallDock(tr("Trims"), "trims", trims_);
    connect(trims_, &TrimPanel::shownChanged, this, [this](const QString& target) {
        program_->setTrimTarget(target.toStdString());
        if (masterBeside_) setMasterBeside(!target.isEmpty());  // (the master beside itself is no comparison)
        if (referenceOutput_) referenceOutput_->sequenceChanged();
        // (rendered previews are the master's or another target's: what is cached changes)
        stopBackgroundRender();
        refreshRenderBar();
    });
    connect(trims_, &TrimPanel::analyseRequested, this, [this] { analyseTrims(); });
    connect(trims_, &TrimPanel::masterBesideToggled, this, &MainWindow::setMasterBeside);
    connect(trims_, &TrimPanel::sideBySideToggled, this, &MainWindow::setMasterSideBySide);
    // (the master beside follows the playhead and the edits while paused)
    // (rendered once things settle, not on every step of a scrub or a spin box)
    masterTimer_ = new QTimer(this);
    masterTimer_->setSingleShot(true);
    masterTimer_->setInterval(150);
    connect(masterTimer_, &QTimer::timeout, this, [this] {
        if (masterBeside_) followMasterBeside();
    });
    auto followMaster = [this] {
        if (!masterBeside_) return;
        // (while playing, every frame shown is wanted beside it: the newest is made once the one before is done)
        if (program_->isPlaying()) followMasterBeside();
        else masterTimer_->start();
    };
    connect(state_, &EditorState::playheadChanged, this, followMaster);
    connect(state_, &EditorState::projectChanged, this, followMaster);
    connect(state_, &EditorState::sequenceSwitched, this, followMaster);
    connect(program_, &PlaybackController::playingChanged, this, [this](bool playing) {
        if (masterBeside_ && !playing) followMasterBeside();
    });
    connect(trims_, &TrimPanel::queueRequested, this, [this] {
        const QString folder = exportFolder(state_, this, tr("Render the Trim Passes Into"), QFileInfo(state_->filePath()).absolutePath());
        if (!folder.isEmpty()) queueTrimPasses(folder);
    });
    queue_ = timed("RenderQueue", [this] { return new RenderQueue(this, jobs::storeFolder()); });  // (kept on disk: after a restart or a crash its jobs go on)
    // The dialogs' jobs are kept there too: a consolidation cut short by a crash is taken up again now, in the
    // background, and says so when it is done.
    dialogJobs_ = timed("DialogJobs", [this] { return new DialogJobs(this, jobs::storeFolder()); });
    dialogJobs_->setState(state_);  // (where a task nobody watches has its result applied)
    connect(dialogJobs_, &DialogJobs::resumed, this, [this](const QString& title) {
        statusBar()->showMessage(tr("Taking up again what Montage was doing when it stopped: %1").arg(title), 8000);
    });
    connect(dialogJobs_, &DialogJobs::finished, this, [this](const QString&, bool, const QString& text) { statusBar()->showMessage(text, 10000); });
    // A package made with its dialog closed is reported when it ends, as a watched one is.
    connect(dialogJobs_, &DialogJobs::taskDone, this, [this](const QString&, const QString& kind, const QJsonObject&, const QJsonObject& result) {
        if (kind == QLatin1String("dcp")) dcpMade(result, nullptr);
        if (kind == QLatin1String("imf")) imfMade(result, nullptr);
    });
    dialogJobs_->resume();
    EncodeFolderJobs::of(this, state_);  // (the encode folders looked at from now on)
    auto* queuePanel = new RenderQueuePanel(queue_, rowsFor());
    queuePanel->setDialogJobs(dialogJobs_);
    connect(queuePanel, &RenderQueuePanel::taskSaid, this, [this](const QString& text) { statusBar()->showMessage(text, 8000); });
    queueDock_ = makeTallDock(tr("Render Queue"), "renderqueue", queuePanel);
    production_ = timed("ProductionPanel", [this, dockFor] { return new ProductionPanel(state_, dockFor()); });
    productionDock_ = makeDock(tr("Production"), "production", production_);
    connect(production_, &ProductionPanel::openRequested, this, [this](const QString& path, bool readOnly) {
        const bool here = !state_->filePath().isEmpty() && QFileInfo(path).absoluteFilePath() == QFileInfo(state_->filePath()).absoluteFilePath();
        if (here && !readOnly && state_->readOnly()) {
            takeEditInteractive();
            return;
        }
        if (here && readOnly == state_->readOnly()) return;
        if (!maybeSave()) return;
        openProjectAs(path, readOnly ? OpenMode::ReadOnly : OpenMode::Ask);
    });
    connect(production_, &ProductionPanel::newProjectRequested, this, &MainWindow::newProjectInProduction);
    connect(production_, &ProductionPanel::importRequested, this, [this](const QString& path) { importFromProjectDialog(path); });
    connect(queue_, &RenderQueue::jobFinished, this, [this](int id, bool ok) {
        const RenderQueue::Job* j = queue_->job(id);
        if (!j) return;
        const QString file = QDir::toNativeSeparators(QString::fromStdString(j->settings.path));
        if (ok)
            statusBar()->showMessage(tr("Rendered %1").arg(file) + (j->note.isEmpty() ? QString() : QStringLiteral("  ·  ") + j->note),
                                     j->note.isEmpty() ? 8000 : 20000);
        else if (j->status == RenderQueue::Status::Failed) statusBar()->showMessage(tr("Render failed: %1 (%2)").arg(file, j->error), 10000);
    });
    // The Blackmagic Speed Editor and Editor Keyboard, when plugged in or paired.
    {
        SpeedEditorControl::Hooks hooks;
        hooks.controller = [this] { return activeController(); };
        hooks.showMonitor = [this](bool source) {
            active_ = source ? Monitor::Source : Monitor::Program;
            (source ? sourceDock_ : programDock_)->raise();
        };
        hooks.selectEdit = [this](int side) {
            if (!selectNearestEdit()) return false;
            // The side asked for where there is a clip on it (else the one there is).
            if ((side == 0 && trimEdit_->outgoing && trimEdit_->incoming) || (side == 1 && trimEdit_->outgoing) || (side == 2 && trimEdit_->incoming))
                trimEdit_->side = side;
            showTrimEdit();
            return true;
        };
        hooks.trimBy = [this](FrameTime frames) { return trimSelectedEdit(frames); };
        hooks.trimming = [this] { return trimEdit_.has_value(); };
        hooks.shuttleTrim = [this](double speed) { return shuttleTrimAt(speed); };
        hooks.sortBin = [this](const QString& field) {
            const int column = MediaBinModel::columnOf(field.toStdString());
            auto* list = bin_->findChild<QTreeView*>(QStringLiteral("mediaList"));
            if (column < 0 || !list) return false;
            list->sortByColumn(column, Qt::AscendingOrder);
            binDock_->raise();
            return true;
        };
        hooks.switchAngle = [this](int key, bool cut) { return multicam_->currentClip() != 0 && multicam_->switchKey(key, cut); };
        hooks.bank = [this] { return multicam_->bank(); };
        hooks.setBank = [this](int bank) { return multicam_->setBank(bank); };
        hooks.angle = [this] {
            const Sequence* s = state_->sequence();
            const Id id = multicam_->currentClip();
            const Clip* c = s && id ? edit::clipById(*s, id) : nullptr;
            return c ? c->angle : -1;
        };
        speedEditor_ = new SpeedEditorControl(state_, this, std::move(hooks), this);
        speedEditor_->setObjectName(QStringLiteral("speedEditor"));
        speedEditor_->setBindingChanges(
            QJsonDocument::fromJson(appSettings().value(QStringLiteral("speedEditor/bindings")).toString().toUtf8()).object());
        connect(speedEditor_, &SpeedEditorControl::connectionChanged, this, [this] {
            if (speedEditor_->isConnected()) state_->message(tr("%1 connected").arg(speedEditor_->deviceName()), 4000);
        });
        // (after the menus: its keys are their commands)
        const bool on = appSettings().value(QStringLiteral("speedEditor/enabled"), true).toBool() && !crash::safeStart().on;
        QTimer::singleShot(0, speedEditor_, [this, on] { speedEditor_->setEnabled(on); });
    }
    // Tangent's colour panels, through Tangent Hub when it runs.
    {
        TangentControl::Hooks hooks;
        hooks.controller = [this] { return activeController(); };
        tangent_ = new TangentControl(state_, this, std::move(hooks), this);
        tangent_->setObjectName(QStringLiteral("tangent"));
        connect(tangent_, &TangentControl::connectionChanged, this, [this] {
            if (tangent_->isConnected()) state_->message(tr("Tangent panels connected"), 4000);
        });
        const bool on = appSettings().value(QStringLiteral("tangent/enabled"), true).toBool() && !crash::safeStart().on;
        QTimer::singleShot(0, tangent_, [this, on] { tangent_->setEnabled(on); });
    }
    // 1–9 cut to an angle of the bank of nine they reach (live while playing); Shift cuts at the playhead when stopped;
    // Alt+1–9 picks the bank (angles 1–9, 10–18, 19–27...).
    std::vector<QPointer<QShortcut>> banks;  // (guarded: focus moves while the window's children are being deleted)
    for (int i = 0; i < 9; ++i) {
        auto* sw = new QShortcut(QKeySequence(Qt::Key_1 + i), this);
        sw->setProperty("keymapName", tr("Cut to multicam angle %1").arg(i + 1));  // (named in Keyboard Shortcuts' fixed keys)
        connect(sw, &QShortcut::activated, this, [this, i] { multicam_->switchKey(i, false); });
        auto* cut = new QShortcut(QKeySequence(Qt::SHIFT | (Qt::Key_1 + i)), this);
        cut->setProperty("keymapName", tr("Cut to multicam angle %1 at the playhead").arg(i + 1));
        connect(cut, &QShortcut::activated, this, [this, i] { multicam_->switchKey(i, true); });
        auto* bank = new QShortcut(QKeySequence(Qt::ALT | (Qt::Key_1 + i)), this);
        bank->setObjectName(QStringLiteral("multicamBank%1").arg(i + 1));
        bank->setProperty("keymapName", tr("Multicam bank %1").arg(i + 1));
        bank->setProperty("keymapYields", true);  // (off where a command has the key: below)
        connect(bank, &QShortcut::activated, this, [this, i] { multicam_->setBank(i); });
        banks.push_back(bank);
    }
    // Off while typing (Option+digit types a character on a Mac's keyboard) and where a command has been given the key
    // in Keyboard Shortcuts (the command has it, not the bank).
    connect(qApp, &QApplication::focusChanged, this, [this, banks](QWidget*, QWidget* now) {
        const bool typing = qobject_cast<QLineEdit*>(now) || qobject_cast<QTextEdit*>(now) || qobject_cast<QPlainTextEdit*>(now) ||
                            qobject_cast<QAbstractSpinBox*>(now) || qobject_cast<QKeySequenceEdit*>(now);
        if (std::any_of(banks.begin(), banks.end(), [](const QPointer<QShortcut>& b) { return b.isNull(); })) return;  // (closing)
        for (const QPointer<QShortcut>& b : banks) b->setEnabled(!typing && !keymap::conflict(this, b->key()));
    });
    // In the Colour workspace the numeric keypad sets printer lights, as on a timer's console: 7, 8, 9 add a point of
    // red, green or blue, 4, 5, 6 take one away, + and - move all three. Elsewhere its keys do what they did: digits cut
    // to an angle, - zooms out.
    {
        const std::pair<int, std::pair<int, int>> keys[] = {{Qt::Key_7, {0, 1}},  {Qt::Key_8, {1, 1}},  {Qt::Key_9, {2, 1}},
                                                            {Qt::Key_4, {0, -1}}, {Qt::Key_5, {1, -1}}, {Qt::Key_6, {2, -1}},
                                                            {Qt::Key_Plus, {-1, 1}}, {Qt::Key_Minus, {-1, -1}}};
        for (const auto& entry : keys) {
            const int key = entry.first;
            const std::pair<int, int> move = entry.second;
            auto* sc = new QShortcut(QKeySequence(Qt::KeypadModifier | key), this);
            sc->setObjectName(QStringLiteral("printerLight%1").arg(QChar(char(key))));
            sc->setProperty("keymapName", key == Qt::Key_Plus || key == Qt::Key_Minus ? tr("Printer lights, all three (Colour workspace)")
                                                                                      : tr("Printer lights (Colour workspace), else a multicam angle"));
            connect(sc, &QShortcut::activated, this, [this, key, move] {
                if (workspace_ == QLatin1String("Colour")) printerLight(move.first, move.second);
                else if (key == Qt::Key_Minus) timeline_->zoomOut();
                else if (key != Qt::Key_Plus) multicam_->switchKey(key - Qt::Key_1, false);
            });
        }
    }
    connect(timeline_, &TimelineWidget::captionActivated, this, [this](Id track, int index) {
        captionsDock_->show();
        captionsDock_->raise();
        captions_->editCaption(track, index);
    });
    // The peak meters with the loudness readout beneath them.
    loudness_ = timed("LoudnessReadout", [this] { return new LoudnessReadout(this); });
    loudness_->setObjectName(QStringLiteral("loudness"));
    // Phase correlation, goniometer and spectrum beneath.
    auto* analysis = new AudioAnalysisWidget;
    analysis->setObjectName(QStringLiteral("audioAnalysis"));
    auto* meters = new MetersPanel(meter_, loudness_, analysis, dockFor());
    for (PlaybackController* pc : {program_, source_}) {
        connect(pc, &PlaybackController::loudness, loudness_, &LoudnessReadout::setReading);
        connect(pc, &PlaybackController::dialogueLoudness, loudness_, &LoudnessReadout::setDialogue);
        connect(pc, &PlaybackController::audioAnalysis, analysis, &AudioAnalysisWidget::setAnalysis);
        pc->setSpectrumKWeighting(analysis->kWeighting());
        connect(analysis, &AudioAnalysisWidget::kWeightingChanged, pc, &PlaybackController::setSpectrumKWeighting);
    }
    connect(loudness_, &LoudnessReadout::resetRequested, this, [this] {
        program_->resetLoudness();
        source_->resetLoudness();
    });
    meterDock_ = makeDock(tr("Meters"), "meters", meters);
    // The render bar follows edits (once they settle).
    renderBarTimer_.setSingleShot(true);
    renderBarTimer_.setInterval(400);
    connect(&renderBarTimer_, &QTimer::timeout, this, [this] { refreshRenderBar(); });
    for (auto sig : {&EditorState::projectChanged, &EditorState::sequenceSwitched})
        connect(state_, sig, &renderBarTimer_, qOverload<>(&QTimer::start));
    // Background render waits for a quiet spell after edits and playback.
    backgroundTimer_.setSingleShot(true);
    backgroundTimer_.setInterval(4000);
    connect(&backgroundTimer_, &QTimer::timeout, this, &MainWindow::startBackgroundRender);
    for (auto sig : {&EditorState::projectChanged, &EditorState::sequenceSwitched})
        connect(state_, sig, this, &MainWindow::stopBackgroundRender);
    connect(program_, &PlaybackController::playingChanged, this, &MainWindow::stopBackgroundRender);
    timed("Default layout", [this] { resetLayout(); });
}

// A side as the layout reads it: left and right swap places in a language written right to left (QMainWindow keeps its
// dock areas where they are).
Qt::DockWidgetArea MainWindow::side(Qt::DockWidgetArea area) const {
    if (!isRightToLeft()) return area;
    if (area == Qt::LeftDockWidgetArea) return Qt::RightDockWidgetArea;
    if (area == Qt::RightDockWidgetArea) return Qt::LeftDockWidgetArea;
    return area;
}

void MainWindow::setSideCorner(Qt::Corner corner, Qt::DockWidgetArea area) {
    if (isRightToLeft()) {
        static const Qt::Corner mirrored[] = {Qt::TopRightCorner, Qt::TopLeftCorner, Qt::BottomRightCorner, Qt::BottomLeftCorner};
        corner = mirrored[corner];
    }
    setCorner(corner, side(area));
}

void MainWindow::changeEvent(QEvent* e) {
    QMainWindow::changeEvent(e);
    // The language's direction changed under a built window (only the tests do so; a language is chosen for the next
    // start): the panels as they are, the other way round.
    if (e->type() == QEvent::LayoutDirectionChange && !docks_.empty() && isVisible()) mirrorDocks();
}

void MainWindow::mirrorDocks() {
    // Each side's panels move to the other, in the same order top to bottom and tabbed as they were; those above and
    // below the timeline run the other way; the corners swap.
    using Group = std::vector<QDockWidget*>;
    auto groupsIn = [&](Qt::DockWidgetArea area) {
        std::vector<Group> groups;
        std::set<QDockWidget*> seen;
        for (QDockWidget* d : docks_) {
            if (seen.count(d) || d->isFloating() || dockWidgetArea(d) != area || !d->toggleViewAction()->isChecked()) continue;
            Group g{d};
            seen.insert(d);
            for (QDockWidget* t : tabifiedDockWidgets(d))
                if (!seen.count(t) && t->toggleViewAction()->isChecked()) g.push_back(t), seen.insert(t);
            std::stable_partition(g.begin(), g.end(), [](QDockWidget* x) { return x->isVisible(); });  // the one in front first
            groups.push_back(std::move(g));
        }
        const bool across = area == Qt::TopDockWidgetArea || area == Qt::BottomDockWidgetArea;
        std::sort(groups.begin(), groups.end(), [&](const Group& a, const Group& b) {
            return across ? a[0]->x() > b[0]->x() : a[0]->y() < b[0]->y();
        });
        return groups;
    };
    const Qt::DockWidgetArea areas[] = {Qt::LeftDockWidgetArea, Qt::RightDockWidgetArea, Qt::TopDockWidgetArea, Qt::BottomDockWidgetArea};
    std::vector<std::vector<Group>> found;
    for (Qt::DockWidgetArea a : areas) found.push_back(groupsIn(a));
    // (and their sizes, which taking them out loses; closed panels move too, to open on the side they now belong)
    QList<QDockWidget*> sized;
    QList<int> widths, heights;
    for (const auto& groups : found)
        for (const Group& g : groups) {
            sized << g[0];
            widths << g[0]->width();
            heights << g[0]->height();
        }
    std::vector<std::pair<QDockWidget*, Qt::DockWidgetArea>> closed;
    for (QDockWidget* d : docks_)
        if (!d->isFloating() && !d->toggleViewAction()->isChecked() && dockWidgetArea(d) != Qt::NoDockWidgetArea)
            closed.emplace_back(d, dockWidgetArea(d));
    for (const auto& groups : found)
        for (const Group& g : groups)
            for (QDockWidget* d : g) removeDockWidget(d);
    for (const auto& [d, area] : closed) removeDockWidget(d);
    auto swapped = [](Qt::DockWidgetArea a) {
        return a == Qt::LeftDockWidgetArea ? Qt::RightDockWidgetArea : a == Qt::RightDockWidgetArea ? Qt::LeftDockWidgetArea : a;
    };
    const Qt::DockWidgetArea tl = corner(Qt::TopLeftCorner), tr = corner(Qt::TopRightCorner), bl = corner(Qt::BottomLeftCorner),
                             br = corner(Qt::BottomRightCorner);
    setCorner(Qt::TopLeftCorner, swapped(tr));
    setCorner(Qt::TopRightCorner, swapped(tl));
    setCorner(Qt::BottomLeftCorner, swapped(br));
    setCorner(Qt::BottomRightCorner, swapped(bl));
    for (size_t i = 0; i < found.size(); ++i) {
        const Qt::DockWidgetArea area = swapped(areas[i]);
        const Qt::Orientation split = i < 2 ? Qt::Vertical : Qt::Horizontal;
        QDockWidget* prev = nullptr;
        for (const Group& g : found[i]) {
            if (prev) splitDockWidget(prev, g[0], split);
            else addDockWidget(area, g[0]);
            prev = g[0];
        }
        for (const Group& g : found[i]) {
            for (size_t k = 1; k < g.size(); ++k) tabifyDockWidget(g[0], g[k]);
            for (QDockWidget* d : g) d->show();
            g[0]->raise();
        }
    }
    for (const auto& [d, area] : closed) {
        addDockWidget(swapped(area), d);
        d->hide();
    }
    resizeDocks(sized, widths, Qt::Horizontal);
    resizeDocks(sized, heights, Qt::Vertical);
}

void MainWindow::showEvent(QShowEvent* e) {
    QMainWindow::showEvent(e);
    // A layout saved the other way round is mirrored once Qt has laid it out (restoreState waits for the window).
    if (std::exchange(mirrorWhenShown_, false)) mirrorDocks();
}

void MainWindow::arrangeDocks(const DockGroups& top, const DockGroups& left, const DockGroups& right, const DockGroups& bottom) {
    for (QDockWidget* d : docks_) {
        removeDockWidget(d);
        d->setFloating(false);
    }
    setSideCorner(Qt::TopLeftCorner, Qt::TopDockWidgetArea);
    setSideCorner(Qt::TopRightCorner, Qt::TopDockWidgetArea);
    setSideCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
    setSideCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);
    std::vector<QDockWidget*> placed;
    auto place = [&](Qt::DockWidgetArea area, DockGroups groups, Qt::Orientation split) {
        // (side by side: from the right in a language written right to left)
        if (split == Qt::Horizontal && isRightToLeft()) std::reverse(groups.begin(), groups.end());
        // Split before tabbing: a split beside a tabbed panel only adds another tab.
        QDockWidget* prev = nullptr;
        for (const auto& g : groups) {
            if (g.empty()) continue;
            if (prev) splitDockWidget(prev, g[0], split);
            else addDockWidget(area, g[0]);
            prev = g[0];
        }
        for (const auto& g : groups) {
            for (size_t i = 1; i < g.size(); ++i) tabifyDockWidget(g[0], g[i]);
            for (QDockWidget* d : g) {
                d->show();
                placed.push_back(d);
            }
        }
    };
    place(Qt::TopDockWidgetArea, top, Qt::Horizontal);
    place(side(Qt::LeftDockWidgetArea), left, Qt::Vertical);
    place(side(Qt::RightDockWidgetArea), right, Qt::Vertical);
    place(Qt::BottomDockWidgetArea, bottom, Qt::Horizontal);
    QDockWidget* home = top.front().front();
    for (QDockWidget* d : docks_)
        if (std::find(placed.begin(), placed.end(), d) == placed.end()) {
            tabifyDockWidget(home, d);
            d->hide();
        }
    for (const DockGroups* area : {&top, &left, &right, &bottom})
        for (const auto& g : *area)
            if (!g.empty()) g[0]->raise();
}

const QStringList& MainWindow::builtInWorkspaces() {
    static const QStringList names = {QStringLiteral("Editing"), QStringLiteral("Colour"),   QStringLiteral("Audio"),
                                      QStringLiteral("Effects"), QStringLiteral("Captions"), QStringLiteral("Logging")};
    return names;
}

// A workspace's name as shown: a built-in one's in the interface's language (its name stays the same in settings).
QString MainWindow::workspaceTitle(const QString& name) {
    static const char* const titles[] = {QT_TR_NOOP("Editing"), QT_TR_NOOP("Colour"),   QT_TR_NOOP("Audio"),
                                         QT_TR_NOOP("Effects"), QT_TR_NOOP("Captions"), QT_TR_NOOP("Logging")};
    for (const char* t : titles)
        if (name == QLatin1String(t)) return tr(t);
    return name;
}

// The window's size at its first start: the whole of a laptop's screen, or a comfortable part of a larger one. (A
// screen smaller than any the window fits, as a test's, is not counted.)
void MainWindow::sizeToScreen() {
    QSize size(1600, 960);
    if (const QScreen* on = screen()) {
        const QRect room = on->availableGeometry();
        if (room.width() >= 1024 && room.height() >= 600) {
            if (room.width() < 1760 || room.height() < 1000) {
                size = room.size();
                setWindowState(windowState() | Qt::WindowMaximized);
            } else {
                size = QSize(std::min(room.width() * 9 / 10, 2400), std::min(room.height() * 9 / 10, 1400));
                move(room.center() - QPoint(size.width() / 2, size.height() / 2));
            }
        }
    }
    resize(size);
}

void MainWindow::layOutBuiltIn(const QString& name) {
    // Shares of the window, so that the timeline keeps room for its tracks and the pictures theirs on a laptop as on a
    // large display.
    const int w = width(), h = height();
    auto across = [w](double share, int least, int most) { return std::clamp(int(std::lround(w * share)), least, most); };
    auto down = [h](double share, int least, int most) { return std::clamp(int(std::lround(h * share)), least, most); };
    if (name == "Colour") {
        // A large Program monitor between the scopes and the Inspector.
        // The grade's wheels, controls and curves along the bottom, the clips behind them; the gallery beside the timeline.
        // On a laptop's screen both go behind the scopes, and the timeline has the row their tabs would take.
        const bool low = h < 900;
        if (low)
            arrangeDocks({{scopesDock_, galleryDock_, clipsDock_, binDock_, effectsDock_, indexDock_}, {programDock_}}, {},
                         {{nodesDock_}, {inspectorDock_, trimsDock_, keyframesDock_}}, {{gradeDock_}});
        else
            arrangeDocks({{scopesDock_}, {programDock_}}, {{galleryDock_, binDock_, effectsDock_, indexDock_}},
                         {{nodesDock_}, {inspectorDock_, trimsDock_, keyframesDock_}}, {{gradeDock_, clipsDock_}});
        setSideCorner(Qt::TopRightCorner, Qt::RightDockWidgetArea);  // the Inspector the full height
        setSideCorner(Qt::BottomLeftCorner, Qt::BottomDockWidgetArea);
        const int side = across(0.27, 390, 480), top = w - side;
        if (!low) resizeDocks({binDock_}, {across(0.16, 200, 300)}, Qt::Horizontal);
        resizeDocks({inspectorDock_}, {side}, Qt::Horizontal);
        resizeDocks({scopesDock_, programDock_}, {top * 36 / 100, top * 64 / 100}, Qt::Horizontal);
        resizeDocks({scopesDock_}, {down(low ? 0.375 : 0.4, 240, 900)}, Qt::Vertical);
        resizeDocks({nodesDock_, inspectorDock_}, {h * 32 / 100, h * 60 / 100}, Qt::Vertical);
        resizeDocks({gradeDock_}, {down(low ? 0.25 : 0.285, low ? 166 : 190, 310)}, Qt::Vertical);
    } else if (name == "Audio") {
        // The mixer where the Source monitor was, wide meters.
        arrangeDocks({{mixerDock_, adrDock_, samplerDock_, monitoringDock_, sourceDock_}, {programDock_}}, {{binDock_, soundLibraryDock_, effectsDock_, cueSheetDock_}}, {{meterDock_}});
        resizeDocks({mixerDock_, programDock_}, {w * 58 / 100, w * 42 / 100}, Qt::Horizontal);
        resizeDocks({mixerDock_}, {down(0.48, 260, 800)}, Qt::Vertical);
        resizeDocks({meterDock_}, {across(0.12, 130, 220)}, Qt::Horizontal);
        resizeDocks({binDock_}, {across(0.2, 220, 340)}, Qt::Horizontal);
    } else if (name == "Effects") {
        arrangeDocks({{inspectorDock_, keyframesDock_, sourceDock_}, {programDock_}}, {{effectsDock_, binDock_, indexDock_}}, {{meterDock_}},
                     {{compositeDock_}});
        resizeDocks({effectsDock_}, {across(0.2, 220, 360)}, Qt::Horizontal);
        resizeDocks({meterDock_}, {120}, Qt::Horizontal);
        resizeDocks({inspectorDock_, programDock_}, {w * 38 / 100, w * 62 / 100}, Qt::Horizontal);
        resizeDocks({inspectorDock_}, {down(0.42, 240, 800)}, Qt::Vertical);
        resizeDocks({compositeDock_}, {down(0.2, 120, 360)}, Qt::Vertical);
    } else if (name == "Captions") {
        arrangeDocks({{captionsDock_, sourceDock_}, {programDock_}}, {{transcriptDock_, binDock_, indexDock_}}, {{meterDock_}});
        resizeDocks({transcriptDock_}, {across(0.24, 260, 420)}, Qt::Horizontal);
        resizeDocks({meterDock_}, {120}, Qt::Horizontal);
        resizeDocks({captionsDock_, programDock_}, {w * 42 / 100, w * 58 / 100}, Qt::Horizontal);
        resizeDocks({captionsDock_}, {down(0.52, 280, 900)}, Qt::Vertical);
    } else if (name == "Logging") {
        // A wide bin to log and search in, the Source monitor to mark in.
        arrangeDocks({{sourceDock_, inspectorDock_}, {programDock_}}, {{binDock_, shotsDock_, peopleDock_, transcriptDock_, indexDock_, assistantDock_}}, {});
        resizeDocks({binDock_}, {across(0.46, 480, 1000)}, Qt::Horizontal);
        resizeDocks({sourceDock_, programDock_}, {w * 60 / 100, w * 40 / 100}, Qt::Horizontal);
        resizeDocks({sourceDock_}, {down(0.52, 280, 900)}, Qt::Vertical);
    } else {  // Editing
        arrangeDocks({{sourceDock_, inspectorDock_, scopesDock_, mixerDock_, captionsDock_, multicamDock_, keyframesDock_}, {programDock_}},
                     {{binDock_, effectsDock_, transcriptDock_, shotsDock_, soundLibraryDock_, peopleDock_, indexDock_, stackedDock_, queueDock_, assistantDock_, nodesDock_, compositeDock_, galleryDock_, clipsDock_, gradeDock_, trimsDock_, linedScriptDock_}},
                     {{meterDock_}});
        resizeDocks({binDock_}, {across(0.24, 260, 420)}, Qt::Horizontal);
        resizeDocks({meterDock_}, {120}, Qt::Horizontal);
        resizeDocks({sourceDock_, programDock_}, {w * 48 / 100, w * 52 / 100}, Qt::Horizontal);
        resizeDocks({sourceDock_}, {down(0.52, 280, 900)}, Qt::Vertical);
    }
}

void MainWindow::resetLayout() {
    if (!builtInWorkspaces().contains(workspace_) && applyWorkspace(workspace_)) return;
    layOutBuiltIn(builtInWorkspaces().contains(workspace_) ? workspace_ : QStringLiteral("Editing"));
}

QStringList MainWindow::workspaces() const {
    QStringList names = builtInWorkspaces();
    QSettings s = appSettings();
    s.beginGroup(QStringLiteral("workspaces"));
    QStringList saved = s.childKeys();
    saved.sort(Qt::CaseInsensitive);
    for (const QString& n : saved)
        if (!names.contains(n)) names << n;
    return names;
}

void MainWindow::prepareGpu(std::function<void(bool ready, const std::string& why)> then) {
    if (preparingGpu()) return;
    // (marked as startGpuGuarded marks it: the driver is started here first)
    appSettings().setValue("playback/gpuStarting", true);
    appSettings().sync();
    gpuPrepareStop_ = std::make_shared<std::atomic<bool>>(false);
    gpuPreparing_ = std::async(std::launch::async, [this, stop = gpuPrepareStop_, then = std::move(then)] {
        std::string why;
        const bool ready = gpu::prepareShaders(*stop, &why);
        QMetaObject::invokeMethod(this, [this, then, ready, why] {
            if (!preparingGpu()) return;  // (stopped meanwhile)
            gpuPreparing_.get();
            appSettings().remove("playback/gpuStarting");
            then(ready, why);
        }, Qt::QueuedConnection);
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, &MainWindow::stopPreparingGpu, Qt::UniqueConnection);
}

void MainWindow::stopPreparingGpu() {
    gpuStarted_ = nullptr;  // (a start still to come never begins; one under way cannot be stopped, and is waited for)
    if (gpuStarting_.valid()) {
        gpuStarting_.get();
        appSettings().remove("playback/gpuStarting");
    }
    if (!preparingGpu()) return;
    *gpuPrepareStop_ = true;
    gpuPreparing_.get();  // (a shader the compiler has begun is waited for)
    appSettings().remove("playback/gpuStarting");
}

void MainWindow::startGpuOncePainted(std::function<void()> started) {
    gpuStarted_ = std::move(started);
    new AfterPaint(this, [this] { beginStartingGpu(); });
    // (a window opened minimised is not drawn for as long as it stays so)
    QTimer::singleShot(5000, this, [this] { beginStartingGpu(); });
}

void MainWindow::beginStartingGpu() {
    if (!gpuStarted_ || gpuStarting_.valid()) return;
    if (!prefs::toggle(QStringLiteral("playback/gpuRendering"))) {  // (turned off by now: left alone)
        gpuStarted_ = nullptr;
        startPluginGl();
        return;
    }
    const startup::Part part("Graphics device: this thread's part");
    appSettings().setValue("playback/gpuStarting", true);  // (as startGpuGuarded marks it: the driver is started here)
    appSettings().sync();
    gpu::readyForThread();
    gpuStarting_ = std::async(std::launch::async, [this] {
        gpu::initialize();
        QMetaObject::invokeMethod(this, [this] { endStartingGpu(); }, Qt::QueuedConnection);
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, &MainWindow::stopPreparingGpu, Qt::UniqueConnection);
}

void MainWindow::endStartingGpu() {
    if (!gpuStarting_.valid()) return;  // (ended already, waited for by startGraphicsNow, or the window is closing)
    gpuStarting_.get();
    // Files opened meanwhile are opened again: their decoders did not know yet which frames the device takes as they are.
    if (!gpu::mappedHardware().empty()) MediaPool::instance().closeIdleDecoders();
    if (const auto started = std::exchange(gpuStarted_, nullptr)) started();
    startPluginGl();
}

void MainWindow::startGraphicsNow() {
    beginStartingGpu();
    endStartingGpu();
    // (a plug-in found by a scan still under way may draw as soon as it ends)
    wantPluginGl_ = wantPluginGl_ || scanningPlugins_;
    startPluginGl();
}

void MainWindow::startPluginGl() {
    if (!wantPluginGl_ || startingGpu()) return;
    wantPluginGl_ = false;
    if (ofx::gpuAvailable() || !ofx::initializeGpu()) return;
    // What was drawn since the plug-ins were found, without their OpenGL, is drawn again.
    program_->redraw();
    source_->redraw();
}

bool MainWindow::startGpuGuarded(std::string* why, bool asked) {
    appSettings().setValue("playback/gpuStarting", true);
    appSettings().sync();
    if (!gpu::initialize(why)) {
        appSettings().remove("playback/gpuStarting");
        return false;
    }
    if (!asked && gpuLeftOff()) {
        appSettings().remove("playback/gpuStarting");
        if (why)
            *why = tr("this computer has no graphics card Montage can use, and the stand-in for one is slower than the CPU; "
                      "turn it on here to use it all the same").toStdString();
        return false;
    }
    // Cleared once a frame has been drawn on the GPU, or when Montage quits normally, whichever comes first.
    auto* watch = new QTimer(this);
    const long before = gpu::stats().gpuFrames;
    auto clear = [watch] {
        watch->stop();
        watch->deleteLater();
        appSettings().remove("playback/gpuStarting");
    };
    connect(watch, &QTimer::timeout, this, [clear, before] {
        if (gpu::stats().gpuFrames > before) clear();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, watch, clear);
    connect(watch, &QObject::destroyed, [] { appSettings().remove("playback/gpuStarting"); });  // (the window closed)
    watch->start(500);
    return true;
}

bool MainWindow::applyWorkspace(const QString& name) {
    if (builtInWorkspaces().contains(name)) {
        layOutBuiltIn(name);
    } else {
        QSettings s = appSettings();
        const QByteArray layout = s.value(QStringLiteral("workspaces/") + name).toByteArray();
        if (name.isEmpty() || layout.isEmpty()) return false;
        // (a panel the layout does not know, as one newer than it, would stay as it is: shown only by a layout that has it)
        std::vector<QDockWidget*> shown;
        for (QDockWidget* d : docks_)
            if (!d->isHidden()) {
                shown.push_back(d);
                d->hide();
            }
        if (!restoreState(layout, 1)) {
            for (QDockWidget* d : shown) d->show();
            return false;
        }
        if (s.value(QStringLiteral("workspaceDirections/") + name, false).toBool() != isRightToLeft()) mirrorDocks();  // (saved the other way round)
    }
    workspace_ = name;
    appSettings().setValue(QStringLiteral("window/workspace"), name);
    syncWorkspaceUi();
    return true;
}

bool MainWindow::saveWorkspace(const QString& name) {
    const QString n = name.trimmed();
    if (n.isEmpty() || builtInWorkspaces().contains(n, Qt::CaseInsensitive) || n.contains('/') || n.contains('\\')) return false;
    {
        QSettings s = appSettings();
        s.setValue(QStringLiteral("workspaces/") + n, saveState(1));
        s.setValue(QStringLiteral("workspaceDirections/") + n, isRightToLeft());
    }
    workspace_ = n;
    appSettings().setValue(QStringLiteral("window/workspace"), n);
    syncWorkspaceUi();
    return true;
}

bool MainWindow::deleteWorkspace(const QString& name) {
    if (builtInWorkspaces().contains(name) || !workspaces().contains(name)) return false;
    {
        QSettings s = appSettings();
        s.remove(QStringLiteral("workspaces/") + name);
        s.remove(QStringLiteral("workspaceDirections/") + name);
    }
    if (workspace_ == name) workspace_ = QStringLiteral("Editing");  // the panels stay where they are
    syncWorkspaceUi();
    return true;
}

// The workspace bar, and the saved workspaces in Window › Workspaces, follow the list and the current one.
void MainWindow::syncWorkspaceUi() {
    if (!workspaceBar_ || !workspaceMenu_) return;
    syncingWorkspace_ = true;
    const QStringList names = workspaces();
    while (workspaceBar_->count() > 0) workspaceBar_->removeTab(0);
    for (const QString& n : names) workspaceBar_->setTabData(workspaceBar_->addTab(workspaceTitle(n)), n);
    workspaceBar_->setCurrentIndex(int(names.indexOf(workspace_)));
    std::erase_if(workspaceActions_, [this](QAction* a) {
        if (builtInWorkspaces().contains(a->data().toString())) return false;
        workspaceGroup_->removeAction(a);
        delete a;
        return true;
    });
    deleteWorkspaceMenu_->clear();
    for (const QString& n : names) {
        if (builtInWorkspaces().contains(n)) continue;
        auto* a = new QAction(n, workspaceMenu_);
        a->setData(n);
        a->setCheckable(true);
        connect(a, &QAction::triggered, this, [this, n] { applyWorkspace(n); });
        workspaceMenu_->insertAction(workspaceCustomEnd_, a);
        workspaceGroup_->addAction(a);
        workspaceActions_.push_back(a);
        deleteWorkspaceMenu_->addAction(n, this, [this, n] { deleteWorkspace(n); });
    }
    deleteWorkspaceMenu_->setEnabled(!deleteWorkspaceMenu_->isEmpty());
    for (QAction* a : workspaceActions_) a->setChecked(a->data().toString() == workspace_);
    syncingWorkspace_ = false;
}

void MainWindow::restoreLayout() {
    QSettings s = appSettings();
    if (s.contains("window/geometry")) restoreGeometry(s.value("window/geometry").toByteArray());
    // Left as it was (mirrored when the language now reads the other way).
    if (s.contains("window/state") && restoreState(s.value("window/state").toByteArray(), 1) &&
        s.value("window/rightToLeft", false).toBool() != isRightToLeft())
        mirrorWhenShown_ = true;
    const QString ws = s.value("window/workspace").toString();
    if (workspaces().contains(ws)) workspace_ = ws;  // laid out as it was left, by the state above
    syncWorkspaceUi();
}

// ---------------------------------------------------------------------------
// Actions & menus

void MainWindow::buildActions() {}

void MainWindow::applyHdrViewer() {
    const bool on = hdrViewer_ && hdrViewer_->isChecked();
    if (multiviewer_) multiviewer_->setHdrViewer(on);  // (its focused tile)
    for (MonitorPanel* m : {sourcePanel_, programPanel_}) {
        if (!m) continue;
        m->setHdrViewer(on);
        if (hdrWired_) continue;
        // Asked for and not possible here (an SDR display, no GPU device): said once, in the status bar.
        connect(m->viewer(), &ViewerWidget::hdrChanged, this, &MainWindow::updateHdrShownAs);
        connect(m->viewer(), &ViewerWidget::hdrChanged, this, [this, m] {
            if (hdrMessageShown_ || !m->viewer()->hdrViewer() || m->viewer()->hdrStatus().isEmpty()) return;
            hdrMessageShown_ = true;
            state_->message(tr("HDR Viewer: %1; HDR is shown tone mapped to SDR").arg(m->viewer()->hdrStatus()), 6000);
        });
    }
    hdrWired_ = true;
    updateHdrShownAs();
}

void MainWindow::updateHdrShownAs() {
    QAction* shownAs = findChild<QAction*>(QStringLiteral("hdrShownAs"));
    if (!shownAs) return;
    // The monitor showing HDR (the Program monitor first), else what the Program monitor says.
    QString text;
    for (MonitorPanel* m : {programPanel_, sourcePanel_})
        if (m && text.isEmpty() && m->viewer()->hdrShowing()) text = m->viewer()->hdrShownAs();
    if (text.isEmpty() && programPanel_) text = programPanel_->viewer()->hdrShownAs();
    shownAs->setText(text);
    shownAs->setVisible(!text.isEmpty());
}

void MainWindow::buildMenus() {
    // Menus and commands are made from their names as written (QT_TR_NOOP), which name them for shortcuts in every
    // language; they show translated.
    auto menuIn = [](auto* parent, const char* title) {
        QMenu* m = parent->addMenu(tr(title));
        m->setProperty("sourceTitle", QString::fromUtf8(title));
        return m;
    };
    struct Name {
        Name(const char* text) : shown(tr(text)), source(QString::fromUtf8(text)) {}
        Name(QString shown, QString source) : shown(std::move(shown)), source(std::move(source)) {}
        QString shown, source;
    };
    auto add = [this](QMenu* menu, const Name& text, const QKeySequence& key, auto fn) {
        QAction* a = menu->addAction(text.shown);
        if (!key.isEmpty()) a->setShortcut(key);
        a->setShortcutContext(Qt::WindowShortcut);
        // (noted first, so a command that crashes is the last in the report: its keymap id only, never its text)
        connect(a, &QAction::triggered, this, [a] { crash::noteCommand(keymap::idOf(a)); });
        connect(a, &QAction::triggered, this, fn);
        addAction(a);  // keep shortcuts alive even when menus are hidden
        keymap::registerAction(a, menu->property("sourceTitle").toString(), text.source);  // its key can be changed (Keyboard Shortcuts)
        return a;
    };
    auto withSeq = [this](auto fn) {
        return [this, fn] {
            if (state_->sequence()) fn();
        };
    };

    // ---- File
    QMenu* file = menuIn(menuBar(), QT_TR_NOOP("&File"));
    add(file, QT_TR_NOOP("&New Project"), QKeySequence::New, [this] { newProject(); });
    add(file, QT_TR_NOOP("New Project from &Template…"), QKeySequence(), [this] { newProjectFromTemplateDialog(); })
        ->setObjectName(QStringLiteral("newProjectFromTemplate"));
    add(file, QT_TR_NOOP("&Open Project…"), QKeySequence::Open, [this] { openDialog(); });
    recentMenu_ = menuIn(file, QT_TR_NOOP("Open &Recent"));
    rebuildRecentMenu();
    add(file, QT_TR_NOOP("&Save"), QKeySequence::Save, [this] { startSave(); });
    add(file, QT_TR_NOOP("Save &As…"), QKeySequence("Ctrl+Shift+S"), [this] { startSaveAs(); });
    add(file, QT_TR_NOOP("Save Project as Template…"), QKeySequence(), [this] { saveAsTemplateDialog(false); })
        ->setObjectName(QStringLiteral("saveProjectAsTemplate"));
    add(file, QT_TR_NOOP("Open the Sample Project"), QKeySequence(), [this] { openSampleProject(); })
        ->setObjectName(QStringLiteral("openSampleProject"));
    add(file, QT_TR_NOOP("Open Auto-Save S&napshot…"), QKeySequence(), [this] { openSnapshot(); });
    add(file, QT_TR_NOOP("Project History…"), QKeySequence(), [this] {
        if (!state_->finishSaving()) return;  // (its versions are listed once they are written)
        ProjectHistoryDialog dlg(state_, recovery_, this);
        dlg.exec();
    })->setObjectName(QStringLiteral("projectHistory"));
    file->addSeparator();
    add(file, QT_TR_NOOP("&Import Media…"), QKeySequence("Ctrl+I"), [this] { bin_->importDialog(); });
    add(file, QT_TR_NOOP("Import Image Sequence…"), QKeySequence(), [this] { bin_->importImageSequenceDialog(); })->setObjectName(QStringLiteral("importImageSequence"));
    add(file, QT_TR_NOOP("Watch Folders…"), QKeySequence(), [this] { watchFoldersDialog(); })->setObjectName(QStringLiteral("watchFolders"));
    add(file, QT_TR_NOOP("Encode Folders…"), QKeySequence(), [this] { showEncodeFoldersDialog(this, state_); })->setObjectName(QStringLiteral("encodeFolders"));
    add(file, QT_TR_NOOP("&Export Media…"), QKeySequence("Ctrl+M"), [this] { if (goOnWithNewer()) exportMedia(); });
    add(file, QT_TR_NOOP("Export &Versions…"), QKeySequence(), [this] { if (goOnWithNewer()) exportVersionsDialog(); })->setObjectName(QStringLiteral("exportVersions"));
    add(file, QT_TR_NOOP("Export for Re&view…"), QKeySequence(), [this] { if (goOnWithNewer()) exportForReviewDialog(); })->setObjectName(QStringLiteral("exportForReview"));
    add(file, QT_TR_NOOP("Export &DCP (Digital Cinema)…"), QKeySequence(), [this] { if (goOnWithNewer()) exportDcpDialog(); })->setObjectName(QStringLiteral("exportDcp"));
    add(file, QT_TR_NOOP("Make &KDMs…"), QKeySequence(), [this] { makeKdmsDialog(); })->setObjectName(QStringLiteral("makeKdms"));
    add(file, QT_TR_NOOP("Export &IMF Master…"), QKeySequence(), [this] { if (goOnWithNewer()) exportImfDialog(); })->setObjectName(QStringLiteral("exportImf"));
    add(file, QT_TR_NOOP("Export Immersive Master (&ADM BWF)…"), QKeySequence(), [this] { if (goOnWithNewer()) exportAdmDialog(); })
        ->setObjectName(QStringLiteral("exportAdm"));
    add(file, QT_TR_NOOP("Export Immersive Audio (&IAMF)…"), QKeySequence(), [this] { if (goOnWithNewer()) exportIamfDialog(); })
        ->setObjectName(QStringLiteral("exportIamf"));
    add(file, QT_TR_NOOP("Export &Streaming Package (HLS, DASH)…"), QKeySequence(), [this] { if (goOnWithNewer()) exportStreamingDialog(); })
        ->setObjectName(QStringLiteral("exportStreaming"));
    add(file, QT_TR_NOOP("Watch Remote Review…"), QKeySequence(), [this] {
        auto* w = new ReviewViewerWindow(this);
        w->show();
    })->setObjectName(QStringLiteral("watchRemoteReview"));
    add(file, QT_TR_NOOP("Import Review Notes…"), QKeySequence(), [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import Review Notes"), appSettings().value(QStringLiteral("export/lastDirectory")).toString(),
                                                          tr("Review notes (*.json);;Marker lists (*.csv *.txt *.tsv)"));
        if (!path.isEmpty()) importMarkers(path);
    })->setObjectName(QStringLiteral("importReviewNotes"));
    add(file, QT_TR_NOOP("Project &Manager…"), QKeySequence(), [this] {
        if (!goOnWithNewer()) return;
        ProjectManagerDialog dlg(state_, this);
        if (dlg.exec() == QDialog::Accepted) runProjectManager(dlg.options());
    })->setObjectName(QStringLiteral("projectManager"));
    add(file, QT_TR_NOOP("Save a Copy for Another Editor…"), QKeySequence(), [this] {
        QString path = exportFileName(state_, this, tr("Save a Copy for Another Editor"),
                                      appSettings().value("lastProjectDir").toString() + "/" +
                                          QString::fromStdString(state_->project().name) + " copy.montage",
                                      tr("Montage projects (*.montage)"));
        if (path.isEmpty()) return;
        if (!path.endsWith(".montage")) path += ".montage";
        saveCopyForAnotherEditor(path);
    })->setObjectName(QStringLiteral("saveCopyForEditor"));
    add(file, QT_TR_NOOP("Mer&ge Project…"), QKeySequence(), [this] { mergeProjectDialog(); })->setObjectName(QStringLiteral("mergeProject"));
    {
        QMenu* prod = menuIn(file, QT_TR_NOOP("Productio&n"));
        add(prod, QT_TR_NOOP("&New Production…"), QKeySequence(), [this] {
            const QString folder = QFileDialog::getExistingDirectory(this, tr("New Production: Choose or Make Its Folder (on the Shared Drive)"),
                                                                     appSettings().value("lastProjectDir").toString());
            if (folder.isEmpty()) return;
            bool ok = false;
            const QString name = QInputDialog::getText(this, tr("New Production"), tr("Name:"), QLineEdit::Normal, QDir(folder).dirName(), &ok);
            if (ok) openProduction(folder, true, name);
        })->setObjectName(QStringLiteral("newProduction"));
        add(prod, QT_TR_NOOP("&Open Production…"), QKeySequence(), [this] {
            const QString folder = QFileDialog::getExistingDirectory(this, tr("Open Production"), appSettings().value("lastProjectDir").toString());
            if (folder.isEmpty()) return;
            if (!isProduction(folder.toStdString()) &&
                QMessageBox::question(this, tr("Open Production"), tr("%1 is not a production yet. Make it one?").arg(QDir::toNativeSeparators(folder))) !=
                    QMessageBox::Yes)
                return;
            openProduction(folder, true);
        })->setObjectName(QStringLiteral("openProduction"));
        add(prod, QT_TR_NOOP("&Import from Project…"), QKeySequence(), [this] { importFromProjectDialog(); })->setObjectName(QStringLiteral("importFromProject"));
        takeEdit_ = add(file, QT_TR_NOOP("&Edit Project (Take the Lock)"), QKeySequence(), [this] { takeEditInteractive(); });
        takeEdit_->setObjectName(QStringLiteral("takeEdit"));
        takeEdit_->setEnabled(false);
        connect(state_, &EditorState::lockStateChanged, this, [this] {
            updateTitle();
            takeEdit_->setEnabled(state_->canTakeEdit());
        });
    }
    add(file, QT_TR_NOOP("&Capture…"), QKeySequence(), [this] {
        CaptureDialog* d = captureDialog();
        d->show();
        d->raise();
        d->activateWindow();
    })->setObjectName(QStringLiteral("capture"));
    add(file, QT_TR_NOOP("&Tethered Capture…"), QKeySequence(), [this] {
        TetherDialog* d = tetherDialogOf(this, state_);
        d->show();
        d->raise();
        d->activateWindow();
    })->setObjectName(QStringLiteral("tetheredCapture"));
    // While File > Capture packages its feed live: an ad break (the dialog's length) or a chapter from the next
    // picture, from a key, OSC's /montage/command/file/... or a control surface's F5 and F6.
    for (const bool cue : {true, false})
        add(file, cue ? Name(QT_TR_NOOP("Live Ad &Break")) : Name(QT_TR_NOOP("Live C&hapter")), QKeySequence(), [this, cue] {
            QString why;
            if (!(capture_ && (cue ? capture_->liveCue(-1, &why) : capture_->liveChapter(QString(), &why))))
                statusBar()->showMessage(why.isEmpty() ? tr("No live package is being made") : why, 4000);
            else
                statusBar()->showMessage(cue ? tr("Ad break placed") : tr("Chapter placed"), 2000);
        })->setObjectName(cue ? QStringLiteral("liveAdBreak") : QStringLiteral("liveChapter"));
    add(file, QT_TR_NOOP("&Multiviewer…"), QKeySequence(), [this] {
        Multiviewer* m = multiviewer();
        m->show();
        m->raise();
        m->activateWindow();
    })->setObjectName(QStringLiteral("multiviewerWindow"));
    add(file, QT_TR_NOOP("&Deck Control…"), QKeySequence(), [this] {
        if (!deckDialog_) deckDialog_ = new DeckDialog(deckControl_, state_, this);
        deckDialog_->show();
        deckDialog_->raise();
        deckDialog_->activateWindow();
    })->setObjectName(QStringLiteral("deckControl"));
    add(file, QT_TR_NOOP("&Offload Card…"), QKeySequence(), [this] {
        OffloadDialog dlg(state_, this);
        dlg.exec();
    })->setObjectName(QStringLiteral("offloadCard"));
    add(file, QT_TR_NOOP("Verify Media &Hash List…"), QKeySequence(), [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("Verify a Folder Against Its ASC MHL Hash List"));
        if (folder.isEmpty()) return;
        QString report;
        const MhlVerifyResult v = verifyMhlWithProgress(this, folder, false, &report);
        QMessageBox box(v.ok ? QMessageBox::Information : QMessageBox::Warning, tr("Verify Media Hash List"), report, QMessageBox::Close, this);
        QPushButton* record = v.error.isEmpty() ? box.addButton(tr("Record a Generation"), QMessageBox::ActionRole) : nullptr;
        box.exec();
        if (record && box.clickedButton() == record) {
            verifyMhlWithProgress(this, folder, true, &report);
            QMessageBox::information(this, tr("Verify Media Hash List"), report);
        }
    })->setObjectName(QStringLiteral("verifyMhl"));
    add(file, QT_TR_NOOP("&Link Media…"), QKeySequence(), [this] { showLinkMedia(); })->setObjectName(QStringLiteral("linkMediaAction"));
    add(file, QT_TR_NOOP("Export &Frame…"), QKeySequence("Ctrl+Shift+E"), [this] { if (goOnWithNewer()) exportFrame(); });
    add(file, QT_TR_NOOP("Export &VFX Pulls…"), QKeySequence(), [this] { if (goOnWithNewer()) vfxPullDialog(); })->setObjectName(QStringLiteral("vfxPulls"));
    add(file, QT_TR_NOOP("VFX Shots…"), QKeySequence(), [this] { showVfxShots(); })->setObjectName(QStringLiteral("vfxShots"));
    add(file, QT_TR_NOOP("&Import Timeline (FCP XML, FCPXML, OTIO, EDL, AAF, bin)…"), QKeySequence(), [this] { importTimeline(); });
    add(file, QT_TR_NOOP("Import IMF &Package…"), QKeySequence(), [this] { importImfPackage(); })->setObjectName(QStringLiteral("importImf"));
    add(file, QT_TR_NOOP("Import Media Composer &Bin…"), QKeySequence(), [this] {
        QSettings st = appSettings();
        const QString path = QFileDialog::getOpenFileName(this, tr("Import Media Composer Bin"), st.value("lastImportTimelineDir").toString(),
                                                          tr("Media Composer bins (*.avb)"));
        if (!path.isEmpty()) importTimelineFrom(path);
    })->setObjectName(QStringLiteral("importAvidBin"));
    add(file, QT_TR_NOOP("Import A&LE (Avid Log Exchange)…"), QKeySequence(), [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import ALE"), QString(), tr("Avid Log Exchange (*.ale *.ALE);;All files (*)"));
        if (!path.isEmpty()) importAle(path);
    })->setObjectName(QStringLiteral("importAle"));
    add(file, QT_TR_NOOP("Export ALE…"), QKeySequence(), [this] {
        const QString path = exportFileName(state_, this, tr("Export ALE"), QString(), tr("Avid Log Exchange (*.ale)"));
        if (!path.isEmpty()) exportAle(path.endsWith(QLatin1String(".ale"), Qt::CaseInsensitive) ? path : path + QStringLiteral(".ale"));
    })->setObjectName(QStringLiteral("exportAle"));
    add(file, QT_TR_NOOP("Import FDL (Framing Decision List)…"), QKeySequence(), [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import FDL"), QString(), tr("ASC Framing Decision Lists (*.fdl *.json);;All files (*)"));
        if (!path.isEmpty()) importFdl(path);
    })->setObjectName(QStringLiteral("importFdl"));
    add(file, QT_TR_NOOP("Export FDL…"), QKeySequence(), [this] {
        const QString path = exportFileName(state_, this, tr("Export FDL"), QString(), tr("ASC Framing Decision Lists (*.fdl)"));
        if (!path.isEmpty()) exportFdl(path.endsWith(QLatin1String(".fdl"), Qt::CaseInsensitive) ? path : path + QStringLiteral(".fdl"));
    })->setObjectName(QStringLiteral("exportFdl"));
    add(file, QT_TR_NOOP("Export Final Cut Pro &7 XML…"), QKeySequence(), [this] { if (goOnWithNewer()) exportInterchange(Interchange::Fcp7Xml); });
    add(file, QT_TR_NOOP("Export &FCPXML…"), QKeySequence(), [this] { if (goOnWithNewer()) exportInterchange(Interchange::FcpXml); });
    add(file, QT_TR_NOOP("Export E&DL (CMX 3600)…"), QKeySequence(), [this] { if (goOnWithNewer()) exportInterchange(Interchange::Edl); });
    add(file, QT_TR_NOOP("Export &OpenTimelineIO…"), QKeySequence(), [this] { if (goOnWithNewer()) exportInterchange(Interchange::Otio); });
    add(file, QT_TR_NOOP("Export &AAF…"), QKeySequence(), [this] { if (goOnWithNewer()) exportAafDialog(); })
        ->setObjectName(QStringLiteral("exportAaf"));
    add(file, QT_TR_NOOP("Export AAF, Sound Only…"), QKeySequence(), [this] { if (goOnWithNewer()) exportAafDialog(false); })
        ->setObjectName(QStringLiteral("exportAafSound"));
    add(file, QT_TR_NOOP("Export AAF with Media…"), QKeySequence(), [this] { if (goOnWithNewer()) exportAafWithMediaDialog(); })
        ->setObjectName(QStringLiteral("exportAafAvid"));
    add(file, QT_TR_NOOP("Export DAW Session…"), QKeySequence(), [this] {
        // The sequence's sound as an open DAW session (DAWproject): its tracks, clips with fades and gains, markers.
        const Sequence* sq = state_->sequence();
        if (!sq) return;
        if (!goOnWithNewer()) return;
        QSettings st = appSettings();
        QString path = exportFileName(state_, this, tr("Export DAW Session"),
                                      st.value("lastExportDir").toString() + "/" + QString::fromStdString(sq->name) + ".dawproject",
                                      tr("DAW sessions (*.dawproject)"));
        if (path.isEmpty()) return;
        if (!path.endsWith(QLatin1String(".dawproject"), Qt::CaseInsensitive)) path += QStringLiteral(".dawproject");
        st.setValue("lastExportDir", QFileInfo(path).absolutePath());
        DawExportResult res;
        std::string err;
        if (!exportDawProject(state_->project(), *sq, path.toStdString(), &res, &err)) {
            QMessageBox::warning(this, tr("Export DAW Session"), QString::fromStdString(err));
            return;
        }
        QStringList notes;
        for (const std::string& w : res.warnings) notes << QString::fromStdString(w);
        if (!notes.isEmpty()) QMessageBox::information(this, tr("Export DAW Session"), notes.join('\n'));
        statusBar()->showMessage(tr("Exported %n clip(s) to %1", "", res.clips).arg(QFileInfo(path).fileName()), 10000);
    })->setObjectName(QStringLiteral("exportDawSession"));
    add(file, QT_TR_NOOP("Update Sequence from DAW Session…"), QKeySequence(), [this] {
        // A session written from this sequence and edited in a DAW: its moves, trims, gains, pans, fades and markers
        // taken back onto the sequence, in one undo step.
        if (!state_->sequence()) return;
        QSettings st = appSettings();
        const QString path = QFileDialog::getOpenFileName(this, tr("Update Sequence from DAW Session"), st.value("lastImportTimelineDir").toString(),
                                                          tr("DAW sessions (*.dawproject)"));
        if (path.isEmpty()) return;
        st.setValue("lastImportTimelineDir", QFileInfo(path).absolutePath());
        const MediaProber prober = [](const std::string& f, MediaItem& m) { return probeMedia(f, m, nullptr); };
        DawUpdateResult r;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        state_->edit(tr("Update from DAW Session"), [&](Project& p, Sequence& s) {
            r = updateFromDawProject(p, s, path.toStdString(), prober);
            return r.ok && r.changed();
        });
        QApplication::restoreOverrideCursor();
        if (!r.ok) {
            QMessageBox::warning(this, tr("Update Sequence from DAW Session"), QString::fromStdString(r.error));
            return;
        }
        QStringList notes;
        for (const std::string& w : r.warnings) notes << QString::fromStdString(w);
        if (!notes.isEmpty()) QMessageBox::information(this, tr("Update Sequence from DAW Session"), notes.join('\n'));
        statusBar()->showMessage(r.changed() ? tr("Updated from %1: %2 moved, %3 trimmed, %4 gain(s), %5 pan(s), %6 fade(s), %7 added, %8 removed")
                                                   .arg(QFileInfo(path).fileName())
                                                   .arg(r.moved).arg(r.trimmed).arg(r.gains).arg(r.pans).arg(r.fades).arg(r.added).arg(r.removed)
                                             : tr("%1 has no changes for this sequence").arg(QFileInfo(path).fileName()),
                                 10000);
    })->setObjectName(QStringLiteral("updateFromDawSession"));
    add(file, QT_TR_NOOP("Export Film &Lists…"), QKeySequence(), [this] {
        // Cut, optical, dupe and pull lists, and (from an earlier version picked here) the change list.
        if (!goOnWithNewer()) return;
        const Sequence* now = state_->sequence();
        if (!now) return;
        QStringList names{tr("(no change list)")};
        std::vector<Id> ids{0};
        for (const Sequence& sq : state_->project().sequences)
            if (sq.id != now->id && !sq.multicam) {
                QString name = QString::fromStdString(sq.name);
                for (int n = 2; names.contains(name); ++n) name = QStringLiteral("%1 (%2)").arg(QString::fromStdString(sq.name)).arg(n);
                names << name;
                ids.push_back(sq.id);
            }
        bool ok = true;
        const QString pick = ids.size() < 2 ? names[0]
                                            : QInputDialog::getItem(this, tr("Export Film Lists"),
                                                                    tr("Change list from an earlier version of %1:").arg(QString::fromStdString(now->name)),
                                                                    names, 0, false, &ok);
        if (!ok) return;
        QString filter;
        QString path = exportFileName(state_, this, tr("Export Film Lists"), QString::fromStdString(now->name),
                                      tr("Text (*.txt);;CSV (*.csv);;PDF (*.pdf)"), &filter);
        if (path.isEmpty()) return;
        const QString ext = filter.contains(QLatin1String("csv")) ? QStringLiteral("csv") : filter.contains(QLatin1String("pdf")) ? QStringLiteral("pdf") : QStringLiteral("txt");
        const QString suffix = QFileInfo(path).suffix().toLower();
        if (suffix != QLatin1String("txt") && suffix != QLatin1String("csv") && suffix != QLatin1String("pdf")) path += QLatin1Char('.') + ext;
        exportFilmLists(path, ids[size_t(std::max<qsizetype>(0, names.indexOf(pick)))]);
    })->setObjectName(QStringLiteral("exportFilmLists"));
    {
        QMenu* paperwork = menuIn(file, QT_TR_NOOP("Export Pape&rwork"));
        paperwork->setObjectName(QStringLiteral("exportPaperworkMenu"));
        const std::vector<std::pair<QString, const char*>> lists{{QStringLiteral("cue_sheet"), QT_TR_NOOP("&Music Cue Sheet…")},
                                                                {QStringLiteral("dialogue_list"), QT_TR_NOOP("&Dialogue List…")},
                                                                {QStringLiteral("as_broadcast"), QT_TR_NOOP("&As-Broadcast Script…")},
                                                                {QStringLiteral("ccsl"), QT_TR_NOOP("&CCSL (Continuity and Spotting List)…")}};
        for (const auto& [id, label] : lists)
            add(paperwork, label, QKeySequence(), [this, id] { exportPaperworkDialog(id); })
                ->setObjectName(QStringLiteral("exportPaperwork_") + id);
    }
    file->addSeparator();
    add(file, QT_TR_NOOP("&Quit"), QKeySequence::Quit, [this] { close(); });

    // ---- Edit
    QMenu* editM = menuIn(menuBar(), QT_TR_NOOP("&Edit"));
    undo_ = add(editM, QT_TR_NOOP("&Undo"), QKeySequence::Undo, [this] { state_->undo(); });
    redo_ = add(editM, QT_TR_NOOP("&Redo"), QKeySequence("Ctrl+Shift+Z"), [this] { state_->redo(); });
    redo_->setShortcuts({QKeySequence("Ctrl+Shift+Z"), QKeySequence("Ctrl+Y")});
    editM->addSeparator();
    QAction* cut = add(editM, QT_TR_NOOP("Cu&t"), QKeySequence::Cut, [this] { copySelection(true); });
    QAction* copy = add(editM, QT_TR_NOOP("&Copy"), QKeySequence::Copy, [this] { copySelection(false); });
    QAction* pasteA = add(editM, QT_TR_NOOP("&Paste"), QKeySequence::Paste, [this] { paste(false); });
    add(editM, QT_TR_NOOP("Paste &Insert"), QKeySequence("Ctrl+Shift+V"), [this] { paste(true); });
    add(editM, QT_TR_NOOP("Paste A&ttributes…"), QKeySequence("Ctrl+Alt+V"), [this] {
        if (const unsigned what = askAttributes(tr("Paste Attributes"), false)) pasteAttributes(what);
    })->setObjectName(QStringLiteral("pasteAttributes"));
    add(editM, QT_TR_NOOP("Remove Attributes…"), QKeySequence(), [this] {
        if (const unsigned what = askAttributes(tr("Remove Attributes"), true)) removeAttributes(what);
    })->setObjectName(QStringLiteral("removeAttributes"));
    QAction* dup = add(editM, QT_TR_NOOP("D&uplicate"), QKeySequence("Ctrl+Alt+D"), [this] {
        auto sel = state_->selectedClips();
        FrameTime at = state_->playhead();
        state_->apply(tr("Duplicate"), [sel, at](Project& p, Sequence& s) { return edit::duplicateClips(p, s, sel, at); });
    });
    editM->addSeparator();
    QAction* del = add(editM, QT_TR_NOOP("&Delete (Lift)"), QKeySequence::Delete, [this] { deleteSelection(false); });
    del->setShortcuts({QKeySequence::Delete, QKeySequence(Qt::Key_Backspace)});
    QAction* rdel = add(editM, QT_TR_NOOP("&Ripple Delete"), QKeySequence("Shift+Delete"), [this] { deleteSelection(true); });
    rdel->setShortcuts({QKeySequence("Shift+Delete"), QKeySequence("Shift+Backspace")});
    add(editM, QT_TR_NOOP("Delete &Gaps"), QKeySequence(), [this] { deleteGaps(); })->setObjectName(QStringLiteral("deleteGaps"));
    editM->addSeparator();
    add(editM, QT_TR_NOOP("Select &All"), QKeySequence::SelectAll, withSeq([this] {
            std::vector<Id> all;
            for (TrackRef r : allTracks(*state_->sequence()))
                for (const auto& c : trackAt(*state_->sequence(), r)->clips) all.push_back(c.id);
            state_->setSelection(all, false);
        }));
    add(editM, QT_TR_NOOP("Dese&lect All"), QKeySequence("Ctrl+Shift+A"), [this] { state_->clearSelection(); });
    QAction* link = add(editM, QT_TR_NOOP("&Link"), QKeySequence("Ctrl+L"), [this] {
        auto sel = state_->selectedClips();
        state_->apply(tr("Link"), [sel](Project& p, Sequence& s) { return edit::linkClips(p, s, sel); });
    });
    QAction* unlink = add(editM, QT_TR_NOOP("U&nlink"), QKeySequence("Ctrl+Shift+L"), [this] {
        auto sel = state_->selectedClips();
        state_->apply(tr("Unlink"), [sel](Project&, Sequence& s) { return edit::unlinkClips(s, sel); });
    });
    QAction* enable = add(editM, QT_TR_NOOP("&Enable / Disable"), QKeySequence("Shift+E"), [this] {
        auto sel = state_->selectedClips();
        state_->edit(tr("Enable / Disable"), [sel](Project&, Sequence& s) {
            bool any = false;
            for (Id id : sel)
                if (Clip* c = edit::clipById(s, id)) {
                    c->enabled = !c->enabled;
                    any = true;
                }
            return any;
        });
    });
    // Spelling: as you type in captions and titles, and the dictionary for titles.
    editM->addSeparator();
    QMenu* spellM = menuIn(editM, QT_TR_NOOP("Spe&lling"));
    spellM->setObjectName(QStringLiteral("spellingMenu"));
    QAction* asYouType = spellM->addAction(tr("Check Spelling as You Type"));
    asYouType->setObjectName(QStringLiteral("checkSpelling"));
    asYouType->setCheckable(true);
    asYouType->setChecked(spellCheckingOn());
    connect(asYouType, &QAction::toggled, this, [this](bool on) {
        setSpellCheckingOn(on);
        emit state_->projectChanged();  // marks redrawn
    });
    spellM->addSeparator();
    auto* dictionaries = new QActionGroup(spellM);
    for (const auto& [id, name] : {std::pair{"en-US", tr("English (US)")}, std::pair{"en-GB", tr("English (UK)")}}) {
        QAction* a = spellM->addAction(name);
        a->setObjectName(QStringLiteral("spelling-%1").arg(QLatin1String(id)));
        a->setCheckable(true);
        a->setChecked(titleSpellingLanguage() == QLatin1String(id));
        a->setToolTip(tr("The dictionary for titles; captions use their track's language"));
        dictionaries->addAction(a);
        const QString lang = QLatin1String(id);
        connect(a, &QAction::triggered, this, [this, lang] {
            setTitleSpellingLanguage(lang);
            emit state_->projectChanged();
        });
    }
    editM->addSeparator();
    add(editM, QT_TR_NOOP("Control &Surface…"), QKeySequence(), [this] { controlSurfaceDialog(); })->setObjectName(QStringLiteral("controlSurface"));
    {
        // MIDI Learn: on, a control moved and a parameter clicked are mapped together.
        QAction* learn = add(editM, QT_TR_NOOP("MIDI &Learn"), QKeySequence(), [this](bool on) {
            midiLearn_->setLearning(on);
            if (on && !midiLearn_->isConnected()) midiLearn_->openDialog(this);
        });
        learn->setObjectName(QStringLiteral("midiLearn"));
        learn->setCheckable(true);
        connect(midiLearn_, &MidiLearn::learningChanged, learn, [learn](bool on) {
            const QSignalBlocker block(learn);
            learn->setChecked(on);
        });
        add(editM, QT_TR_NOOP("MIDI &Map…"), QKeySequence(), [this] { midiLearn_->openDialog(this); })
            ->setObjectName(QStringLiteral("midiMap"));
    }
    editM->addSeparator();
    // (the platform's own key, less one Montage gives another command: KDE's Ctrl+Shift+comma is Swap with Previous Clip)
    QList<QKeySequence> preferencesKeys = QKeySequence::keyBindings(QKeySequence::Preferences);
    preferencesKeys.removeAll(QKeySequence(QStringLiteral("Ctrl+Shift+,")));
    QAction* preferences = add(editM, QT_TR_NOOP("Pre&ferences…"), preferencesKeys.value(0), [this] { PreferencesDialog::open(this); });
    if (preferencesKeys.size() > 1) preferences->setShortcuts(preferencesKeys);
    preferences->setObjectName(QStringLiteral("preferences"));
    preferences->setMenuRole(QAction::PreferencesRole);  // (the application menu's on macOS)

    // ---- Clip
    QMenu* clipM = menuIn(menuBar(), QT_TR_NOOP("&Clip"));
    QAction* speed = add(clipM, QT_TR_NOOP("&Speed / Duration…"), QKeySequence("Ctrl+R"), [this] { speedDialog(); });
    add(clipM, QT_TR_NOOP("Frame with FDL Template…"), QKeySequence(), [this] { fdlFramingDialog(); })->setObjectName(QStringLiteral("fdlFraming"));
    add(clipM, QT_TR_NOOP("Add &Edit"), QKeySequence("Ctrl+K"), [this] { addEdit(false); });
    add(clipM, QT_TR_NOOP("Add Edit to &All Tracks"), QKeySequence("Ctrl+Shift+K"), [this] { addEdit(true); });
    QAction* trans = add(clipM, QT_TR_NOOP("Apply Default &Transition"), QKeySequence("Ctrl+D"), [this] { addDefaultTransition(false); });
    add(clipM, QT_TR_NOOP("Apply Default Audio &Crossfade"), QKeySequence("Ctrl+Shift+D"), [this] { addDefaultTransition(true); });
    add(clipM, QT_TR_NOOP("Apply Default Transitions to Selection"), QKeySequence("Shift+D"), [this] { addTransitionsToSelection(); })
        ->setObjectName(QStringLiteral("transitionsToSelection"));
    QAction* nest = add(clipM, QT_TR_NOOP("&Nest (Compound Clip)…"), QKeySequence(), [this] {
        auto sel = state_->selectedClips();
        if (sel.empty()) return;
        bool ok = false;
        QString name = QInputDialog::getText(this, tr("Nest"), tr("Compound clip name:"), QLineEdit::Normal, tr("Nested Sequence"), &ok);
        if (!ok || name.isEmpty()) return;
        state_->apply(tr("Nest"), [sel, name](Project& p, Sequence& s) { return edit::makeCompound(p, s, sel, name.toStdString()); });
    });
    add(clipM, QT_TR_NOOP("Nest In to Out…"), QKeySequence(), [this] {
        const Sequence* s = state_->sequence();
        if (!s || s->inPoint < 0 || s->outPoint < 0) {
            state_->message(tr("Mark In and Out on the timeline first"));
            return;
        }
        bool ok = false;
        // What a locked track will do is said before anything is cut.
        QString label = tr("Compound clip name:");
        QStringList locked;
        for (TrackRef r : edit::nestRangeStays(*s, s->inPoint, s->outPoint + 1, allTracks(*s)))
            locked << (r.kind == TrackKind::Video ? QStringLiteral("V%1") : QStringLiteral("A%1")).arg(r.index + 1);
        if (!locked.isEmpty())
            label = tr("Locked tracks keep their clips between In and Out where they are, outside the nested clip: %1.").arg(locked.join(QStringLiteral(", "))) +
                    QStringLiteral("\n\n") + label;
        const QString name = QInputDialog::getText(this, tr("Nest In to Out"), label, QLineEdit::Normal, tr("Nested Sequence"), &ok);
        if (ok && !name.isEmpty()) nestInToOut(name);
    })->setObjectName(QStringLiteral("nestInToOut"));
    add(clipM, QT_TR_NOOP("Detect &Scene Cuts"), QKeySequence(), [this] { detectScenes(); });
    add(clipM, QT_TR_NOOP("Export &LUT from Grade…"), QKeySequence(), [this] {
        if (!clipForCommand()) {
            statusBar()->showMessage(tr("Select a graded clip under the playhead to export its LUT"), 5000);
            return;
        }
        const QString path = exportFileName(state_, this, tr("Export LUT"), QString(), tr("LUT files (*.cube)"));
        if (!path.isEmpty()) exportClipLut(path.endsWith(QLatin1String(".cube"), Qt::CaseInsensitive) ? path : path + QStringLiteral(".cube"));
    })->setObjectName(QStringLiteral("exportLut"));
    add(clipM, QT_TR_NOOP("Rebuild LUT as &Grade…"), QKeySequence(), [this] {
        const Clip* c = clipForCommand();
        if (!c || std::none_of(c->effects.begin(), c->effects.end(), [](const Effect& e) { return e.type == "lut"; })) {
            statusBar()->showMessage(tr("Select a clip with a LUT effect under the playhead to rebuild it as a grade"), 5000);
            return;
        }
        const QString path = QFileDialog::getSaveFileName(this, tr("Save the Residual LUT"), QString(), tr("LUT files (*.cube)"));
        if (path.isEmpty()) return;
        rebuildLutAsGrade(path.endsWith(QLatin1String(".cube"), Qt::CaseInsensitive) ? path : path + QStringLiteral(".cube"));
    })->setObjectName(QStringLiteral("lutToGrade"));
    add(clipM, QT_TR_NOOP("Measure &Grain"), QKeySequence(), [this] { measureGrainAsPreset(); })->setObjectName(QStringLiteral("measureGrain"));
    add(clipM, QT_TR_NOOP("Save Grain Profile…"), QKeySequence(), [this] { saveGrainProfile(); })->setObjectName(QStringLiteral("saveGrainProfile"));
    add(clipM, QT_TR_NOOP("Import CDL…"), QKeySequence(), [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import CDL"), QString(), tr("ASC CDL (*.cdl *.cc *.ccc);;All files (*)"));
        if (!path.isEmpty()) importCdl(path);
    })->setObjectName(QStringLiteral("importCdl"));
    add(clipM, QT_TR_NOOP("Export CDL…"), QKeySequence(), [this] {
        QString filter;
        const QString path = exportFileName(state_, this, tr("Export CDL"), QString(),
                                            tr("Color Decision List (*.cdl);;Color Correction (*.cc);;Color Correction Collection (*.ccc)"), &filter);
        if (path.isEmpty()) return;
        const QString ext = QFileInfo(path).suffix().toLower();
        const QString want = filter.contains("*.ccc") ? "ccc" : filter.contains("*.cc") ? "cc" : "cdl";
        exportCdl(ext == "cdl" || ext == "cc" || ext == "ccc" ? path : path + "." + want);
    })->setObjectName(QStringLiteral("exportCdl"));
    add(clipM, QT_TR_NOOP("Import ACES Metadata (AMF)…"), QKeySequence(), [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import ACES Metadata"), QString(), tr("ACES Metadata File (*.amf);;All files (*)"));
        if (!path.isEmpty()) importAmf(path);
    })->setObjectName(QStringLiteral("importAmf"));
    add(clipM, QT_TR_NOOP("Export ACES Metadata (AMF)…"), QKeySequence(), [this] {
        const Sequence* s = state_->sequence();
        int clips = 0;
        for (Id id : state_->selectedClips())
            if (const Clip* c = s ? edit::clipById(*s, id) : nullptr; c && c->mediaId && !c->isGenerator()) ++clips;
        if (clips == 0) {
            state_->message(tr("Select the clips of footage to write ACES Metadata Files for"), 6000);
            return;
        }
        if (!goOnWithNewer()) return;
        QString target;
        if (clips == 1) {
            target = exportFileName(state_, this, tr("Export ACES Metadata"), QString(), tr("ACES Metadata File (*.amf)"));
            if (!target.isEmpty() && !target.endsWith(QLatin1String(".amf"), Qt::CaseInsensitive)) target += QStringLiteral(".amf");
        } else {
            target = exportFolder(state_, this, tr("Folder for the ACES Metadata Files"));
        }
        if (!target.isEmpty()) exportAmf(target);
    })->setObjectName(QStringLiteral("exportAmf"));
    add(clipM, QT_TR_NOOP("Find Similar S&hots"), QKeySequence(), [this] { findSimilarShots(); })->setObjectName(QStringLiteral("findSimilarShots"));
    add(clipM, QT_TR_NOOP("Checkerboard Dialogue by Speaker"), QKeySequence(), withSeq([this] {
            // The selected audio clips, each split where the speaker changes, a track per person.
            std::vector<Id> clips;
            for (Id id : state_->selectedClips())
                if (auto loc = edit::locate(*state_->sequence(), id); loc && loc->track.kind == TrackKind::Audio) clips.push_back(id);
            if (clips.empty()) {
                statusBar()->showMessage(tr("Select the dialogue clips to split by speaker"), 5000);
                return;
            }
            int people = 0;
            QString why;
            const bool ok = state_->apply(tr("Checkerboard by Speaker"), [&](Project& p, Sequence& s) {
                edit::Result all;
                for (Id id : clips) {
                    int n = 0;
                    const edit::Result r = checkerboardBySpeaker(p, s, id, &n);
                    if (!r.ok) {
                        why = QString::fromStdString(r.error);
                        continue;
                    }
                    people = std::max(people, n);
                    all.created.insert(all.created.end(), r.created.begin(), r.created.end());
                }
                if (all.created.empty()) return edit::Result::fail(why.toStdString());
                return all;
            });
            statusBar()->showMessage(ok ? tr("Split by speaker: %n people, each on their own track", "", people) : why, 6000);
        }))->setObjectName(QStringLiteral("checkerboardBySpeaker"));
    add(clipM, QT_TR_NOOP("Normalize &Loudness…"), QKeySequence(), [this] { normalizeLoudness(); });
    add(clipM, QT_TR_NOOP("Auto &Duck Music…"), QKeySequence(), withSeq([this] {
            // The selected audio clips are the music.
            std::vector<Id> music;
            for (Id id : state_->selectedClips())
                if (auto loc = edit::locate(*state_->sequence(), id); loc && loc->track.kind == TrackKind::Audio) music.push_back(id);
            if (music.empty()) {
                statusBar()->showMessage(tr("Select the music clips to duck"), 5000);
                return;
            }
            AutoDuckDialog dlg(state_, music, this);
            if (dlg.exec() == QDialog::Accepted) AutoDuckDialog::apply(state_, music, dlg.dialogueTracks(), dlg.options(), this, dlg.keepUpToDate());
        }))->setObjectName(QStringLiteral("autoDuck"));
    add(clipM, QT_TR_NOOP("Breath Control…"), QKeySequence(), withSeq([this] {
            bool ok = false;
            const double amount = QInputDialog::getDouble(this, tr("Breath Control"), tr("Turn each breath down by (dB):"),
                                                          appSettings().value("breathControl/amount", -12.0).toDouble(), -60, -1, 1, &ok);
            if (!ok) return;
            appSettings().setValue("breathControl/amount", amount);
            breathControl(amount);
        }))->setObjectName(QStringLiteral("breathControl"));
    add(clipM, QT_TR_NOOP("Repair Damaged Frames…"), QKeySequence(), withSeq([this] { repairDamagedFrames(); }))
        ->setObjectName(QStringLiteral("repairDamagedFrames"));
    add(clipM, QT_TR_NOOP("Edit Sound by Samples…"), QKeySequence(), withSeq([this] {
        // The selected sound clip.
        const Sequence* s = state_->sequence();
        Id clip = 0;
        for (Id id : state_->selectedClips())
            if (const auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio) clip = id;
        if (!clip) {
            state_->message(tr("Select the sound clip to edit by samples"));
            return;
        }
        SoundSamplesDialog dlg(state_, clip, this);
        dlg.exec();
    }))->setObjectName(QStringLiteral("editSoundBySamples"));
    add(clipM, QT_TR_NOOP("Remove Mic &Bleed…"), QKeySequence(), withSeq([this] { micBleedDialog(); }))->setObjectName(QStringLiteral("removeMicBleed"));
    add(clipM, QT_TR_NOOP("Separate Stems…"), QKeySequence(), withSeq([this] {
            std::vector<Id> clips;
            for (Id id : state_->selectedClips())
                if (auto loc = edit::locate(*state_->sequence(), id); loc && loc->track.kind == TrackKind::Audio) clips.push_back(id);
            if (clips.empty()) {
                statusBar()->showMessage(tr("Select the audio clips to separate into stems"), 5000);
                return;
            }
            StemsDialog dlg(this);
            if (dlg.exec() == QDialog::Accepted) separateStems(state_, clips, dlg.options(), this);
        }))->setObjectName(QStringLiteral("separateStems"));
    add(clipM, QT_TR_NOOP("S&pectral Repair…"), QKeySequence(), withSeq([this] { spectralRepairDialog(); }))->setObjectName(QStringLiteral("spectralRepair"));
    add(clipM, QT_TR_NOOP("Strip Si&lence…"), QKeySequence(), withSeq([this] { stripSilenceDialog(); }))->setObjectName(QStringLiteral("stripSilence"));
    {
        // Elastic audio: warp markers in audio clips (Alt-drag on the timeline) and their pitch edited (audio/ElasticAudio.h).
        QMenu* elasticM = menuIn(clipM, QT_TR_NOOP("&Elastic Audio"));
        elasticM->setObjectName(QStringLiteral("elasticAudioMenu"));
        add(elasticM, QT_TR_NOOP("&Warp Selected Clips"), QKeySequence(), withSeq([this] { enableElasticAudio(0); }))
            ->setObjectName(QStringLiteral("enableElasticAudio"));
        add(elasticM, QT_TR_NOOP("Add Warp Markers at &Onsets"), QKeySequence(), withSeq([this] { addWarpMarkersAtOnsets(); }))
            ->setObjectName(QStringLiteral("warpMarkersAtOnsets"));
        add(elasticM, QT_TR_NOOP("&Speech Mode"), QKeySequence(), withSeq([this] { setElasticMode(0); }))->setObjectName(QStringLiteral("elasticSpeech"));
        add(elasticM, QT_TR_NOOP("&General Mode"), QKeySequence(), withSeq([this] { setElasticMode(1); }))->setObjectName(QStringLiteral("elasticGeneral"));
        add(elasticM, QT_TR_NOOP("&Varispeed Mode"), QKeySequence(), withSeq([this] { setElasticMode(2); }))->setObjectName(QStringLiteral("elasticVarispeed"));
        add(elasticM, QT_TR_NOOP("&Remove Elastic Audio"), QKeySequence(), withSeq([this] { removeElasticAudio(); }))
            ->setObjectName(QStringLiteral("removeElasticAudio"));
        elasticM->addSeparator();
        add(elasticM, QT_TR_NOOP("S&hift Pitch…"), QKeySequence(), withSeq([this] {
                bool ok = false;
                const double semis = QInputDialog::getDouble(this, tr("Shift Pitch"), tr("Semitones (up is positive):"), 1, -24, 24, 2, &ok);
                if (ok) addPitchEdit(tr("Shift Pitch"), [semis](PitchEdit& e) { e.shift = semis; });
            }))->setObjectName(QStringLiteral("shiftPitch"));
        add(elasticM, QT_TR_NOOP("&Flatten Pitch"), QKeySequence(), withSeq([this] {
                addPitchEdit(tr("Flatten Pitch"), [](PitchEdit& e) { e.inflection = 0; });
            }))->setObjectName(QStringLiteral("flattenPitch"));
        add(elasticM, QT_TR_NOOP("Scale &Inflection…"), QKeySequence(), withSeq([this] {
                bool ok = false;
                const double pct = QInputDialog::getDouble(this, tr("Scale Inflection"), tr("Rise and fall of the pitch (% of as it was):"), 50, 0, 400, 0, &ok);
                if (ok) addPitchEdit(tr("Scale Inflection"), [pct](PitchEdit& e) { e.inflection = pct / 100; });
            }))->setObjectName(QStringLiteral("scaleInflection"));
        add(elasticM, QT_TR_NOOP("&Correct Pitch to Scale…"), QKeySequence(), withSeq([this] {
                QDialog dlg(this);
                dlg.setWindowTitle(tr("Correct Pitch to Scale"));
                dlg.setObjectName(QStringLiteral("correctPitchDialog"));
                auto* form = new QFormLayout(&dlg);
                auto* key = new QComboBox(&dlg);
                for (const char* name : {"C", "C♯", "D", "E♭", "E", "F", "F♯", "G", "A♭", "A", "B♭", "B"}) key->addItem(QString::fromUtf8(name));
                language::keepUntranslated(key);
                auto* scale = new QComboBox(&dlg);
                scale->addItem(tr("Chromatic"), QStringLiteral("chromatic"));
                scale->addItem(tr("Major"), QStringLiteral("major"));
                scale->addItem(tr("Minor"), QStringLiteral("minor"));
                auto* amount = new QSpinBox(&dlg);
                amount->setRange(0, 100);
                amount->setValue(100);
                amount->setSuffix(QStringLiteral(" %"));
                form->addRow(tr("Key:"), key);
                form->addRow(tr("Scale:"), scale);
                form->addRow(tr("Amount:"), amount);
                auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
                connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
                connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
                form->addRow(buttons);
                if (dlg.exec() != QDialog::Accepted) return;
                const int k = key->currentIndex();
                const std::string sc = scale->currentData().toString().toStdString();
                const double a = amount->value() / 100.0;
                addPitchEdit(tr("Correct Pitch"), [k, sc, a](PitchEdit& e) {
                    e.correct = a;
                    e.key = k;
                    e.scale = sc;
                });
            }))->setObjectName(QStringLiteral("correctPitch"));
        add(elasticM, QT_TR_NOOP("Shift F&ormants…"), QKeySequence(), withSeq([this] {
                bool ok = false;
                const double semis = QInputDialog::getDouble(this, tr("Shift Formants"), tr("Semitones (up sounds smaller, down larger):"), 1, -12, 12, 2, &ok);
                if (ok) addPitchEdit(tr("Shift Formants"), [semis](PitchEdit& e) { e.formant = semis; });
            }))->setObjectName(QStringLiteral("shiftFormants"));
        add(elasticM, QT_TR_NOOP("C&lear Pitch Edits"), QKeySequence(), withSeq([this] { clearPitchEdits(); }))->setObjectName(QStringLiteral("clearPitchEdits"));
        elasticM->addSeparator();
        const bool curves = appSettings().value("timeline/pitchCurves", false).toBool();
        timeline_->setShowPitchCurves(curves);
        QAction* show = add(elasticM, QT_TR_NOOP("Show &Pitch Curves"), QKeySequence(), [this](bool on) {
            timeline_->setShowPitchCurves(on);
            appSettings().setValue("timeline/pitchCurves", on);
        });
        show->setCheckable(true);
        show->setChecked(curves);
        show->setObjectName(QStringLiteral("showPitchCurves"));
    }
    add(clipM, QT_TR_NOOP("Pan to &Follow…"), QKeySequence(), withSeq([this] { panFollowDialog(); }))->setObjectName(QStringLiteral("panFollow"));
    add(clipM, QT_TR_NOOP("Redact &Faces…"), QKeySequence(), withSeq([this] { redactFacesDialog(); }))->setObjectName(QStringLiteral("redactFaces"));
    add(clipM, QT_TR_NOOP("Learn Effect from E&xamples…"), QKeySequence(), withSeq([this] { learnEffectDialog(); }))->setObjectName(QStringLiteral("learnEffect"));
    add(clipM, QT_TR_NOOP("Remove Letterbo&x"), QKeySequence(), withSeq([this] { removeLetterbox(); }))->setObjectName(QStringLiteral("removeLetterbox"));
    // Colour groups: grade shots together, before and after each clip's own grade (core/ColorGroups.h).
    QMenu* groupM = menuIn(clipM, QT_TR_NOOP("Colour &Group"));
    groupM->setObjectName(QStringLiteral("colorGroupMenu"));
    connect(groupM, &QMenu::aboutToShow, this, [this, groupM] {
        groupM->clear();
        const Sequence* s = state_->sequence();
        if (!s) return;
        groupM->addAction(tr("New Group from Selection…"), this, [this] {
            bool ok = false;
            const QString name = QInputDialog::getText(this, tr("New Colour Group"), tr("Name:"), QLineEdit::Normal, QString(), &ok);
            if (ok) newColorGroup(name.trimmed());
        })->setObjectName(QStringLiteral("newColorGroup"));
        QMenu* join = groupM->addMenu(tr("Add Selection to Group"));
        join->setEnabled(!s->colorGroups.empty());
        for (const ColorGroup& g : s->colorGroups) {
            const Id id = g.id;
            join->addAction(QString::fromStdString(g.name), this, [this, id] { addToColorGroup(id); });
        }
        groupM->addAction(tr("Remove Selection from Group"), this, [this] { removeFromColorGroup(); })->setObjectName(QStringLiteral("removeFromColorGroup"));
        groupM->addAction(tr("Group Shots by Angle and Scene…"), this, [this] {
            bool ok = false;
            const int sensitivity = QInputDialog::getInt(this, tr("Group Shots"), tr("Sensitivity (more groups as it rises):"),
                                                         clipStrip_ ? int(std::lround(clipStrip_->sensitivity() * 100)) : 50, 0, 100, 5, &ok);
            if (ok) groupShots(sensitivity / 100.0);
        })->setObjectName(QStringLiteral("groupShots"));
        if (s->colorGroups.empty()) return;
        groupM->addSeparator();
        QMenu* rename = groupM->addMenu(tr("Rename Group"));
        QMenu* remove = groupM->addMenu(tr("Delete Group"));
        QMenu* select = groupM->addMenu(tr("Select Group's Clips"));
        for (const ColorGroup& g : s->colorGroups) {
            const Id id = g.id;
            const QString name = QString::fromStdString(g.name);
            rename->addAction(name, this, [this, id, name] {
                bool ok = false;
                const QString to = QInputDialog::getText(this, tr("Rename Colour Group"), tr("Name:"), QLineEdit::Normal, name, &ok).trimmed();
                if (ok && !to.isEmpty())
                    state_->edit(tr("Rename Colour Group"), [id, to](Project&, Sequence& sq) { return edit::renameColorGroup(sq, id, to.toStdString()).ok; });
            });
            remove->addAction(name, this, [this, id] {
                state_->edit(tr("Delete Colour Group"), [id](Project&, Sequence& sq) { return edit::deleteColorGroup(sq, id).ok; });
            });
            select->addAction(name, this, [this, id] {
                if (const Sequence* sq = state_->sequence()) state_->setSelection(colorGroupMembers(*sq, id), false);
            });
        }
    });
    add(clipM, QT_TR_NOOP("Auto &Colour"), QKeySequence("Ctrl+Alt+C"), [this] { autoColor(); });
    add(clipM, QT_TR_NOOP("Set Colour &Reference"), QKeySequence(), [this] { setColourReference(); })
        ->setObjectName(QStringLiteral("setColourReference"));
    add(clipM, QT_TR_NOOP("Grab Still"), QKeySequence(), withSeq([this] {
            galleryDock_->show();
            galleryDock_->raise();
            gallery_->grab();
        }))->setObjectName(QStringLiteral("grabStillAction"));
    add(clipM, QT_TR_NOOP("&Key Out Green / Blue Screen"), QKeySequence(), [this] { keyOutScreen(); })->setObjectName(QStringLiteral("keyScreen"));
    add(clipM, QT_TR_NOOP("Match Colour Chart…"), QKeySequence(), [this] { matchColourChart(); })->setObjectName(QStringLiteral("matchColourChart"));
    add(clipM, QT_TR_NOOP("Correct Lens…"), QKeySequence(), [this] { correctLens(); })->setObjectName(QStringLiteral("correctLens"));
    add(clipM, QT_TR_NOOP("Calibrate Lens…"), QKeySequence(), [this] { calibrateLens(); })->setObjectName(QStringLiteral("calibrateLens"));
    add(clipM, QT_TR_NOOP("Match Colour to Reference"), QKeySequence("Ctrl+Alt+Shift+C"), [this] { matchColour(); })
        ->setObjectName(QStringLiteral("matchColour"));
    compareRef_ = add(clipM, QT_TR_NOOP("Compare with Reference"), QKeySequence(), [this] { setCompareWithReference(compareRef_->isChecked()); });
    compareRef_->setCheckable(true);
    compareRef_->setObjectName(QStringLiteral("compareReference"));
    add(clipM, QT_TR_NOOP("Auto Reframe"), QKeySequence(), [this] { autoReframeClips(); })->setObjectName(QStringLiteral("autoReframeClips"));
    add(clipM, QT_TR_NOOP("Add Frame &Hold"), QKeySequence("Shift+F"), [this] { addFrameHold(); })->setObjectName(QStringLiteral("addFrameHold"));
    {
        QMenu* extendM = menuIn(clipM, QT_TR_NOOP("E&xtend Clip"));
        extendM->setObjectName(QStringLiteral("extendClipMenu"));
        auto extendBy = [this](double seconds) {
            const Clip* c = state_->primaryClip();
            const Sequence* s = state_->sequence();
            if (!c || !s) return state_->message(tr("Select a video clip to extend"));
            extendClip(c->id, FrameTime(std::llround(seconds * s->fpsValue())));
        };
        add(extendM, QT_TR_NOOP("By 1 Second"), QKeySequence(), [extendBy] { extendBy(1); })->setObjectName(QStringLiteral("extendClip1s"));
        add(extendM, QT_TR_NOOP("By 2 Seconds"), QKeySequence(), [extendBy] { extendBy(2); })->setObjectName(QStringLiteral("extendClip2s"));
        add(extendM, QT_TR_NOOP("To the Playhead"), QKeySequence(), [this] {
            const Clip* c = state_->primaryClip();
            if (!c) return state_->message(tr("Select a video clip to extend"));
            if (state_->playhead() <= c->end()) return state_->message(tr("Put the playhead after the clip's end"));
            extendClip(c->id, state_->playhead() - c->end() + 1);
        })->setObjectName(QStringLiteral("extendClipToPlayhead"));
    }
    {
        // Speed ramp presets on the selected clips: the same footage in the same length, paced differently.
        QMenu* ramps = menuIn(clipM, QT_TR_NOOP("Speed &Ramp"));
        for (const edit::SpeedRampPreset& r : edit::speedRampPresets()) {
            QAction* a = add(ramps, Name(language::engine(r.name), QString::fromStdString(r.name)), QKeySequence(), [this, id = r.id, name = r.name] { speedRamp(id, language::engine(name)); });
            a->setObjectName(QString::fromStdString("ramp_" + r.id));
            a->setStatusTip(language::engine(r.description));
        }
        ramps->addSeparator();
        add(ramps, QT_TR_NOOP("Remove Ramp"), QKeySequence(), [this] { speedRamp("none", tr("Remove Ramp")); })
            ->setObjectName(QStringLiteral("ramp_none"));
    }
    {
        // Grade versions on the selected picture clips: a new one each, or all to the next or previous one.
        QMenu* grades = menuIn(clipM, QT_TR_NOOP("&Grade Versions"));
        auto onSelected = [this](const QString& label, std::function<edit::Result(Project&, Sequence&, Id)> fn) {
            const auto sel = state_->selectedClips();
            state_->apply(label, [sel, fn](Project& p, Sequence& s) {
                bool any = false;
                for (Id id : sel) {
                    bool video = false;
                    for (const Track& t : s.videoTracks)
                        for (const Clip& c : t.clips) video = video || c.id == id;
                    if (video && fn(p, s, id).ok) any = true;
                }
                return any ? edit::Result{} : edit::Result::fail({});
            });
        };
        add(grades, QT_TR_NOOP("New Version"), QKeySequence(), [onSelected] {
            onSelected(tr("New Grade Version"), [](Project& p, Sequence& s, Id id) { return edit::addGradeVersion(p, s, id); });
        })->setObjectName(QStringLiteral("gradeNewVersion"));
        for (const int step : {1, -1})
            add(grades, step > 0 ? QT_TR_NOOP("Next Version") : QT_TR_NOOP("Previous Version"), QKeySequence(), [onSelected, step] {
                onSelected(tr("Switch Grade Version"), [step](Project&, Sequence& s, Id id) {
                    const Clip* c = edit::clipById(s, id);
                    if (!c || c->gradeVersions.size() < 2) return edit::Result::fail({});
                    const int n = int(c->gradeVersions.size());
                    return edit::switchGradeVersion(s, id, ((c->gradeVersion + step) % n + n) % n);
                });
            })->setObjectName(step > 0 ? QStringLiteral("gradeNextVersion") : QStringLiteral("gradePreviousVersion"));
    }
    add(clipM, QT_TR_NOOP("Animate to Audio…"), QKeySequence(), [this] { animateToAudioDialog(); })->setObjectName(QStringLiteral("animateToAudio"));
    {
        // Align in Frame: the selected pictures lined up with the frame, inside the action-safe margin.
        QMenu* align = menuIn(clipM, QT_TR_NOOP("Align in Frame"));
        align->setObjectName(QStringLiteral("alignMenu"));
        const std::pair<const char*, const char*> places[] = {
            {QT_TR_NOOP("Centre"), "center"},       {QT_TR_NOOP("Top"), "top"},
            {QT_TR_NOOP("Bottom"), "bottom"},       {QT_TR_NOOP("Left"), "left"},
            {QT_TR_NOOP("Right"), "right"},         {QT_TR_NOOP("Top Left"), "top_left"},
            {QT_TR_NOOP("Top Right"), "top_right"}, {QT_TR_NOOP("Bottom Left"), "bottom_left"},
            {QT_TR_NOOP("Bottom Right"), "bottom_right"}};
        for (const auto& [label, name] : places)
            add(align, label, QKeySequence(), [this, n = std::string(name)] { alignSelection(n); })
                ->setObjectName(QStringLiteral("align_") + QString::fromLatin1(name));
    }
    {
        QMenu* channels = menuIn(clipM, QT_TR_NOOP("Audio Channels"));
        channels->setObjectName(QStringLiteral("audioChannelsMenu"));
        add(channels, QT_TR_NOOP("Choose Channels…"), QKeySequence(), [this] { audioChannelsDialog(); })->setObjectName(QStringLiteral("audioChannels"));
        add(channels, QT_TR_NOOP("Split into Mono Clips"), QKeySequence(), [this] { splitSelectionChannels(false); })->setObjectName(QStringLiteral("splitChannels"));
        add(channels, QT_TR_NOOP("Split into Stereo Pairs"), QKeySequence(), [this] { splitSelectionChannels(true); })->setObjectName(QStringLiteral("splitChannelPairs"));
        add(channels, QT_TR_NOOP("Play Stereo Mix"), QKeySequence(), [this] { setSelectionChannels({}); })->setObjectName(QStringLiteral("channelsMix"));
    }
    add(clipM, QT_TR_NOOP("Swap with Previous Clip"), QKeySequence("Ctrl+Shift+,"), [this] { swapClip(false); })->setObjectName(QStringLiteral("swapPrevious"));
    add(clipM, QT_TR_NOOP("Swap with Next Clip"), QKeySequence("Ctrl+Shift+."), [this] { swapClip(true); })->setObjectName(QStringLiteral("swapNext"));
    {
        // Sort: the selected clips, else the target video track's, by name, source timecode, reel or take.
        QMenu* sortM = menuIn(clipM, QT_TR_NOOP("Sort Clips"));
        sortM->setObjectName(QStringLiteral("sortClipsMenu"));
        sortM->setToolTip(tr("The selected clips (or the target video track's) in order, back to back; what follows moves up"));
        const std::pair<edit::SortKey, const char*> keys[] = {{edit::SortKey::Name, QT_TR_NOOP("By &Name")},
                                                             {edit::SortKey::Timecode, QT_TR_NOOP("By &Timecode")},
                                                             {edit::SortKey::Reel, QT_TR_NOOP("By &Reel")},
                                                             {edit::SortKey::Take, QT_TR_NOOP("By Scene and T&ake")}};
        const char* names[] = {"sortByName", "sortByTimecode", "sortByReel", "sortByTake"};
        for (const auto& [key, label] : keys)
            add(sortM, label, QKeySequence(), [this, key = key] { sortClips(key); })->setObjectName(QLatin1String(names[int(key)]));
        sortM->addSeparator();
        add(sortM, QT_TR_NOOP("By Name, &Descending"), QKeySequence(), [this] { sortClips(edit::SortKey::Name, true); })
            ->setObjectName(QStringLiteral("sortByNameDescending"));
    }
    add(clipM, QT_TR_NOOP("Join Through Edits"), QKeySequence(), [this] { joinThroughEdits(); })->setObjectName(QStringLiteral("joinThroughEdits"));
    add(clipM, QT_TR_NOOP("Close Up"), QKeySequence(), [this] { closeUp(); })->setObjectName(QStringLiteral("closeUp"));
    // Video layouts: the selected video clips (or those under the playhead) sharing the frame.
    QMenu* layoutM = menuIn(clipM, QT_TR_NOOP("Layout"));
    layoutM->setObjectName(QStringLiteral("layoutMenu"));
    const std::tuple<edit::Layout, const char*, const char*> layouts[] = {
        {edit::Layout::PictureInPicture, QT_TR_NOOP("Picture in Picture"), "layoutPip"},
        {edit::Layout::SideBySide, QT_TR_NOOP("Side by Side"), "layoutSideBySide"},
        {edit::Layout::TopAndBottom, QT_TR_NOOP("Top and Bottom"), "layoutTopBottom"},
        {edit::Layout::ThreeAcross, QT_TR_NOOP("Three Across"), "layoutThreeAcross"},
        {edit::Layout::Grid, QT_TR_NOOP("2 × 2 Grid"), "layoutGrid"},
        {edit::Layout::FullFrame, QT_TR_NOOP("Full Frame (Reset)"), "layoutFullFrame"}};
    for (const auto& [layout, name, object] : layouts)
        add(layoutM, name, QKeySequence(), [this, layout = layout] { arrangeLayout(layout); })->setObjectName(QLatin1String(object));
    // Audio roles: what a clip is, for muting a role and stems by role.
    roleMenu_ = menuIn(clipM, QT_TR_NOOP("Audio Role"));
    roleMenu_->setObjectName(QStringLiteral("audioRoleMenu"));
    add(roleMenu_, QT_TR_NOOP("Dialogue"), QKeySequence("Ctrl+Alt+1"), [this] { setSelectedRole(QStringLiteral("Dialogue")); })
        ->setObjectName(QStringLiteral("roleDialogue"));
    add(roleMenu_, QT_TR_NOOP("Music"), QKeySequence("Ctrl+Alt+2"), [this] { setSelectedRole(QStringLiteral("Music")); })
        ->setObjectName(QStringLiteral("roleMusic"));
    add(roleMenu_, QT_TR_NOOP("Effects"), QKeySequence("Ctrl+Alt+3"), [this] { setSelectedRole(QStringLiteral("Effects")); })
        ->setObjectName(QStringLiteral("roleEffects"));
    roleMenu_->addSeparator()->setObjectName(QStringLiteral("customRolesStart"));
    roleMenu_->addSeparator();
    add(roleMenu_, QT_TR_NOOP("New Role…"), QKeySequence(), [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("New Role"), tr("Role name:"), QLineEdit::Normal, QString(), &ok).trimmed();
        if (ok && !name.isEmpty()) setSelectedRole(name);
    })->setObjectName(QStringLiteral("roleNew"));
    add(roleMenu_, QT_TR_NOOP("No Role"), QKeySequence(), [this] { setSelectedRole(QString()); })->setObjectName(QStringLiteral("roleNone"));
    add(roleMenu_, QT_TR_NOOP("Detect Roles by Listening"), QKeySequence(), [this] { detectRoles(); })->setObjectName(QStringLiteral("detectRoles"));
    connect(roleMenu_, &QMenu::aboutToShow, this, [this] {
        // The sequence's own roles between the standard ones and the rest, and a tick on the selection's role.
        const Sequence* s = state_->sequence();
        for (QAction* a : roleMenu_->actions())
            if (a->property("customRole").isValid()) delete a;
        std::string current;
        bool mixed = false;
        if (s)
            for (Id id : edit::expandLinks(*s, state_->selectedClips()))
                if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio) {
                    const std::string& r = edit::clipById(*s, id)->role;
                    if (!current.empty() && r != current) mixed = true;
                    current = r;
                }
        QAction* before = nullptr;
        bool afterStart = false;
        for (QAction* a : roleMenu_->actions()) {
            if (afterStart) {
                before = a;
                break;
            }
            afterStart = a->objectName() == QLatin1String("customRolesStart");
        }
        if (s)
            for (const std::string& r : edit::sequenceRoles(*s)) {
                if (std::find(edit::kStandardRoles.begin(), edit::kStandardRoles.end(), r) != edit::kStandardRoles.end()) continue;
                const QString name = QString::fromStdString(r);
                auto* a = new QAction(name, roleMenu_);
                a->setProperty("customRole", name);
                connect(a, &QAction::triggered, this, [this, name] { setSelectedRole(name); });
                roleMenu_->insertAction(before, a);
            }
        for (QAction* a : roleMenu_->actions()) {
            const QString role = a->property("customRole").isValid() ? a->property("customRole").toString()
                                 : a->objectName() == QLatin1String("roleDialogue") ? QStringLiteral("Dialogue")
                                 : a->objectName() == QLatin1String("roleMusic")    ? QStringLiteral("Music")
                                 : a->objectName() == QLatin1String("roleEffects")  ? QStringLiteral("Effects")
                                                                                    : QString();
            if (role.isEmpty()) continue;
            a->setCheckable(true);
            a->setChecked(!mixed && role.toStdString() == current);
        }
    });
    add(clipM, QT_TR_NOOP("Save Effects as Preset…"), QKeySequence(), [this] {
        const Clip* c = state_->primaryClip();
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Save Effects as Preset"), tr("Preset name:"), QLineEdit::Normal,
                                                   c ? QString::fromStdString(c->name) : QString(), &ok);
        if (ok) saveEffectsAsPreset(name);
    })->setObjectName(QStringLiteral("saveEffectPreset"));
    QMenu* auditionM = menuIn(clipM, QT_TR_NOOP("Audition"));
    add(auditionM, QT_TR_NOOP("Add Selected Media as Takes"), QKeySequence("Ctrl+Alt+Y"), [this] { addTakesFromBin(); })
        ->setObjectName(QStringLiteral("addTakes"));
    add(auditionM, QT_TR_NOOP("Next Take"), QKeySequence("Ctrl+Alt+Right"), [this] { cycleTake(1); })->setObjectName(QStringLiteral("nextTake"));
    add(auditionM, QT_TR_NOOP("Previous Take"), QKeySequence("Ctrl+Alt+Left"), [this] { cycleTake(-1); })->setObjectName(QStringLiteral("previousTake"));
    add(auditionM, QT_TR_NOOP("Finalize Audition"), QKeySequence(), [this] { finalizeAudition(); })->setObjectName(QStringLiteral("finalizeAudition"));
    add(clipM, QT_TR_NOOP("Next VFX Version"), QKeySequence(), [this] { stepVfxVersion(1); })->setObjectName(QStringLiteral("nextVfxVersion"));
    add(clipM, QT_TR_NOOP("Previous VFX Version"), QKeySequence(), [this] { stepVfxVersion(-1); })
        ->setObjectName(QStringLiteral("previousVfxVersion"));
    add(clipM, QT_TR_NOOP("Replace with Source Clip"), QKeySequence(), [this] { replaceWithSource(); })
        ->setObjectName(QStringLiteral("replaceWithSource"));
    add(clipM, QT_TR_NOOP("Replace Source of Selected…"), QKeySequence(), [this] {
        if (QDialog* d = replaceSourceDialog()) d->open();
    })->setObjectName(QStringLiteral("replaceSourceOfSelected"));
    add(clipM, QT_TR_NOOP("Extract Sound to Files…"), QKeySequence(), [this] {
        if (state_->selectedClips().empty()) {
            state_->message(tr("Select the clips whose sound to write out"));
            return;
        }
        const QString folder = exportFolder(state_, this, tr("Extract Sound to Files"));
        if (!folder.isEmpty()) extractSoundToFiles(folder);
    })->setObjectName(QStringLiteral("extractSound"));
    add(clipM, QT_TR_NOOP("Fit to Fill"), QKeySequence(), [this] { fitToFill(); })->setObjectName(QStringLiteral("fitToFill"));
    add(clipM, QT_TR_NOOP("Set Voice Reference"), QKeySequence(), [this] { setVoiceReference(); })->setObjectName(QStringLiteral("setVoiceReference"));
    add(clipM, QT_TR_NOOP("Match Voice to Reference"), QKeySequence(), [this] { matchVoice(); })->setObjectName(QStringLiteral("matchVoice"));
    add(clipM, QT_TR_NOOP("Match Dialogue to Reference…"), QKeySequence(), [this] { matchDialogueDialog(); })
        ->setObjectName(QStringLiteral("matchDialogue"));
    add(clipM, QT_TR_NOOP("Match EQ and Level to Reference…"), QKeySequence(), [this] { matchEqDialog(); })->setObjectName(QStringLiteral("matchEq"));
    add(clipM, QT_TR_NOOP("Convert Voice…"), QKeySequence(), [this] {
        const Sequence* s = state_->sequence();
        const Id clip = s ? voiceConversionClip(state_->project(), *s, state_->selectedClips()) : 0;
        if (!clip) {
            state_->message(tr("Select a clip with speech to convert into another voice"), 5000);
            return;
        }
        VoiceConvertDialog dlg(state_, clip, 0, this);
        dlg.exec();
    })->setObjectName(QStringLiteral("convertVoice"));
    add(clipM, QT_TR_NOOP("Add Bar Markers"), QKeySequence(), [this] { addBeatMarkers(false); })->setObjectName(QStringLiteral("addBarMarkers"));
    add(clipM, QT_TR_NOOP("Add Beat Markers"), QKeySequence(), [this] { addBeatMarkers(true); })->setObjectName(QStringLiteral("addBeatMarkers"));
    add(clipM, QT_TR_NOOP("Fit Music to Length…"), QKeySequence(), [this] { fitMusicDialog(); })->setObjectName(QStringLiteral("fitMusic"));
    add(clipM, QT_TR_NOOP("Cut Selected Media to the Beat"), QKeySequence(), [this] { cutMediaToBeat(1, true); })
        ->setObjectName(QStringLiteral("cutToBeat"));
    add(clipM, QT_TR_NOOP("Make Highlights…"), QKeySequence(), [this] { highlightsDialog(); })->setObjectName(QStringLiteral("makeHighlights"));
    add(clipM, QT_TR_NOOP("Import Embedded Captions"), QKeySequence(), [this] { importEmbeddedCaptions(); })
        ->setObjectName(QStringLiteral("importEmbeddedCaptions"));
    add(clipM, QT_TR_NOOP("Read Burned-In Subtitles…"), QKeySequence(), [this] { readBurnedInSubtitles(); })
        ->setObjectName(QStringLiteral("readBurnedInSubtitles"));
    add(clipM, QT_TR_NOOP("Add B-Roll by What Is Said"), QKeySequence(), [this] { addBroll(); })->setObjectName(QStringLiteral("autoBroll"));
    add(clipM, QT_TR_NOOP("S&ynchronize by Audio"), QKeySequence(), [this] { syncByAudio(); });
    clipM->addSeparator();
    add(clipM, QT_TR_NOOP("&Insert from Source"), QKeySequence(Qt::Key_Comma), [this] { state_->insertFromSource(false); });
    add(clipM, QT_TR_NOOP("&Overwrite from Source"), QKeySequence(Qt::Key_Period), [this] { state_->insertFromSource(true); });
    add(clipM, QT_TR_NOOP("Place on Top"), QKeySequence(Qt::Key_F12), [this] { state_->sourceEdit(EditorState::SourceEdit::PlaceOnTop); })
        ->setObjectName(QStringLiteral("placeOnTop"));
    add(clipM, QT_TR_NOOP("Append at End"), QKeySequence("Shift+F12"), [this] { state_->sourceEdit(EditorState::SourceEdit::Append); })
        ->setObjectName(QStringLiteral("appendAtEnd"));
    add(clipM, QT_TR_NOOP("Ripple Overwrite"), QKeySequence("Shift+F10"), [this] { state_->sourceEdit(EditorState::SourceEdit::RippleOverwrite); })
        ->setObjectName(QStringLiteral("rippleOverwrite"));
    add(clipM, QT_TR_NOOP("Smart Insert"), QKeySequence(), [this] { state_->sourceEdit(EditorState::SourceEdit::SmartInsert); })
        ->setObjectName(QStringLiteral("smartInsert"));
    {
        // Video Only and Audio Only (the Speed Editor's keys): source edits bring one or the other.
        QAction* video = add(clipM, QT_TR_NOOP("Edit Video Only"), QKeySequence(), [this](bool on) { state_->setSourceKinds(true, !on); });
        QAction* audio = add(clipM, QT_TR_NOOP("Edit Audio Only"), QKeySequence(), [this](bool on) { state_->setSourceKinds(!on, true); });
        video->setObjectName(QStringLiteral("editVideoOnly"));
        audio->setObjectName(QStringLiteral("editAudioOnly"));
        for (QAction* a : {video, audio}) a->setCheckable(true);
        video->setToolTip(tr("Source edits bring only the picture"));
        audio->setToolTip(tr("Source edits bring only the sound"));
        connect(state_, &EditorState::sourceKindsChanged, this, [this, video, audio] {
            video->setChecked(!state_->sourceAudio());
            audio->setChecked(!state_->sourceVideo());
            state_->message(!state_->sourceAudio()   ? tr("Source edits: video only")
                            : !state_->sourceVideo() ? tr("Source edits: audio only")
                                                     : tr("Source edits: video and audio"),
                            3000);
        });
    }
    {
        // Inserting and overwriting sequences as nests or as their own clips.
        state_->setSequencesAsClips(prefs::toggle(QStringLiteral("editing/sequencesAsClips")));
        QAction* a = add(clipM, QT_TR_NOOP("Insert Sequences as Clips"), QKeySequence(), [this](bool on) {
            if (!mayChange(this, QStringLiteral("editing/sequencesAsClips"))) {
                if (auto* self = findChild<QAction*>(QStringLiteral("sequencesAsClips"))) self->setChecked(state_->sequencesAsClips());
                return;
            }
            state_->setSequencesAsClips(on);
            prefs::set(QStringLiteral("editing/sequencesAsClips"), on);
        });
        a->setObjectName(QStringLiteral("sequencesAsClips"));
        a->setCheckable(true);
        a->setChecked(state_->sequencesAsClips());
        a->setToolTip(tr("Edit a sequence from the Source monitor or the bin as its own clips instead of one nested clip"));
    }
    add(clipM, QT_TR_NOOP("&Match Frame"), QKeySequence(Qt::Key_F), [this] { matchFrame(); })->setObjectName(QStringLiteral("matchFrame"));
    add(clipM, QT_TR_NOOP("Reverse Match Frame"), QKeySequence("Shift+R"), [this] { reverseMatchFrame(); })
        ->setObjectName(QStringLiteral("reverseMatchFrame"));
    {
        QAction* sub = add(clipM, QT_TR_NOOP("Make S&ubclip"), QKeySequence("Ctrl+U"), [this] { makeSubclip(); });
        sub->setToolTip(tr("Save the Source monitor's In to Out as a subclip in the media bin"));
        sub->setObjectName(QStringLiteral("makeSubclip"));
    }
    add(clipM, QT_TR_NOOP("Nudge &Left"), QKeySequence("Alt+Left"), [this] { nudge(-1); });
    add(clipM, QT_TR_NOOP("Nudge &Right"), QKeySequence("Alt+Right"), [this] { nudge(1); });
    clipM->addSeparator();
    add(clipM, QT_TR_NOOP("New &Title"), QKeySequence("Ctrl+T"), [this] { addTitle(); })->setObjectName(QStringLiteral("newTitle"));
    add(clipM, QT_TR_NOOP("Add OGraf Graphic…"), QKeySequence(), withSeq([this] { addOGrafGraphic(); }))
        ->setObjectName(QStringLiteral("addOGrafGraphic"));
    // Graphics templates (core/GraphicsTemplate.h): from the library, a picture published, filled from a table.
    add(clipM, QT_TR_NOOP("Insert Graphics Template…"), QKeySequence(), withSeq([this] {
            GraphicsTemplatesDialog dlg(state_, this);
            dlg.exec();
        }))->setObjectName(QStringLiteral("insertGraphicsTemplate"));
    add(clipM, QT_TR_NOOP("Publish Picture to Graphic…"), QKeySequence(), withSeq([this] {
            const auto& sel = state_->selectedClips();
            if (sel.size() != 1) {
                statusBar()->showMessage(tr("Select one clip of an image or video in the graphic's sequence"), 5000);
                return;
            }
            bool ok = false;
            const QString label = QInputDialog::getText(this, tr("Publish Picture to Graphic"),
                                                        tr("Every clip that plays this sequence can swap this picture. Its label:"),
                                                        QLineEdit::Normal, tr("Image"), &ok).trimmed();
            if (!ok || label.isEmpty()) return;
            if (const QString why = publishPictureField(state_, sel.front(), label); !why.isEmpty()) statusBar()->showMessage(why, 5000);
        }))->setObjectName(QStringLiteral("publishPicture"));
    add(clipM, QT_TR_NOOP("Fill Graphics from Table…"), QKeySequence(), withSeq([this] {
            const auto& sel = state_->selectedClips();
            const Clip* c = sel.size() == 1 ? edit::clipById(*state_->sequence(), sel.front()) : nullptr;
            if (!c || !graphicOf(state_->project(), *c)) {
                statusBar()->showMessage(tr("Select a graphic with fields (a clip of a sequence that publishes some)"), 5000);
                return;
            }
            const QString file = QFileDialog::getOpenFileName(this, tr("Fill Graphics from Table"), QString(),
                                                              tr("Tables (*.csv *.tsv *.txt);;All files (*)"));
            if (!file.isEmpty()) fillGraphicsFromFile(state_, sel.front(), file);
        }))->setObjectName(QStringLiteral("fillGraphics"));
    add(clipM, QT_TR_NOOP("New &Colour Matte"), QKeySequence(), withSeq([this] {
            const Sequence* s = state_->sequence();
            FrameTime at = s->playhead, len = FrameTime(std::llround(5 * s->fpsValue()));
            int vt = state_->targetVideoTrack();
            state_->apply(tr("New Colour Matte"), [=](Project& p, Sequence& sq) {
                Clip c = makeGeneratorClip(p, "color", len);
                c.start = at;
                return edit::overwrite(p, sq, {TrackKind::Video, std::min(vt, int(sq.videoTracks.size()) - 1)}, c);
            });
        }));

    add(clipM, QT_TR_NOOP("New &Adjustment Layer"), QKeySequence(), withSeq([this] {
            // Above the targeted track (a new track if it is the top one), so it adjusts what is below.
            const Sequence* s = state_->sequence();
            FrameTime at = s->playhead, len = FrameTime(std::llround(5 * s->fpsValue()));
            int vt = state_->targetVideoTrack() + 1;
            state_->apply(tr("New Adjustment Layer"), [=](Project& p, Sequence& sq) {
                TrackRef track{TrackKind::Video, std::min(vt, int(sq.videoTracks.size()))};
                if (track.index == int(sq.videoTracks.size())) track = edit::addTrack(p, sq, TrackKind::Video);
                Clip c = makeGeneratorClip(p, "adjustment", len);
                c.start = at;
                return edit::overwrite(p, sq, track, c);
            });
        }))->setObjectName(QStringLiteral("newAdjustmentLayer"));

    // ---- Sequence
    QMenu* seqM = menuIn(menuBar(), QT_TR_NOOP("&Sequence"));
    add(seqM, QT_TR_NOOP("Sequence &Settings…"), QKeySequence(), [this] { SequenceSettingsDialog::editActive(state_, this); });
    add(seqM, QT_TR_NOOP("&New Sequence…"), QKeySequence("Ctrl+Alt+N"), [this] { newSequence(); });
    add(seqM, QT_TR_NOOP("New Sequence from Template…"), QKeySequence(), [this] { newSequenceFromTemplateDialog(); })
        ->setObjectName(QStringLiteral("newSequenceFromTemplate"));
    add(seqM, QT_TR_NOOP("Save Sequence as Template…"), QKeySequence(), withSeq([this] { saveAsTemplateDialog(true); }))
        ->setObjectName(QStringLiteral("saveSequenceAsTemplate"));
    add(seqM, QT_TR_NOOP("Save as Graphics Template…"), QKeySequence(), withSeq([this] { saveSequenceAsGraphicsTemplate(state_, this); }))
        ->setObjectName(QStringLiteral("saveGraphicsTemplate"));
    add(seqM, QT_TR_NOOP("Graphic Fields…"), QKeySequence(), withSeq([this] {
            GraphicFieldsDialog dlg(state_, this);
            dlg.exec();
        }))->setObjectName(QStringLiteral("graphicFields"));
    add(seqM, QT_TR_NOOP("&Duplicate Sequence"), QKeySequence(), [this] {
        const Sequence* s = state_->sequence();
        if (!s) return;
        Id made = 0;
        const Id from = s->id;
        state_->edit(tr("Duplicate Sequence"), [&made, from](Project& p, Sequence&) {
            made = edit::duplicateSequence(p, from);
            return made != 0;
        });
        if (made) state_->setActiveSequence(made);
    })->setObjectName(QStringLiteral("duplicateSequence"));
    add(seqM, QT_TR_NOOP("Auto &Reframe Sequence…"), QKeySequence(), [this] { autoReframeDialog(); })
        ->setObjectName(QStringLiteral("autoReframeSequence"));
    add(seqM, QT_TR_NOOP("Make &Shorts…"), QKeySequence(), [this] { shortsDialog(); })->setObjectName(QStringLiteral("makeShorts"));
    add(seqM, QT_TR_NOOP("Build Cut from &Script…"), QKeySequence(), [this] { scriptCutDialog(); })
        ->setObjectName(QStringLiteral("buildScriptCut"));
    add(seqM, QT_TR_NOOP("&Lined Script"), QKeySequence(), [this] {
        // The screenplay with each take's line down what it reads, beside the Source monitor.
        linedScriptDock_->show();
        linedScriptDock_->raise();
    })->setObjectName(QStringLiteral("showLinedScript"));
    add(seqM, QT_TR_NOOP("Add LTC &Track"), QKeySequence(), [this] { addLtcTrack(); })->setObjectName(QStringLiteral("addLtcTrack"));
    add(seqM, QT_TR_NOOP("Auto &Mix…"), QKeySequence(), [this] { AutoMixDialog::run(state_, this); })->setObjectName(QStringLiteral("autoMix"));
    add(seqM, QT_TR_NOOP("Record &Voiceover…"), QKeySequence("Ctrl+Alt+R"), [this] {
        if (!state_->sequence()) return;
        // One dialog, kept open beside the work while takes are recorded.
        if (!voiceover_) voiceover_ = new VoiceoverDialog(state_, program_, this);
        voiceover_->show();
        voiceover_->raise();
    })->setObjectName(QStringLiteral("recordVoiceover"));
    add(seqM, QT_TR_NOOP("A&DR (Dialogue Replacement)…"), QKeySequence(), [this] {
        // The cue list and recording to picture, in its panel beside the Program monitor.
        adrDock_->show();
        adrDock_->raise();
    })->setObjectName(QStringLiteral("showAdr"));
    add(seqM, QT_TR_NOOP("Sa&mpler (Sound Effects to Picture)…"), QKeySequence(), [this] {
        // Sounds on keys, played and recorded in passes to picture, in its panel beside the mixer.
        samplerDock_->show();
        samplerDock_->raise();
    })->setObjectName(QStringLiteral("showSampler"));
    add(seqM, QT_TR_NOOP("Audio &Description…"), QKeySequence(), [this] {
        if (!state_->sequence()) return;
        // Kept open beside the work while descriptions are written.
        if (!audioDescription_) audioDescription_ = new AudioDescriptionDialog(state_, this);
        audioDescription_->show();
        audioDescription_->raise();
    })->setObjectName(QStringLiteral("audioDescription"));
    // Track groups (core/TrackGroups.h): the dialog, and every group suspended at once (and back) with a key.
    add(seqM, QT_TR_NOOP("Track &Groups…"), QKeySequence(), [this] { trackGroupsDialog(); })->setObjectName(QStringLiteral("trackGroups"));
    {
        QAction* suspend = add(seqM, QT_TR_NOOP("Suspend Track Groups"), QKeySequence("Ctrl+Shift+G"), [this] {
            if (!state_->sequence()) return;
            const bool on = !state_->sequence()->groupsSuspended;
            state_->edit(on ? tr("Suspend Track Groups") : tr("Resume Track Groups"), [on](Project&, Sequence& s) {
                s.groupsSuspended = on;
                return true;
            });
            state_->message(on ? tr("Track groups suspended: each track acts alone (Ctrl+Shift+G again resumes them)") : tr("Track groups resumed"), 4000);
        });
        suspend->setObjectName(QStringLiteral("suspendTrackGroups"));
        suspend->setCheckable(true);
        connect(state_, &EditorState::projectChanged, suspend, [this, suspend] {
            const QSignalBlocker block(suspend);
            suspend->setChecked(state_->sequence() && state_->sequence()->groupsSuspended);
        });
    }
    add(seqM, QT_TR_NOOP("&Generate Voiceover…"), QKeySequence("Ctrl+Alt+G"), [this] {
        if (!state_->sequence()) return;
        SpeechDialog dlg(state_, this);
        dlg.exec();
    })->setObjectName(QStringLiteral("generateVoiceover"));
    {
        QAction* mute = add(seqM, QT_TR_NOOP("Global &Mute"), QKeySequence(), [] {});
        mute->setObjectName(QStringLiteral("globalMute"));
        mute->setCheckable(true);
        connect(mute, &QAction::toggled, this, [this](bool on) {
            program_->setGlobalMute(on);
            state_->message(on ? tr("Global Mute: playback is silent (clips, tracks and exports are unchanged)") : tr("Global Mute off"), 4000);
        });
    }
    add(seqM, QT_TR_NOOP("Clear Solo"), QKeySequence(), [this] { clearOrRestoreSolo(); })->setObjectName(QStringLiteral("clearSolo"));
    add(seqM, QT_TR_NOOP("Render In to Out"), QKeySequence(Qt::Key_Return), [this] { renderInToOut(); })
        ->setObjectName(QStringLiteral("renderInToOut"));
    add(seqM, QT_TR_NOOP("Delete Render Files"), QKeySequence(), [this] { deleteRenderFiles(); })
        ->setObjectName(QStringLiteral("deleteRenderFiles"));
    {
        QAction* bg = add(seqM, QT_TR_NOOP("&Background Render"), QKeySequence(), [this](bool on) { setBackgroundRender(on); });
        bg->setCheckable(true);
        bg->setObjectName(QStringLiteral("backgroundRender"));
        bg->setToolTip(tr("Render stretches with effects, titles or transitions while you are not editing or playing"));
        backgroundRender_ = appSettings().value("render/background", false).toBool();
        bg->setChecked(backgroundRender_);
    }
    add(seqM, QT_TR_NOOP("Add &Video Track"), QKeySequence(), [this] {
        state_->edit(tr("Add Video Track"), [](Project& p, Sequence& s) {
            edit::addTrack(p, s, TrackKind::Video);
            return true;
        });
    });
    add(seqM, QT_TR_NOOP("Add &Audio Track"), QKeySequence(), [this] {
        state_->edit(tr("Add Audio Track"), [](Project& p, Sequence& s) {
            edit::addTrack(p, s, TrackKind::Audio);
            return true;
        });
    });
    seqM->addSeparator();
    add(seqM, QT_TR_NOOP("Mark &In"), QKeySequence(Qt::Key_I), [this] {
        if (active_ == Monitor::Source) sourcePanel_->markIn();  // (a feed watched live: at its picture)
        else state_->setInPoint(program_->position());
    });
    add(seqM, QT_TR_NOOP("Mark &Out"), QKeySequence(Qt::Key_O), [this] {
        if (active_ == Monitor::Source) sourcePanel_->markOut();
        else state_->setOutPoint(program_->position());
    });
    add(seqM, QT_TR_NOOP("Mark Clip"), QKeySequence(Qt::Key_X), [this] { markClip(); });
    add(seqM, QT_TR_NOOP("&Clear In and Out"), QKeySequence("Ctrl+Shift+X"), [this] {
        if (active_ == Monitor::Source) {
            state_->setSourceIn(-1);
            state_->setSourceOut(-1);
        } else {
            state_->setInPoint(-1);
            state_->setOutPoint(-1);
        }
    });
    add(seqM, QT_TR_NOOP("Clear In"), QKeySequence("Ctrl+Shift+I"), [this] {
        if (active_ == Monitor::Source) state_->setSourceIn(-1);
        else state_->setInPoint(-1);
    })->setObjectName(QStringLiteral("clearIn"));
    add(seqM, QT_TR_NOOP("Clear Out"), QKeySequence("Ctrl+Shift+O"), [this] {
        if (active_ == Monitor::Source) state_->setSourceOut(-1);
        else state_->setOutPoint(-1);
    })->setObjectName(QStringLiteral("clearOut"));
    add(seqM, QT_TR_NOOP("Go to In"), QKeySequence("Shift+I"), [this] {
        FrameTime t = active_ == Monitor::Source ? state_->sourceIn() : (state_->sequence() ? state_->sequence()->inPoint : -1);
        if (t >= 0) activeController()->seek(t);
    });
    add(seqM, QT_TR_NOOP("Go to Out"), QKeySequence("Shift+O"), [this] {
        FrameTime t = active_ == Monitor::Source ? state_->sourceOut() : (state_->sequence() ? state_->sequence()->outPoint : -1);
        if (t >= 0) activeController()->seek(t);
    });
    add(seqM, QT_TR_NOOP("&Lift"), QKeySequence(Qt::Key_Semicolon), withSeq([this] {
            FrameTime a = state_->sequence()->inPoint, b = state_->sequence()->outPoint + 1;
            state_->apply(tr("Lift"), [a, b](Project& p, Sequence& s) { return edit::liftRange(p, s, a, b, allTracks(s)); });
        }));
    add(seqM, QT_TR_NOOP("E&xtract"), QKeySequence(Qt::Key_Apostrophe), withSeq([this] {
            FrameTime a = state_->sequence()->inPoint, b = state_->sequence()->outPoint + 1;
            state_->apply(tr("Extract"), [a, b](Project& p, Sequence& s) { return edit::extractRange(p, s, a, b, allTracks(s)); });
        }));
    seqM->addSeparator();
    add(seqM, QT_TR_NOOP("Select Nearest Edit (Trim Mode)"), QKeySequence("Shift+T"), [this] { selectNearestEdit(); })->setObjectName(QStringLiteral("selectEdit"));
    add(seqM, QT_TR_NOOP("Cycle Trim Side"), QKeySequence("Alt+T"), [this] { cycleTrimSide(); })->setObjectName(QStringLiteral("cycleTrimSide"));
    add(seqM, QT_TR_NOOP("Reselect Last Edit Points"), QKeySequence("Alt+Shift+T"), [this] { reselectLastEditPoints(); })
        ->setObjectName(QStringLiteral("reselectEditPoints"));
    add(seqM, QT_TR_NOOP("Extend Edit"), QKeySequence("E"), [this] { extendEdit(); })->setObjectName(QStringLiteral("extendEdit"));
    add(seqM, QT_TR_NOOP("Trim Backward"), QKeySequence("Ctrl+Left"), [this] { trimSelectedEdit(-1); })->setObjectName(QStringLiteral("trimBackward"));
    add(seqM, QT_TR_NOOP("Trim Forward"), QKeySequence("Ctrl+Right"), [this] { trimSelectedEdit(1); })->setObjectName(QStringLiteral("trimForward"));
    add(seqM, QT_TR_NOOP("Trim Backward Five Frames"), QKeySequence("Ctrl+Shift+Left"), [this] { trimSelectedEdit(-5); })
        ->setObjectName(QStringLiteral("trimBackward5"));
    add(seqM, QT_TR_NOOP("Trim Forward Five Frames"), QKeySequence("Ctrl+Shift+Right"), [this] { trimSelectedEdit(5); })
        ->setObjectName(QStringLiteral("trimForward5"));
    add(seqM, QT_TR_NOOP("End Trim Mode"), QKeySequence(Qt::Key_Escape), [this] {
        if (!stopTrimShuttle(false)) endTrimMode();  // Esc while trimming dynamically puts the edit back first
    })->setObjectName(QStringLiteral("endTrim"));
    add(seqM, QT_TR_NOOP("Ripple Trim Previous Edit to Playhead"), QKeySequence(Qt::Key_Q), [this] { rippleTrimToPlayhead(true); })
        ->setObjectName(QStringLiteral("rippleTrimPrevious"));
    add(seqM, QT_TR_NOOP("Ripple Trim Next Edit to Playhead"), QKeySequence(Qt::Key_W), [this] { rippleTrimToPlayhead(false); })
        ->setObjectName(QStringLiteral("rippleTrimNext"));
    add(seqM, QT_TR_NOOP("Select Clips After Playhead"), QKeySequence(Qt::Key_A), [this] { selectForward(true); })
        ->setObjectName(QStringLiteral("selectForward"));
    add(seqM, QT_TR_NOOP("Select Clips After Playhead on Target Track"), QKeySequence("Shift+A"), [this] { selectForward(false); })
        ->setObjectName(QStringLiteral("selectForwardTrack"));
    add(seqM, QT_TR_NOOP("Select Next Clip"), QKeySequence("Alt+Down"), [this] { selectNeighbourClip(1); })
        ->setObjectName(QStringLiteral("selectNextClip"));
    add(seqM, QT_TR_NOOP("Select Previous Clip"), QKeySequence("Alt+Up"), [this] { selectNeighbourClip(-1); })
        ->setObjectName(QStringLiteral("selectPreviousClip"));
    add(seqM, QT_TR_NOOP("Select Clip on Track Above"), QKeySequence("Alt+Shift+Up"), [this] { selectClipOnTrack(-1); })
        ->setObjectName(QStringLiteral("selectClipAbove"));
    add(seqM, QT_TR_NOOP("Select Clip on Track Below"), QKeySequence("Alt+Shift+Down"), [this] { selectClipOnTrack(1); })
        ->setObjectName(QStringLiteral("selectClipBelow"));
    add(seqM, QT_TR_NOOP("Select Clip at Playhead"), QKeySequence("Shift+C"), [this] { selectClipAtPlayhead(); })
        ->setObjectName(QStringLiteral("selectClipAtPlayhead"));
    add(seqM, QT_TR_NOOP("Add &Marker"), QKeySequence(Qt::Key_M), [this] { addMarker(); });
    add(seqM, QT_TR_NOOP("Add C&hapter Marker"), QKeySequence("Alt+M"), [this] { addChapterMarker(); })->setObjectName(QStringLiteral("addChapter"));
    add(seqM, QT_TR_NOOP("Add A&d Break Marker"), QKeySequence(), [this] { addAdBreakMarker(); })->setObjectName(QStringLiteral("addAdBreak"));
    add(seqM, QT_TR_NOOP("Add C&lip Marker"), QKeySequence("Shift+Alt+M"), [this] { addClipMarker(); })->setObjectName(QStringLiteral("addClipMarker"));
    add(seqM, QT_TR_NOOP("Copy Chapters for YouTube"), QKeySequence(), [this] { copyYoutubeChapters(); })->setObjectName(QStringLiteral("copyChapters"));
    add(seqM, QT_TR_NOOP("Suggest Chapters…"), QKeySequence(), [this] { suggestChapterMarkers(); })->setObjectName(QStringLiteral("suggestChapters"));
    QAction* notes = add(seqM, QT_TR_NOOP("Summary and Notes…"), QKeySequence(), [this] {
        if (!state_->sequence()) return;
        FootageNotesDialog dlg(state_, this);
        dlg.exec();
    });
    notes->setObjectName(QStringLiteral("footageNotes"));
    notes->setEnabled(languageModelAvailable());  // (written by the language model, which this build may not have)
    add(seqM, QT_TR_NOOP("Compare with Sequence…"), QKeySequence(), [this] {
        // Another version of the cut, compared with this one (the older one picked from the project's sequences).
        const Sequence* now = state_->sequence();
        if (!now) return;
        QStringList names;
        std::vector<Id> ids;
        for (const Sequence& sq : state_->project().sequences)
            if (sq.id != now->id && !sq.multicam) {
                names << QString::fromStdString(sq.name);
                ids.push_back(sq.id);
            }
        if (ids.empty()) {
            state_->message(tr("Duplicate the sequence before changing it, then compare the two versions"), 6000);
            return;
        }
        bool ok = false;
        const QString pick = QInputDialog::getItem(this, tr("Compare with Sequence"), tr("Compare %1 with the earlier version:").arg(QString::fromStdString(now->name)),
                                                   names, 0, false, &ok);
        if (ok) compareWith(ids[size_t(names.indexOf(pick))]);
    })->setObjectName(QStringLiteral("compareSequences"));
    add(seqM, QT_TR_NOOP("Conform Check…"), QKeySequence(), [this] {
        if (!state_->sequence()) return;
        auto* dlg = new ConformCheckDialog(state_, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setConformViewShown(conformView());
        connect(dlg, &ConformCheckDialog::conformViewRequested, this, &MainWindow::setConformView);
        dlg->show();
    })->setObjectName(QStringLiteral("conformCheck"));
    add(seqM, QT_TR_NOOP("Export Markers…"), QKeySequence(), [this] {
        QString filter;
        const QString path = exportFileName(state_, this, tr("Export Markers"), QString(),
                                            tr("Marker list (*.csv);;Avid locators (*.txt);;Resolve marker EDL (*.edl);;PDF with pictures (*.pdf)"), &filter);
        if (path.isEmpty()) return;
        QString file = path;
        if (QFileInfo(file).suffix().isEmpty())
            file += filter.contains("*.txt") ? ".txt" : filter.contains("*.edl") ? ".edl" : filter.contains("*.pdf") ? ".pdf" : ".csv";
        exportMarkers(file);
    })->setObjectName(QStringLiteral("exportMarkers"));
    add(seqM, QT_TR_NOOP("Import Markers…"), QKeySequence(), [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import Markers"), QString(), tr("Marker lists and review notes (*.csv *.txt *.tsv *.json)"));
        if (!path.isEmpty()) importMarkers(path);
    })->setObjectName(QStringLiteral("importMarkers"));
    add(seqM, QT_TR_NOOP("&Quality Check…"), QKeySequence(), [this] {
        if (!state_->sequence()) return;
        QualityCheckDialog dlg(state_, this);
        watchQualityCheck(&dlg);
        dlg.exec();
    })->setObjectName(QStringLiteral("qualityCheck"));
    add(seqM, QT_TR_NOOP("Dialogue &Intelligibility…"), QKeySequence(), [this] {
            QStringList names, presets;  // (as they are kept, and as shown)
            for (const std::string& n : intelligibilityPresetNames()) names << QString::fromStdString(n), presets << language::engine(n);
            bool ok = false;
            const QString chosen = QInputDialog::getItem(this, tr("Dialogue Intelligibility"),
                                                         tr("How well the dialogue can be followed over the music and effects, judged as:"),
                                                         presets, std::max<qsizetype>(0, names.indexOf(appSettings().value("intelligibility/preset", "Standard").toString())),
                                                         false, &ok);
            if (!ok) return;
            const QString preset = names.value(presets.indexOf(chosen));
            appSettings().setValue("intelligibility/preset", preset);
            analyseIntelligibility(preset);
        })->setObjectName(QStringLiteral("analyseIntelligibility"));
    add(seqM, QT_TR_NOOP("Loudness &Report…"), QKeySequence(), [this] {
            if (!state_->sequence() || !goOnWithNewer()) return;
            // (name, target, tolerance, dialogue, true peak ceiling, Leq(M) limit)
            struct Standard {
                QString name;
                double target, tolerance;
                bool dialogue;
                double ceiling, leqm;
            };
            const std::vector<Standard> standards = {
                {tr("EBU R128: -23 LUFS, -1 dBTP"), -23, 1, false, -1, 0},
                {tr("ATSC A/85: -24 LKFS, -2 dBTP"), -24, 2, false, -2, 0},
                {tr("Streaming: -14 LUFS, -1 dBTP"), -14, 1, false, -1, 0},
                {tr("Dialogue: -27 LKFS, -2 dBTP"), -27, 2, true, -2, 0},
                {tr("Cinema trailer: 85 Leq(M)"), 0, 1, false, 0, 85},
                {tr("Cinema advertising: 82 Leq(M)"), 0, 1, false, 0, 82},
                {tr("Measured only"), 0, 1, false, 0, 0}};
            QStringList names;
            for (const Standard& st : standards) names << st.name;
            bool ok = false;
            const QString picked = QInputDialog::getItem(this, tr("Loudness Report"), tr("Measure the sound against:"), names,
                                                         std::clamp(appSettings().value("loudnessReport/standard", 0).toInt(), 0, int(names.size()) - 1),
                                                         false, &ok);
            if (!ok) return;
            const int i = int(names.indexOf(picked));
            appSettings().setValue("loudnessReport/standard", i);
            QString path = exportFileName(state_, this, tr("Save Loudness Report"),
                                          QString::fromStdString(state_->sequence()->name) + ".loudness.pdf",
                                          tr("PDF (*.pdf)"));
            if (path.isEmpty()) return;
            if (path.endsWith(".pdf", Qt::CaseInsensitive)) path.chop(4);
            LoudnessReportSpec spec;
            spec.title = state_->sequence()->name;
            spec.targetName = standards[size_t(i)].name.section(':', 0, 0).toStdString();
            spec.target = standards[size_t(i)].target;
            spec.tolerance = standards[size_t(i)].tolerance;
            spec.dialogueGated = standards[size_t(i)].dialogue;
            spec.peakCeiling = standards[size_t(i)].ceiling;
            spec.leqmLimit = standards[size_t(i)].leqm;
            loudnessReport(spec, path);
        })->setObjectName(QStringLiteral("loudnessReport"));
    add(seqM, QT_TR_NOOP("Analyse HDR &Light Levels…"), QKeySequence(), [this] { analyseHdrLightLevels(); })->setObjectName(QStringLiteral("analyseHdrLightLevels"));
    add(seqM, QT_TR_NOOP("Next Marker"), QKeySequence("Shift+M"), [this] { jumpMarker(true); });
    add(seqM, QT_TR_NOOP("Previous Marker"), QKeySequence("Ctrl+Shift+M"), [this] { jumpMarker(false); });
    add(seqM, QT_TR_NOOP("Clear Marker at Playhead"), QKeySequence("Ctrl+Alt+M"), [this] {
        FrameTime t = state_->playhead();
        state_->edit(tr("Clear Marker"), [t](Project&, Sequence& s) { return edit::removeMarkerAt(s, t); });
    });
    seqM->addSeparator();
    snapping_ = add(seqM, QT_TR_NOOP("S&napping"), QKeySequence(Qt::Key_S), [this] { state_->setSnapping(snapping_->isChecked()); });
    snapping_->setCheckable(true);
    snapping_->setChecked(true);
    {
        // Lines over clips for volume and opacity, with their keyframes.
        const bool volume = appSettings().value("timeline/volumeLines", true).toBool();
        const bool opacity = appSettings().value("timeline/opacityLines", false).toBool();
        timeline_->setShowVolumeLines(volume);
        timeline_->setShowOpacityLines(opacity);
        QAction* v = add(seqM, QT_TR_NOOP("Show Clip &Volume"), QKeySequence(), [this](bool on) {
            timeline_->setShowVolumeLines(on);
            appSettings().setValue("timeline/volumeLines", on);
        });
        v->setCheckable(true);
        v->setChecked(volume);
        v->setObjectName(QStringLiteral("showVolumeLines"));
        v->setToolTip(tr("Draw each audio clip's volume as a line: drag it, Ctrl/Cmd-click to add a keyframe, Alt-click a keyframe to delete it"));
        QAction* o = add(seqM, QT_TR_NOOP("Show Clip &Opacity"), QKeySequence(), [this](bool on) {
            timeline_->setShowOpacityLines(on);
            appSettings().setValue("timeline/opacityLines", on);
        });
        o->setCheckable(true);
        o->setChecked(opacity);
        o->setObjectName(QStringLiteral("showOpacityLines"));
        const bool trackAuto = appSettings().value("timeline/trackAutomation", false).toBool();
        timeline_->setShowTrackAutomation(trackAuto);
        QAction* a = add(seqM, QT_TR_NOOP("Show &Track Automation"), QKeySequence(), [this](bool on) {
            timeline_->setShowTrackAutomation(on);
            appSettings().setValue("timeline/trackAutomation", on);
        });
        a->setCheckable(true);
        a->setChecked(trackAuto);
        a->setObjectName(QStringLiteral("showTrackAutomation"));
        a->setToolTip(tr("Draw each audio track's volume automation across its row: drag the line or a point, Ctrl/Cmd-click to add a "
                         "point, Alt-click a point to delete it"));
    }
    {
        const bool durations = appSettings().value("timeline/clipDurations", false).toBool();
        timeline_->setShowClipDurations(durations);
        QAction* a = add(seqM, QT_TR_NOOP("Show Clip &Durations"), QKeySequence(), [this](bool on) {
            timeline_->setShowClipDurations(on);
            appSettings().setValue("timeline/clipDurations", on);
        });
        a->setCheckable(true);
        a->setChecked(durations);
        a->setObjectName(QStringLiteral("showClipDurations"));
    }
    {
        const bool normalize = appSettings().value("timeline/normalizeWaveforms", false).toBool();
        timeline_->setNormalizeWaveforms(normalize);
        QAction* a = add(seqM, QT_TR_NOOP("Normalise Waveforms"), QKeySequence(), [this](bool on) {
            timeline_->setNormalizeWaveforms(on);
            appSettings().setValue("timeline/normalizeWaveforms", on);
        });
        a->setCheckable(true);
        a->setChecked(normalize);
        a->setObjectName(QStringLiteral("normalizeWaveforms"));
        a->setToolTip(tr("Draw each audio clip's waveform to the full height from its own loudest point (quiet sound becomes "
                         "readable; the clip's level no longer scales it)"));
    }
    {
        const bool dups = appSettings().value("timeline/duplicateFrames", false).toBool();
        timeline_->setShowDuplicateFrames(dups);
        QAction* a = add(seqM, QT_TR_NOOP("Show &Duplicate Frame Markers"), QKeySequence(), [this](bool on) {
            timeline_->setShowDuplicateFrames(on);
            appSettings().setValue("timeline/duplicateFrames", on);
        });
        a->setCheckable(true);
        a->setChecked(dups);
        a->setObjectName(QStringLiteral("showDuplicateFrames"));
        a->setToolTip(tr("Mark video frames used more than once in the sequence with a stripe, one colour per file"));
    }
    add(seqM, QT_TR_NOOP("Zoom &In"), QKeySequence(Qt::Key_Equal), [this] { timeline_->zoomIn(); });
    add(seqM, QT_TR_NOOP("Zoom &Out"), QKeySequence(Qt::Key_Minus), [this] { timeline_->zoomOut(); });
    add(seqM, QT_TR_NOOP("Zoom to &Fit"), QKeySequence(Qt::Key_Backslash), [this] { timeline_->zoomToFit(); });

    // ---- Playback
    QMenu* play = menuIn(menuBar(), QT_TR_NOOP("&Playback"));
    {
        // Hardware decoding (on by default; MONTAGE_HWACCEL=off overrides the saved choice: Preferences, Playback).
        const bool hw = prefs::toggle(QStringLiteral("playback/hardwareDecoding"));
        setHwDecodeMode(hw ? HwDecodeMode::Auto : HwDecodeMode::Off);
        setExactYcbcr(prefs::toggle(QStringLiteral("playback/exactYcbcr")));  // (Preferences, Playback)
        QAction* a = add(play, QT_TR_NOOP("&Hardware Decoding"), QKeySequence(), [this](bool on) {
            if (!mayChange(this, QStringLiteral("playback/hardwareDecoding"))) {
                if (auto* self = findChild<QAction*>(QStringLiteral("hardwareDecoding"))) self->setChecked(hwDecodeMode() != HwDecodeMode::Off);
                return;
            }
            setHwDecodeMode(on ? HwDecodeMode::Auto : HwDecodeMode::Off);
            prefs::set(QStringLiteral("playback/hardwareDecoding"), on);
            MediaPool::instance().clear();  // reopen decoders with the new setting
            syncProgram();
            program_->seek(state_->playhead());
            statusBar()->showMessage(on ? tr("Hardware decoding on: video decodes on the GPU or media engine where supported")
                                        : tr("Hardware decoding off: all video decodes on the CPU"),
                                     5000);
        });
        a->setObjectName(QStringLiteral("hardwareDecoding"));
        a->setCheckable(true);
        a->setChecked(hw);
        a->setToolTip(tr("Decode H.264, HEVC, VP9, AV1 and ProRes on the GPU or media engine "
                         "(VideoToolbox, D3D11, NVDEC, VAAPI) where supported"));
        // GPU rendering (on by default where there is a GPU; MONTAGE_GPU=off overrides it): the program monitor's frames,
        // Render In to Out's and exports' are composited and graded on the GPU, what it cannot draw on the CPU as before.
        // The GPU is set up only when it is wanted (a driver that misbehaves is out of the way once it is turned off). A
        // launch that ended while the GPU was being set up or drawing its first frame (a driver crash takes Montage with
        // it) leaves it off the next time.
        // (Where a facility file or MONTAGE_GPU keeps it on, the setting cannot be turned off: the launches after one
        // that closed while starting it keep it off all the same, until nothing keeps it on.)
        std::string why;
        const QString gpuFixed = prefs::fixedBy(QStringLiteral("playback/gpuRendering"));
        if (gpuFixed.isEmpty()) appSettings().remove("playback/gpuKeptOff");
        bool wantGpu = prefs::toggle(QStringLiteral("playback/gpuRendering"));
        const bool closedStarting = appSettings().value("playback/gpuStarting", false).toBool();
        if (wantGpu && (closedStarting || appSettings().value("playback/gpuKeptOff", false).toBool())) {
            wantGpu = false;
            appSettings().remove("playback/gpuStarting");
            if (!prefs::set(QStringLiteral("playback/gpuRendering"), false) || !gpuFixed.isEmpty()) {
                appSettings().setValue("playback/gpuKeptOff", true);
                why = tr("kept off because Montage closed while starting it, though %1 asks for it on").arg(gpuFixed).toStdString();
            } else {
                why = tr("turned off because Montage closed while starting it last time; turn it on again in the Playback menu").toStdString();
            }
            QTimer::singleShot(0, this, [this, why] {
                statusBar()->showMessage(tr("GPU rendering is off: %1").arg(QString::fromStdString(why)), 15000);
            });
        }
        if (wantGpu && crash::safeStart().on) {
            wantGpu = false;  // (for this session: the setting is kept)
            why = tr("safe mode; it is used again when Montage next starts").toStdString();
        }
        // (Where its shaders have yet to be built, for seconds, the window opens meanwhile: gpu::startsSlowly.)
        const bool later = wantGpu && gpu::startsSlowly();
        // (And where the device has yet to be started, which takes a while on any system, it is once the window has been
        // drawn. Where that has been done, as a window opened again finds it, what came of it is known at once.)
        const bool oncePainted = wantGpu && !later && !gpu::settled();
        const bool onGpu = wantGpu && !later && !oncePainted && startGpuGuarded(&why);
        program_->setGpuRendering(onGpu);
        QAction* g = add(play, QT_TR_NOOP("&GPU Rendering"), QKeySequence(), [](bool) {});
        g->setObjectName(QStringLiteral("gpuRendering"));
        g->setCheckable(true);
        g->setChecked(onGpu || later || oncePainted);
        auto describe = [g](const std::string& problem) {
            g->setToolTip(problem.empty() ? tr("Composite and grade on the GPU: the Program monitor, Render In to Out and exports; "
                                               "effects it has no GPU form for render on the CPU")
                                          : tr("No GPU rendering: %1").arg(QString::fromStdString(problem)));
        };
        describe(why);
        // Turned on once its shaders are built, unless it has been turned off by then.
        auto prepare = [this, g, describe] {
            const QString getting = tr("Getting GPU rendering ready, which this computer does once: frames render on the CPU until then");
            g->setToolTip(getting);
            QTimer::singleShot(0, this, [this, getting] {
                if (preparingGpu()) statusBar()->showMessage(getting, 15000);
            });
            prepareGpu([this, g, describe](bool ready, const std::string& why) {
                if (!g->isChecked()) return describe({});
                // (they could not be built: the device started here would try them all again, the window standing still
                // for as long, and fail as it did)
                std::string problem = why;
                const bool on = ready && startGpuGuarded(&problem);
                g->setChecked(on);
                describe(problem);
                program_->setGpuRendering(on);
            });
        };
        if (later) prepare();
        if (oncePainted)
            startGpuOncePainted([this, g, describe] {
                if (!g->isChecked()) return appSettings().remove("playback/gpuStarting");  // (turned off meanwhile)
                std::string problem;
                const bool on = startGpuGuarded(&problem);
                g->setChecked(on);
                describe(problem);
                program_->setGpuRendering(on);
            });
        connect(g, &QAction::triggered, this, [this, g, describe, prepare](bool on) {
            // (kept off after a launch that closed while starting it, though a facility file or MONTAGE_GPU keeps it on:
            // turned on as they ask, it is tried again, and not kept off from then on)
            const bool asLocked = on && prefs::toggle(QStringLiteral("playback/gpuRendering"));
            if (!asLocked && !mayChange(this, QStringLiteral("playback/gpuRendering"))) {
                g->setChecked(!on);
                return;
            }
            if (on) appSettings().remove("playback/gpuKeptOff");
            if (on && (preparingGpu() || gpu::startsSlowly())) {
                prefs::set(QStringLiteral("playback/gpuRendering"), true);
                prepare();
                return;
            }
            if (on) beginStartingGpu(), endStartingGpu();  // (its start still to come, or under way: ended first)
            std::string problem;
            if (on && !startGpuGuarded(&problem, true)) {
                g->setChecked(false);
                describe(problem);
                statusBar()->showMessage(tr("No GPU rendering: %1").arg(QString::fromStdString(problem)), 5000);
                return;
            }
            describe({});
            program_->setGpuRendering(on);
            prefs::set(QStringLiteral("playback/gpuRendering"), on);
            statusBar()->showMessage(on ? tr("GPU rendering on (%1): layers, transforms and colour effects draw on the GPU")
                                              .arg(QString::fromStdString(gpu::deviceName()))
                                        : tr("GPU rendering off: frames render on the CPU"),
                                     5000);
        });
        play->addSeparator();
    }
    {
        // Grain as Decoded: what an AV1 export carrying the grain as parameters shows once decoded (turned off by an
        // edit, as it shows the sequence as it was).
        QAction* grain = add(play, QT_TR_NOOP("Grain as Decoded"), QKeySequence(), [this](bool on) { showGrainAsDecoded(on); });
        grain->setObjectName(QStringLiteral("grainAsDecoded"));
        grain->setCheckable(true);
        grain->setToolTip(tr("The Program monitor shows each shot cleaned of its grain with the grain put back from AV1 film grain "
                             "parameters, as a player's decoder puts it back (paused frames at full resolution)"));
        for (auto sig : {&EditorState::projectChanged, &EditorState::sequenceSwitched})
            connect(state_, sig, this, [this] {
                if (program_->grainAsDecoded()) {
                    showGrainAsDecoded(false);
                    state_->message(tr("Grain as Decoded is off: the sequence changed"), 5000);
                }
            });
    }
    trimView_ = add(play, QT_TR_NOOP("Two-Up Trim View"), QKeySequence(), [](bool on) { appSettings().setValue("playback/twoUpTrim", on); });
    trimView_->setObjectName(QStringLiteral("twoUpTrim"));
    trimView_->setCheckable(true);
    trimView_->setChecked(appSettings().value("playback/twoUpTrim", true).toBool());
    trimView_->setToolTip(tr("While trimming, rolling, slipping or sliding, show the frames either side of the edit side by side"));
    QAction* drawings = add(play, QT_TR_NOOP("Show Review Drawings"), QKeySequence(), [this](bool on) {
        appSettings().setValue("playback/reviewDrawings", on);
        if (reviewOverlay_) reviewOverlay_->setShown(on);
    });
    drawings->setObjectName(QStringLiteral("showReviewDrawings"));
    drawings->setCheckable(true);
    drawings->setChecked(appSettings().value("playback/reviewDrawings", true).toBool());
    drawings->setToolTip(tr("Show what reviewers drew on a frame (notes imported from a review page) over the Program monitor at its marker"));
    // Frame lines from the footage's FDL (render/Fdl.h) over both monitors.
    QAction* frameLines = add(play, QT_TR_NOOP("Show Frame Lines"), QKeySequence(), [this](bool on) {
        appSettings().setValue("playback/frameLines", on);
        frameLines_ = on;
        for (MonitorPanel* m : {sourcePanel_, programPanel_})
            if (m) m->viewer()->update();
    });
    frameLines->setObjectName(QStringLiteral("showFrameLines"));
    frameLines->setCheckable(true);
    frameLines_ = appSettings().value("playback/frameLines", true).toBool();
    frameLines->setChecked(frameLines_);
    frameLines->setToolTip(tr("Show the framing chosen for the footage (its Framing Decision List: File > Import FDL) over the monitors"));
    if (sourcePanel_)
        sourcePanel_->viewer()->addOverlay([this](QPainter& p, const QRectF& r) {
            if (!frameLines_) return;
            if (const MediaItem* m = state_->sourceMedia() ? state_->project().findMedia(state_->sourceMedia()) : nullptr)
                paintFrameLines(p, r, mediaFrameLines(*m));
        });
    if (programPanel_)
        programPanel_->viewer()->addOverlay([this](QPainter& p, const QRectF& r) {
            if (!frameLines_) return;
            if (const Sequence* s = state_->sequence()) paintFrameLines(p, r, sequenceFrameLines(state_->project(), *s, state_->playhead()));
        });
    QAction* figures = add(play, QT_TR_NOOP("Show Playback Figures"), QKeySequence(), [this](bool on) {
        appSettings().setValue("playback/figures", on);
        if (programPanel_) programPanel_->setFiguresShown(on);
    });
    figures->setObjectName(QStringLiteral("showPlaybackFigures"));
    figures->setCheckable(true);
    figures->setChecked(appSettings().value("playback/figures", false).toBool());
    figures->setToolTip(tr("Show over the Program monitor how many frames playback showed late or not at all, and the resolution it plays at"));
    if (programPanel_) programPanel_->setFiguresShown(figures->isChecked());
    // HDR sequences as HDR on an HDR or EDR display (app/HdrSurface.h); elsewhere, and in builds without it, tone mapped.
    hdrViewer_ = add(play, QT_TR_NOOP("HDR Viewer"), QKeySequence(), [this](bool on) {
        if (!mayChange(this, QStringLiteral("playback/hdrViewer"))) {
            hdrViewer_->setChecked(!on);
            return;
        }
        prefs::set(QStringLiteral("playback/hdrViewer"), on);
        hdrMessageShown_ = false;
        applyHdrViewer();
    });
    hdrViewer_->setObjectName(QStringLiteral("hdrViewer"));
    hdrViewer_->setCheckable(true);
    hdrViewer_->setEnabled(hdrViewerBuilt());
    hdrViewer_->setChecked(hdrViewerBuilt() && prefs::toggle(QStringLiteral("playback/hdrViewer")));
    hdrViewer_->setToolTip(hdrViewerBuilt() ? tr("Show HDR sequences as HDR on an HDR display (macOS EDR, Windows with HDR switched on) "
                                                 "instead of tone mapped to SDR")
                                            : tr("This build has no HDR viewer (it needs Qt 6.7 or later)"));
    // (under it, while it is on: what the monitors show HDR pictures as, from the HDR surface's description)
    QAction* shownAs = play->addAction(QString());
    shownAs->setObjectName(QStringLiteral("hdrShownAs"));
    shownAs->setEnabled(false);
    shownAs->setVisible(false);
    // Video output: the Program picture alone, full screen here or on another display.
    QAction* fullScreen = add(play, QT_TR_NOOP("Full Screen Program"), QKeySequence("Ctrl+Shift+F"), [this] {
        if (cleanFeed_ && cleanFeed_->isVisible()) hideCleanFeed();
        else showCleanFeed(-1);
    });
    fullScreen->setObjectName(QStringLiteral("fullScreenProgram"));
    fullScreen->setToolTip(tr("The Program picture alone, full screen (Esc to leave)"));
    QMenu* output = menuIn(play, QT_TR_NOOP("Video Output"));
    output->setObjectName(QStringLiteral("videoOutputMenu"));
    connect(output, &QMenu::aboutToShow, this, [this, output] {
        output->clear();
        QAction* off = output->addAction(tr("Off"), this, [this] { hideCleanFeed(); });
        off->setCheckable(true);
        off->setChecked(!cleanFeed_ || !cleanFeed_->isVisible());
        const QList<QScreen*> screens = QGuiApplication::screens();
        for (int i = 0; i < screens.size(); ++i) {
            const QRect g = screens[i]->geometry();
            QAction* a = output->addAction(tr("Screen %1: %2 (%3 × %4)").arg(i + 1).arg(screens[i]->name()).arg(g.width()).arg(g.height()),
                                           this, [this, i] { showCleanFeed(i); });
            a->setCheckable(true);
            a->setChecked(cleanFeed_ && cleanFeed_->isVisible() && cleanFeed_->screen() == screens[i]);
        }
        output->addSeparator();
        output->addAction(referenceOutputAction_);
        output->addAction(remoteReviewAction_);
        output->addAction(remoteGradeAction_);
        output->addSeparator();
        output->addAction(monitorCalibrationAction_);
    });
    // To a broadcast monitor: SDI/HDMI through a DeckLink card, or NDI (render/ReferenceOutput.h).
    referenceOutput_ = new ReferenceOutputController(program_, this);
    referenceOutputAction_ = new QAction(tr("Reference Output…"), this);
    referenceOutputAction_->setObjectName(QStringLiteral("referenceOutput"));
    referenceOutputAction_->setToolTip(tr("The Program to a broadcast monitor through a DeckLink card (SDI or HDMI) or over NDI"));
    referenceOutputAction_->setCheckable(true);
    connect(referenceOutputAction_, &QAction::triggered, this, [this] {
        referenceOutputAction_->setChecked(referenceOutput_->running());
        showReferenceOutput();
    });
    connect(referenceOutput_, &ReferenceOutputController::runningChanged, referenceOutputAction_, &QAction::setChecked);
    addAction(referenceOutputAction_);
    if (liveLink_)
        liveLink_->addAppTool(ReferenceOutputController::toolJson(), [this](const QJsonObject& args, QJsonObject& structured, bool& isError) {
            return referenceOutput_->runTool(args, structured, isError);
        });
    // To reviewers elsewhere, streamed live (render/RemoteReview.h, render/WebRtcReview.h); their notes come back as markers.
    // Decks under Sony 9-pin control, Montage answering as one, and the Program chasing LTC (app/DeckControl.h).
    if (!deckControl_) deckControl_ = new DeckController(state_, program_, this);
    if (liveLink_)
        liveLink_->addAppTool(DeckController::toolJson(), [this](const QJsonObject& args, QJsonObject& structured, bool& isError) {
            return deckControl_->runTool(args, structured, isError);
        });
    // Stills from a camera on USB (File › Tethered Capture).
    if (liveLink_)
        liveLink_->addAppTool(TetherDialog::toolJson(), [this](const QJsonObject& args, QJsonObject& structured, bool& isError) {
            return tetherDialogOf(this, state_)->runTool(args, structured, isError);
        });
    // Live feeds recorded (File › Capture), ST 2110 streams among them.
    if (liveLink_)
        liveLink_->addAppTool(CaptureDialog::toolJson(), [this](const QJsonObject& args, QJsonObject& structured, bool& isError) {
            const QString action = args.value("action").toString();
            if (action == QLatin1String("live")) return liveTool(args, structured, isError);
            if (action == QLatin1String("multiview")) return multiviewer()->runTool(args, structured, isError);
            return captureDialog()->runTool(args, structured, isError);
        });
    remoteReview_ = new RemoteReviewController(program_, this);
    remoteReviewAction_ = new QAction(tr("Remote Review…"), this);
    remoteReviewAction_->setObjectName(QStringLiteral("remoteReview"));
    remoteReviewAction_->setToolTip(tr("Stream the Program live to reviewers elsewhere, over SRT or to any web browser, with a passphrase; their notes come back as markers"));
    remoteReviewAction_->setCheckable(true);
    connect(remoteReviewAction_, &QAction::triggered, this, [this] {
        remoteReviewAction_->setChecked(remoteReview_->running());
        showRemoteReview();
    });
    connect(remoteReview_, &RemoteReviewController::runningChanged, remoteReviewAction_, &QAction::setChecked);
    connect(remoteReview_, &RemoteReviewController::markersReceived, this,
            [this](Id seq, const std::vector<output::RemoteMarker>& markers) { applyRemoteMarkers(seq, markers); });
    addAction(remoteReviewAction_);
    // A client's Montage (or a second colourist's) following this one live, or this one following (render/RemoteGrade.h).
    {
        RemoteGradeHooks hooks;
        hooks.viewer = [this] {
            QJsonObject o;
            if (programPanel_) {
                ViewerWidget* v = programPanel_->viewer();
                o["exposure"] = v->exposureView();
                o["wipe"] = v->comparing();
                o["split"] = v->split();
            }
            if (scopes_) o["scope"] = int(scopes_->mode());
            return o;
        };
        hooks.compare = [this] { return programPanel_ && programPanel_->viewer()->comparing() ? programPanel_->viewer()->compareImage() : QImage(); };
        hooks.applyViewer = [this](const QJsonObject& o, const QImage& compare) {
            if (programPanel_) {
                if (auto* exposure = programPanel_->findChild<QComboBox*>(QStringLiteral("exposureView")))
                    exposure->setCurrentIndex(std::clamp(o.value("exposure").toInt(), 0, exposure->count() - 1));
                ViewerWidget* v = programPanel_->viewer();
                if (o.value("wipe").toBool() && !compare.isNull()) {
                    v->setCompare(compare, tr("Colourist's wipe"));
                    v->setSplit(o.value("split").toDouble(0.5));
                } else if (v->comparing() && v->compareLabel() == tr("Colourist's wipe")) {
                    v->clearCompare();
                }
            }
            const int scope = o.value("scope").toInt(-1);
            if (scopes_ && scope >= 0 && scope <= int(ScopesWidget::Mode::Chromaticity)) scopes_->setMode(ScopesWidget::Mode(scope));
        };
        hooks.notes = [this](Id seq, const std::vector<output::RemoteMarker>& markers) { applyRemoteMarkers(seq, markers, tr("Notes from Remote Grading")); };
        remoteGrade_ = new RemoteGradeController(state_, program_, std::move(hooks), this);
        remoteGrade_->setObjectName(QStringLiteral("remoteGradeController"));
        if (programPanel_) {
            ViewerWidget* v = programPanel_->viewer();
            remoteGrade_->watchViewer(v, [v] { return v->imageRect(); });
            v->addOverlay([this](QPainter& p, const QRectF& r) {
                if (remoteGrade_) remoteGrade_->paintOverlay(p, r);
            });
            connect(remoteGrade_, &RemoteGradeController::pointersChanged, v, qOverload<>(&QWidget::update));
            // Reviewers in a browser pointing at the picture.
            v->addOverlay([this](QPainter& p, const QRectF& r) {
                if (remoteReview_) remoteReview_->paintOverlay(p, r);
            });
            connect(remoteReview_, &RemoteReviewController::pointersChanged, v, qOverload<>(&QWidget::update));
        }
        remoteGradeAction_ = new QAction(tr("Remote Grading…"), this);
        remoteGradeAction_->setObjectName(QStringLiteral("remoteGrade"));
        remoteGradeAction_->setToolTip(tr("Another Montage with its own media follows this one's grade, playhead and viewer live (or this one follows another)"));
        remoteGradeAction_->setCheckable(true);
        connect(remoteGradeAction_, &QAction::triggered, this, [this] {
            remoteGradeAction_->setChecked(remoteGrade_->mode() != RemoteGradeController::Mode::Off);
            showRemoteGrade();
        });
        connect(remoteGrade_, &RemoteGradeController::modeChanged, this,
                [this] { remoteGradeAction_->setChecked(remoteGrade_->mode() != RemoteGradeController::Mode::Off); });
        addAction(remoteGradeAction_);
        if (liveLink_)
            liveLink_->addAppTool(RemoteGradeController::toolJson(), [this](const QJsonObject& args, QJsonObject& structured, bool& isError) {
                return remoteGrade_->runTool(args, structured, isError);
            });
    }
    // Each display's calibration LUT, and the patch generator calibration software measures them through.
    patchGenerator_ = new PatchGenerator(referenceOutput_, this, this);
    monitorCalibrationAction_ = new QAction(tr("Monitor Calibration…"), this);
    monitorCalibrationAction_->setObjectName(QStringLiteral("monitorCalibrationAction"));
    monitorCalibrationAction_->setToolTip(tr("A calibration LUT for each display and the reference output, and a patch generator for calibration software"));
    connect(monitorCalibrationAction_, &QAction::triggered, this, [this] { showMonitorCalibration(); });
    addAction(monitorCalibrationAction_);
    if (liveLink_)
        liveLink_->addAppTool(MonitoringPanel::toolJson(), [this](const QJsonObject& args, QJsonObject& structured, bool& isError) {
            return monitoring_->runTool(args, structured, isError);
        });
    if (liveLink_)
        liveLink_->addAppTool(MonitoringPanel::deviceToolJson(), [this](const QJsonObject& args, QJsonObject& structured, bool& isError) {
            return monitoring_->runDeviceTool(args, structured, isError);
        });
    if (liveLink_)
        liveLink_->addAppTool(RemoteReviewController::toolJson(), [this](const QJsonObject& args, QJsonObject& structured, bool& isError) {
            return remoteReview_->runTool(args, structured, isError);
        });
    // How ambisonic sound (core/Ambisonics.h) is heard: binaurally on headphones, or as stereo on speakers.
    {
        QMenu* ambiM = menuIn(play, QT_TR_NOOP("Ambisonic Monitoring"));
        ambiM->setObjectName(QStringLiteral("ambisonicMonitorMenu"));
        auto* group = new QActionGroup(ambiM);
        const bool binaural = appSettings().value("playback/ambisonicBinaural", true).toBool();
        program_->setAmbisonicBinaural(binaural);
        for (const bool b : {true, false}) {
            QAction* a = ambiM->addAction(b ? tr("Binaural (Headphones)") : tr("Stereo (Speakers)"), this, [this, b] {
                program_->setAmbisonicBinaural(b);
                appSettings().setValue("playback/ambisonicBinaural", b);
            });
            a->setObjectName(b ? QStringLiteral("ambisonicBinaural") : QStringLiteral("ambisonicStereo"));
            a->setCheckable(true);
            a->setChecked(b == binaural);
            group->addAction(a);
        }
        // The head heard through binaurally: a model, a measured dummy head, or a personal set (SOFA files).
        ambiM->addSeparator();
        auto* heads = new QActionGroup(ambiM);
        struct Head {
            const char* name;
            QString text;
            QString choice;  // "?" asks for a file
        };
        const Head choices[] = {{"hrtfHead", tr("Spherical Head Model"), QString()},
                                {"hrtfKu100", tr("Measured Head (SADIE II KU100)"), QStringLiteral("ku100")},
                                {"hrtfFile", tr("Personal HRTF (SOFA File)..."), QStringLiteral("?")}};
        for (const Head& h : choices) {
            QAction* a = ambiM->addAction(h.text, this, [this, choice = h.choice] {
                QString c = choice;
                if (c == "?") {
                    c = QFileDialog::getOpenFileName(this, tr("Personal HRTF"), QString(), tr("SOFA files (*.sofa *.zip)"));
                    if (c.isEmpty()) return;
                }
                setBinauralHrtfChoice(c);
            });
            a->setObjectName(QString::fromLatin1(h.name));
            a->setCheckable(true);
            a->setEnabled(h.choice.isEmpty() || sofaSupported());
            if (!sofaSupported() && !h.choice.isEmpty()) a->setToolTip(tr("This build of Montage cannot read SOFA files (libmysofa)"));
            heads->addAction(a);
        }
        // Checked as chosen now (automation can choose too).
        auto showChoice = [ambiM] {
            const std::string c = binauralHrtf();
            ambiM->findChild<QAction*>(QStringLiteral("hrtfHead"))->setChecked(c.empty());
            ambiM->findChild<QAction*>(QStringLiteral("hrtfKu100"))->setChecked(c == "ku100");
            QAction* file = ambiM->findChild<QAction*>(QStringLiteral("hrtfFile"));
            file->setChecked(!c.empty() && c != "ku100");
            file->setText(!c.empty() && c != "ku100" ? tr("Personal HRTF (%1)...").arg(QFileInfo(QString::fromStdString(c)).fileName())
                                                     : tr("Personal HRTF (SOFA File)..."));
        };
        connect(ambiM, &QMenu::aboutToShow, this, showChoice);
        const QString saved = appSettings().value("playback/binauralHrtf").toString();
        if (!saved.isEmpty() && !setBinauralHrtfChoice(saved, true)) appSettings().remove("playback/binauralHrtf");
        showChoice();
    }
    // How the Program monitor shows a stereo 3D sequence's two eyes (render/Stereo.h).
    QMenu* stereoM = menuIn(play, QT_TR_NOOP("Stereo 3D View"));
    stereoM->setObjectName(QStringLiteral("stereoViewMenu"));
    stereoM->setToolTip(tr("For stereoscopic 3D sequences: one eye, red-cyan anaglyph, both eyes, or where they differ"));
    {
        auto* group = new QActionGroup(stereoM);
        const QString saved = appSettings().value("playback/stereoView", "left").toString();
        StereoView initial = StereoView::Left;
        stereoViewFromName(saved.toStdString(), initial);
        program_->setStereoView(initial);
        const std::pair<StereoView, QString> views[] = {
            {StereoView::Left, tr("Left Eye")},
            {StereoView::Right, tr("Right Eye")},
            {StereoView::Anaglyph, tr("Anaglyph (Red-Cyan)")},
            {StereoView::SideBySideHalf, tr("Side by Side")},
            {StereoView::TopBottomHalf, tr("Top and Bottom")},
            {StereoView::Difference, tr("Difference")},
        };
        for (const auto& [view, label] : views) {
            QAction* a = stereoM->addAction(label, this, [this, view = view] {
                program_->setStereoView(view);
                appSettings().setValue("playback/stereoView", QString::fromStdString(stereoViewName(view)));
            });
            a->setObjectName(QStringLiteral("stereoView_") + QString::fromStdString(stereoViewName(view)));
            a->setCheckable(true);
            a->setChecked(view == initial);
            group->addAction(a);
        }
    }
    // What the timecode readouts count in (EditorState.h counterDisplay).
    QMenu* counterM = menuIn(play, QT_TR_NOOP("Counter"));
    counterM->setObjectName(QStringLiteral("counterMenu"));
    counterM->setToolTip(tr("Timecode, or feet and frames in the sequence's film gauge (Sequence Settings)"));
    {
        auto* group = new QActionGroup(counterM);
        const std::pair<Counter, QString> counters[] = {
            {Counter::Timecode, tr("Timecode")},
            {Counter::Feet, tr("Feet and Frames")},
            {Counter::FeetFromPicture, tr("Feet and Frames from the First Picture")},
        };
        const char* names[] = {"counterTimecode", "counterFeet", "counterFeetFromPicture"};
        for (const auto& [counter, label] : counters) {
            QAction* a = counterM->addAction(label, this, [this, counter = counter] {
                setCounterDisplay(counter);
                emit state_->projectChanged();
            });
            a->setObjectName(QLatin1String(names[int(counter)]));
            a->setCheckable(true);
            a->setChecked(counter == counterDisplay());
            group->addAction(a);
        }
    }
    play->addSeparator();
    add(play, QT_TR_NOOP("&Play / Pause"), QKeySequence(Qt::Key_Space), [this] { activeController()->togglePlay(); });
    // In Trim mode J, K and L trim the selected edit as it plays (dynamic trimming).
    add(play, QT_TR_NOOP("Shuttle &Reverse"), QKeySequence(Qt::Key_J), [this] {
        if (!shuttleTrim(-1)) activeController()->shuttle(-1);
    })->setObjectName(QStringLiteral("shuttleReverse"));
    add(play, QT_TR_NOOP("&Stop"), QKeySequence(Qt::Key_K), [this] {
        if (!stopTrimShuttle()) activeController()->shuttle(0);
    })->setObjectName(QStringLiteral("shuttleStop"));
    add(play, QT_TR_NOOP("Shuttle &Forward"), QKeySequence(Qt::Key_L), [this] {
        if (!shuttleTrim(1)) activeController()->shuttle(1);
    })->setObjectName(QStringLiteral("shuttleForward"));
    play->addSeparator();
    add(play, QT_TR_NOOP("Step Back"), QKeySequence(Qt::Key_Left), [this] { activeController()->step(-1); });
    add(play, QT_TR_NOOP("Step Forward"), QKeySequence(Qt::Key_Right), [this] { activeController()->step(1); });
    add(play, QT_TR_NOOP("Back 5 Frames"), QKeySequence("Shift+Left"), [this] { activeController()->step(-5); });
    add(play, QT_TR_NOOP("Forward 5 Frames"), QKeySequence("Shift+Right"), [this] { activeController()->step(5); });
    add(play, QT_TR_NOOP("Previous Edit"), QKeySequence(Qt::Key_Up), withSeq([this] {
            program_->seek(edit::prevEdit(*state_->sequence(), state_->playhead()));
        }));
    add(play, QT_TR_NOOP("Next Edit"), QKeySequence(Qt::Key_Down), withSeq([this] {
            program_->seek(edit::nextEdit(*state_->sequence(), state_->playhead()));
        }));
    add(play, QT_TR_NOOP("Go to Start"), QKeySequence(Qt::Key_Home), [this] { activeController()->seek(0); });
    add(play, QT_TR_NOOP("Go to End"), QKeySequence(Qt::Key_End), [this] {
        const Sequence* s = activeController()->sequence();
        if (s) activeController()->seek(s->duration());
    });

    // ---- Tools (menu + toolbar)
    QMenu* toolsM = menuIn(menuBar(), QT_TR_NOOP("&Tools"));
    QToolBar* tb = addToolBar(tr("Tools"));
    tb->setObjectName("tools");
    tb->setMovable(false);
    tb->setToolButtonStyle(Qt::ToolButtonTextOnly);
    auto* group = new QActionGroup(this);
    const std::tuple<TimelineWidget::Tool, const char*, QString, Qt::Key> tools[] = {
        {TimelineWidget::Tool::Select, QT_TR_NOOP("Select"), tr("Selection tool: move, trim, select"), Qt::Key_V},
        {TimelineWidget::Tool::Razor, QT_TR_NOOP("Razor"), tr("Razor: cut clips (Shift = all tracks)"), Qt::Key_C},
        {TimelineWidget::Tool::Ripple, QT_TR_NOOP("Ripple"), tr("Ripple edit: trim and shift following clips"), Qt::Key_B},
        {TimelineWidget::Tool::Roll, QT_TR_NOOP("Roll"), tr("Rolling edit: move a cut between two clips"), Qt::Key_N},
        {TimelineWidget::Tool::Slip, QT_TR_NOOP("Slip"), tr("Slip: change a clip's content, not its position"), Qt::Key_Y},
        {TimelineWidget::Tool::Slide, QT_TR_NOOP("Slide"), tr("Slide: move a clip between its neighbours"), Qt::Key_U},
        {TimelineWidget::Tool::Hand, QT_TR_NOOP("Hand"), tr("Hand: pan the timeline"), Qt::Key_H},
    };
    for (const auto& [tool, name, tip, key] : tools) {
        TimelineWidget::Tool t = tool;
        QAction* a = add(toolsM, name, QKeySequence(key), [this, t] { timeline_->setTool(t); });
        a->setCheckable(true);
        a->setToolTip(QString("%1 (%2)").arg(tip, QKeySequence(key).toString()));
        group->addAction(a);
        tb->addAction(a);
        toolActions_.push_back({tool, a});
    }
    toolActions_.front().second->setChecked(true);
    connect(timeline_, &TimelineWidget::toolChanged, this, [this](TimelineWidget::Tool t) {
        for (auto& [tool, a] : toolActions_) a->setChecked(tool == t);
    });
    toolsM->addSeparator();
    // AI agents on the open project (MCP over the agent link).
    agentLinkAction_ = add(toolsM, QT_TR_NOOP("Let AI Agents Edit This Project"), QKeySequence(), [this] { setAgentLink(agentLinkAction_->isChecked()); });
    agentLinkAction_->setObjectName(QStringLiteral("agentLink"));
    agentLinkAction_->setCheckable(true);
    agentLinkAction_->setToolTip(tr("Claude and other MCP clients edit the project open here, each change one undo step"));
    add(toolsM, QT_TR_NOOP("Agent Link…"), QKeySequence(), [this] { agentLinkDialog(); })->setObjectName(QStringLiteral("agentLinkDialog"));
    // Scripts: those in the scripts folder, any other file, the console.
    QMenu* scriptsM = menuIn(toolsM, QT_TR_NOOP("&Scripts"));
    scriptsM->setObjectName(QStringLiteral("scriptsMenu"));
    connect(scriptsM, &QMenu::aboutToShow, this, [this, scriptsM] {
        scriptsM->clear();
        const QStringList found = listScripts();
        for (const QString& f : found) {
            QAction* a = scriptsM->addAction(QFileInfo(f).completeBaseName(), this, [this, f] {
                if (scripts_->running()) return state_->message(tr("A script is running"), 4000);
                scriptsDock_->show();
                scriptsDock_->raise();
                scripts_->runFile(f);
            });
            a->setToolTip(QDir::toNativeSeparators(f));
        }
        if (found.isEmpty()) scriptsM->addAction(tr("No Scripts in the Folder Yet"))->setEnabled(false);
        scriptsM->addSeparator();
        scriptsM->addAction(tr("Run Script…"), this, [this] {
            if (scripts_->running()) return state_->message(tr("A script is running"), 4000);
            QDir().mkpath(scriptsDirectory());
            const QString f = QFileDialog::getOpenFileName(this, tr("Run Script"), scriptsDirectory(),
                                                           tr("Scripts (*.lua *.py);;Lua scripts (*.lua);;Python scripts (*.py);;All files (*)"));
            if (f.isEmpty()) return;
            scriptsDock_->show();
            scriptsDock_->raise();
            scripts_->runFile(f);
        });
        scriptsM->addAction(tr("Script Console"), this, [this] {
            scriptsDock_->show();
            scriptsDock_->raise();
            scripts_->editor()->setFocus();
        });
        scriptsM->addAction(tr("Open Scripts Folder"), this, [] {
            QDir().mkpath(scriptsDirectory());
            QDesktopServices::openUrl(QUrl::fromLocalFile(scriptsDirectory()));
        });
    });
    add(toolsM, QT_TR_NOOP("Audio &Plugins…"), QKeySequence(), [this] {
        auto* dlg = new PluginManagerDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        connect(dlg, &PluginManagerDialog::pluginsChanged, effects_, &EffectsBrowser::reload);
        dlg->show();
    });
    add(toolsM, QT_TR_NOOP("Plug-in &Hosting…"), QKeySequence(), [this] { PluginManagerDialog::editHosting(this); });
    {
        // Where the AI models run (media/Inference.h): the GPU or NPU when there is one, or the processor only.
        // Provider libraries beside the program or in Montage's data folder are registered first.
        initInference();  // (the provider libraries, and the choice saved here, as the command line takes them too)
        InferenceMode saved = InferenceMode::Auto;
        parseInferenceMode(prefs::text(QStringLiteral("ai/inference")).toStdString(), saved);
        QMenu* runOn = menuIn(toolsM, QT_TR_NOOP("AI Models Run On"));
        runOn->setObjectName(QStringLiteral("aiRunOn"));
        auto* modes = new QActionGroup(this);
        const std::pair<InferenceMode, QString> choices[] = {
            {InferenceMode::Auto, tr("Automatic (the GPU when there is one)")},
            {InferenceMode::Efficient, tr("Power Saving (an NPU first)")},
            {InferenceMode::Cpu, tr("This Computer's Processor Only")},
        };
        for (const auto& [mode, label] : choices) {
            const InferenceMode m = mode;
            QAction* a = runOn->addAction(label, this, [this, m] {
                if (!mayChange(this, QStringLiteral("ai/inference"))) return;
                setInferenceMode(m);
                prefs::set(QStringLiteral("ai/inference"), QString::fromLatin1(inferenceModeName(m)));
                statusBar()->showMessage(tr("AI models opened from now on run %1").arg(m == InferenceMode::Cpu ? tr("on the processor")
                                                                                          : m == InferenceMode::Efficient ? tr("on an NPU when there is one")
                                                                                                                          : tr("on the GPU when there is one")),
                                         5000);
            });
            a->setObjectName(QStringLiteral("aiRunOn_") + QString::fromLatin1(inferenceModeName(m)));
            a->setCheckable(true);
            a->setChecked(m == saved);
            modes->addAction(a);
        }
        // While MONTAGE_INFERENCE says where models run, the choices are fixed (and say why); the one checked is the one
        // in effect (set in the Preferences window too, or kept by a facility's lock).
        auto fixChoices = [this, modes] {
            const bool fixed = inferenceModeOverridden();
            for (QAction* a : modes->actions()) {
                a->setChecked(a->objectName() == QStringLiteral("aiRunOn_") + QString::fromLatin1(inferenceModeName(inferenceMode())));
                a->setEnabled(!fixed);
                a->setToolTip(fixed ? tr("MONTAGE_INFERENCE=%1 is set: models run as it says").arg(QString::fromLatin1(inferenceModeName(inferenceMode())))
                                    : QString());
            }
        };
        fixChoices();
        connect(runOn, &QMenu::aboutToShow, this, fixChoices);
        runOn->setToolTipsVisible(true);
        runOn->addSeparator();
        runOn->addAction(tr("Devices…"), this, [this] {
            QStringList lines;
            for (const InferenceDevice& d : inferenceDevices())
                lines << QStringLiteral("%1 — %2%3").arg(QString::fromStdString(d.kind), QString::fromStdString(d.provider),
                                                         d.vendor.empty() ? QString() : QStringLiteral(" (%1)").arg(QString::fromStdString(d.vendor)));
            if (lines.isEmpty()) lines << tr("No AI runtime is loaded.");
            if (inferenceModeOverridden())
                lines << QString() << tr("MONTAGE_INFERENCE=%1 is set: models run as it says, whatever is chosen here.")
                                          .arg(QString::fromLatin1(inferenceModeName(inferenceMode())));
            if (inferenceFallbacks())
                lines << QString() << tr("%n model(s) went to the processor because the device would not take or run them: %1", "", inferenceFallbacks())
                                          .arg(QString::fromStdString(lastInferenceFallback()));
            if (const std::string e = lastInferenceLibraryError(); !e.empty())
                lines << QString() << tr("A provider library was not taken: %1").arg(QString::fromStdString(e));
            QMessageBox::information(this, tr("AI Devices"), tr("AI models can run on:") + "\n\n" + lines.join("\n"));
        })->setObjectName(QStringLiteral("aiDevices"));
    }
    tb->addSeparator();
    tb->addAction(snapping_);
    tb->addSeparator();
    tb->addAction(undo_);
    tb->addAction(redo_);

    // ---- Window & Help
    windowMenu_ = menuIn(menuBar(), QT_TR_NOOP("&Window"));
    for (QDockWidget* d : docks_) windowMenu_->addAction(d->toggleViewAction());
    windowMenu_->addSeparator();
    workspaceMenu_ = menuIn(windowMenu_, QT_TR_NOOP("&Workspaces"));
    workspaceGroup_ = new QActionGroup(this);
    for (int i = 0; i < builtInWorkspaces().size(); ++i) {
        const QString n = builtInWorkspaces()[i];
        QAction* a = add(workspaceMenu_, Name(workspaceTitle(n), n), QKeySequence(QStringLiteral("Alt+Shift+%1").arg(i + 1)), [this, n] { applyWorkspace(n); });
        a->setObjectName(QStringLiteral("workspace") + n);
        a->setData(n);
        a->setCheckable(true);
        workspaceGroup_->addAction(a);
        workspaceActions_.push_back(a);
    }
    workspaceCustomEnd_ = workspaceMenu_->addSeparator();
    add(workspaceMenu_, QT_TR_NOOP("&Save as New Workspace…"), QKeySequence(), [this] {
        bool ok = false;
        const QString n = QInputDialog::getText(this, tr("Save Workspace"), tr("Name:"), QLineEdit::Normal, QString(), &ok);
        if (ok && !saveWorkspace(n)) state_->message(tr("Choose a name other than a built-in workspace's"), 4000);
    })->setObjectName(QStringLiteral("saveWorkspace"));
    deleteWorkspaceMenu_ = menuIn(workspaceMenu_, QT_TR_NOOP("&Delete Workspace"));
    add(windowMenu_, QT_TR_NOOP("&Reset Workspace to Saved Layout"), QKeySequence(), [this] { resetLayout(); })->setObjectName(QStringLiteral("resetWorkspace"));
    windowMenu_->addSeparator();
    add(windowMenu_, QT_TR_NOOP("Next Panel"), QKeySequence(Qt::Key_F6), [this] { focusPanel(1); })->setObjectName(QStringLiteral("nextPanel"));
    add(windowMenu_, QT_TR_NOOP("Previous Panel"), QKeySequence("Shift+F6"), [this] { focusPanel(-1); })->setObjectName(QStringLiteral("previousPanel"));
    add(windowMenu_, QT_TR_NOOP("Next Tab in Panel"), QKeySequence("Ctrl+F6"), [this] { nextPanelTab(); })->setObjectName(QStringLiteral("nextPanelTab"));
    QAction* contrast = add(windowMenu_, QT_TR_NOOP("&High Contrast"), QKeySequence(), [this](bool on) { setHighContrast(on); });
    contrast->setObjectName(QStringLiteral("highContrast"));
    contrast->setCheckable(true);
    contrast->setChecked(theme::highContrast());
    QMenu* textSize = menuIn(windowMenu_, QT_TR_NOOP("Text &Size"));
    auto* textSizes = new QActionGroup(this);
    for (const int percent : {100, 125, 150, 175, 200}) {
        QAction* a = add(textSize, Name(tr("%1 %").arg(percent), QStringLiteral("%1 %").arg(percent)), QKeySequence(), [this, percent] { setTextScale(percent / 100.0); });
        a->setObjectName(QStringLiteral("textSize%1").arg(percent));
        a->setCheckable(true);
        a->setChecked(std::lround(theme::textScale() * 100) == percent);
        textSizes->addAction(a);
    }
    // The interface's language, from the next start (every window is built in it).
    QMenu* languageMenu = menuIn(windowMenu_, QT_TR_NOOP("&Language"));
    languageMenu->setObjectName(QStringLiteral("languageMenu"));
    auto* languages = new QActionGroup(this);
    const QString chosenLanguage = language::chosen();
    std::vector<language::Language> choices{{QString(), tr("System Language")}};
    for (const language::Language& l : language::available()) choices.push_back(l);
    for (const language::Language& l : choices) {
        if (l.code == QLatin1String("pseudo")) languageMenu->addSeparator();
        QAction* a = add(languageMenu, Name(l.code.isEmpty() ? l.name : l.label(), l.code.isEmpty() ? QStringLiteral("System Language") : l.code), QKeySequence(), [this, l] {
            language::choose(l.code);
            const QString name = l.code.isEmpty() ? language::displayName(language::resolve(QString())) : l.name;
            state_->message(language::resolve(l.code) == language::installed()
                                ? tr("Montage is in %1").arg(name)
                                : tr("Montage will be in %1 the next time it starts").arg(name),
                            6000);
        });
        a->setObjectName(QStringLiteral("language_%1").arg(l.code.isEmpty() ? QStringLiteral("system") : l.code));
        if (!l.code.isEmpty() && l.code != QLatin1String("pseudo")) language::keepUntranslated(a);  // (each in itself)
        a->setCheckable(true);
        a->setChecked(l.code == chosenLanguage);
        languages->addAction(a);
    }
    workspaceBar_ = new QTabBar(this);
    workspaceBar_->setObjectName(QStringLiteral("workspaceBar"));
    workspaceBar_->setDrawBase(false);
    workspaceBar_->setExpanding(false);
    workspaceBar_->setToolTip(tr("Workspaces: the panels laid out for a task (Alt+Shift+1 to 6)"));
    statusBar()->insertPermanentWidget(0, workspaceBar_);
    connect(workspaceBar_, &QTabBar::currentChanged, this, [this](int i) {
        if (!syncingWorkspace_ && i >= 0) applyWorkspace(workspaceBar_->tabData(i).toString());
    });
    syncWorkspaceUi();
    QMenu* help = menuIn(menuBar(), QT_TR_NOOP("&Help"));
    add(help, QT_TR_NOOP("&Manual"), QKeySequence(), [this] { HelpManual::open(this); })->setObjectName(QStringLiteral("showManual"));
    // (the panel the keyboard is in: its section of the manual)
    add(help, QT_TR_NOOP("Manual for This &Panel"), QKeySequence(Qt::SHIFT | Qt::Key_F1), [this] {
        HelpManual::openFor(this, QApplication::focusWidget());
    })->setObjectName(QStringLiteral("manualForPanel"));
    add(help, QT_TR_NOOP("&Release Notes"), QKeySequence(), [this] { HelpManual::open(this)->showPage(QStringLiteral("release-notes")); })
        ->setObjectName(QStringLiteral("showReleaseNotes"));
    add(help, QT_TR_NOOP("Known &Issues"), QKeySequence(), [this] { HelpManual::open(this)->showPage(QStringLiteral("known-issues")); })
        ->setObjectName(QStringLiteral("showKnownIssues"));
    add(help, QT_TR_NOOP("&Keyboard Shortcuts"), QKeySequence(Qt::Key_F1), [this] { showShortcuts(); });
    add(help, QT_TR_NOOP("&Find Command…"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P), [this] {
        // (made each time: the commands, effects and presets as they are now)
        auto* finder = new CommandFinder(this);
        finder->setAttribute(Qt::WA_DeleteOnClose);
        connect(finder, &CommandFinder::applyRequested, this, &MainWindow::applyFromBrowser);
        finder->open();
    })->setObjectName(QStringLiteral("findCommand"));
    add(help, QT_TR_NOOP("Hardware &Self-Test…"), QKeySequence(), [this] {
        // (one at a time: shown again, with its last report, when asked again)
        startGraphicsNow();  // (it measures with the device there is)
        SelfTestDialog* d = findChild<SelfTestDialog*>();
        if (!d) d = new SelfTestDialog(this);
        d->show();
        d->raise();
        d->activateWindow();
    })->setObjectName("hardwareSelfTest");
    add(help, QT_TR_NOOP("Start &Window…"), QKeySequence(), [this] { showStartWindow(); })->setObjectName(QStringLiteral("showStartWindow"));
    add(help, QT_TR_NOOP("&Licences…"), QKeySequence(), [this] { LicencesDialog(this).exec(); })->setObjectName("showLicences");
    add(help, QT_TR_NOOP("About &Qt"), QKeySequence(), [] { QApplication::aboutQt(); });
    add(help, QT_TR_NOOP("&About Montage"), QKeySequence(), [this] { about(); });

    // Timeline context menus reuse the actions.
    auto* sep1 = new QAction(this);
    sep1->setSeparator(true);
    auto* sep2 = new QAction(this);
    sep2->setSeparator(true);
    auto* sep3 = new QAction(this);
    sep3->setSeparator(true);
    timeline_->setClipContextActions({cut, copy, pasteA, dup, sep1, del, rdel, sep2, enable, link, unlink, speed, trans, nest, roleMenu_->menuAction(), sep3});
    auto* closeGap = new QAction(tr("Close Gap"), this);
    connect(closeGap, &QAction::triggered, this, [this] {
        auto t = timeline_->contextTrack();
        if (!t) return;
        TrackRef ref = *t;
        FrameTime f = timeline_->contextFrame();
        state_->apply(tr("Close Gap"), [ref, f](Project& p, Sequence& s) { return edit::closeGap(p, s, ref, f); });
    });
    auto* pasteHere = new QAction(tr("Paste Here"), this);
    connect(pasteHere, &QAction::triggered, this, [this] {
        state_->setPlayhead(timeline_->contextFrame());
        paste(false);
    });
    auto* roomTone = new QAction(tr("Fill Gap with Room Tone"), this);
    roomTone->setObjectName(QStringLiteral("fillRoomTone"));
    connect(roomTone, &QAction::triggered, this, [this] {
        auto t = timeline_->contextTrack();
        if (!t || t->kind != TrackKind::Audio) {
            state_->message(tr("Room tone fills a gap on an audio track"));
            return;
        }
        fillRoomTone(*t, timeline_->contextFrame());
    });
    timeline_->setEmptyContextActions({pasteHere, closeGap, roomTone});
}

void MainWindow::updateActions() {
    undo_->setEnabled(state_->canUndo());
    redo_->setEnabled(state_->canRedo());
    undo_->setText(state_->canUndo() ? tr("&Undo %1").arg(state_->undoText()) : tr("&Undo"));
    redo_->setText(state_->canRedo() ? tr("&Redo %1").arg(state_->redoText()) : tr("&Redo"));
}

void MainWindow::updateTitle() {
    QString name = state_->filePath().isEmpty() ? tr("Untitled") : QFileInfo(state_->filePath()).completeBaseName();
    if (state_->readOnly())
        name += state_->lockHolder().isEmpty() ? tr(" (Read-Only)") : tr(" (Read-Only: %1 is editing)").arg(state_->lockHolder());
    setWindowTitle(QString("%1[*] — Montage").arg(name) + (crash::safeStart().on ? tr(" (Safe Mode)") : QString()));
    setWindowModified(state_->isModified());
}

CaptureDialog* MainWindow::captureDialog() {
    if (!capture_) {
        capture_ = new CaptureDialog(state_, this);
        connect(capture_, &CaptureDialog::watching, this,
                [this](std::shared_ptr<LiveFeed> feed, Id media, const QString& label, bool on) {
                    showLive(std::move(feed), media, label, capture_->importedWhileRecording(), on);
                });
    }
    return capture_;
}

Multiviewer* MainWindow::multiviewer() {
    if (!multiviewer_) {
        multiviewer_ = new Multiviewer(state_, this);
        connect(multiviewer_, &Multiviewer::showOnSource, this, &MainWindow::showLive);
        multiviewer_->setHdrViewer(hdrViewer_ && hdrViewer_->isChecked());
    }
    return multiviewer_;
}

void MainWindow::showLive(std::shared_ptr<LiveFeed> feed, Id media, const QString& label, bool recording, bool on) {
    if (!on) {
        if (feed && sourcePanel_->liveFeed() == feed) sourcePanel_->setLiveFeed(nullptr, 0, {});
        return;
    }
    // (the recording in the Source monitor, its marks the live ones: the media opened before it is shown live)
    if (media && state_->sourceMedia() != media) state_->setSourceMedia(media);
    const bool fresh = sourcePanel_->liveFeed() != feed;
    sourcePanel_->setLiveFeed(std::move(feed), media, label, recording);
    if (fresh) {  // (a feed newly shown is what I and O mark; its updates leave the active monitor as it is)
        sourceDock_->raise();
        active_ = Monitor::Source;
    }
}

QString MainWindow::liveTool(const QJsonObject& args, QJsonObject& structured, bool& isError) {
    isError = false;
    if (args.contains("input")) {
        Multiviewer* m = multiviewer();
        const int i = args.value("input").toInt(-1);
        if (i < 0 || i >= m->inputCount()) {
            isError = true;
            return tr("No multiviewer input %1").arg(i);
        }
        m->setOnSource(i);
    } else if (args.contains("watch")) {
        if (args.value("watch").toBool()) {
            CaptureDialog* d = captureDialog();
            if (!d->liveFeed()) {
                isError = true;
                return tr("Nothing is being recorded to watch: record with File › Capture (watched), or name a multiviewer input");
            }
            showLive(d->liveFeed(), d->importedMedia(), d->clipLabel(), d->importedWhileRecording(), true);
        } else if (sourcePanel_->liveFeed()) {
            sourcePanel_->setLiveFeed(nullptr, 0, {});
        }
    }
    const bool in = args.value("mark_in").toBool(), out = args.value("mark_out").toBool();
    if (in || out || args.contains("edit")) {
        if ((in || out) && !sourcePanel_->liveShowing()) {
            isError = true;
            return tr("The Source monitor is not showing a feed live");
        }
        if ((in || out) && !sourcePanel_->liveMedia()) {
            isError = true;
            return tr("Not marked: the feed is watched, not recorded, or its recording is not in the bin yet");
        }
        if (in) sourcePanel_->markIn();
        if (out) sourcePanel_->markOut();
    }
    if (args.contains("edit")) {
        const QString e = args.value("edit").toString();
        const std::map<QString, EditorState::SourceEdit> modes{{"insert", EditorState::SourceEdit::Insert},
                                                               {"overwrite", EditorState::SourceEdit::Overwrite},
                                                               {"append", EditorState::SourceEdit::Append},
                                                               {"place_on_top", EditorState::SourceEdit::PlaceOnTop}};
        const auto it = modes.find(e);
        if (it == modes.end()) {
            isError = true;
            return tr("An edit is insert, overwrite, append or place_on_top");
        }
        if (!state_->sourceEdit(it->second)) {
            isError = true;
            return tr("Not edited in");
        }
    }
    structured["live"] = sourcePanel_->liveShowing();
    structured["label"] = sourcePanel_->liveLabel();
    if (const std::shared_ptr<LiveFeed> f = sourcePanel_->liveFeed()) {
        const LiveFeed::Now now = f->look();
        structured["timecode"] = QString::fromStdString(now.timecode);
        structured["running"] = now.running;
        structured["frame"] = double(sourcePanel_->liveFrame());
    }
    if (sourcePanel_->liveMedia()) structured["media"] = double(sourcePanel_->liveMedia());
    structured["in"] = double(state_->sourceIn());
    structured["out"] = double(state_->sourceOut());
    if (!sourcePanel_->liveFeed()) return tr("The Source monitor shows no feed live");
    return tr("Watching %1 live").arg(sourcePanel_->liveLabel()) + (structured.value("timecode").toString().isEmpty() ? QString() : QStringLiteral(" at ") + structured.value("timecode").toString());
}

PlaybackController* MainWindow::activeController() const { return active_ == Monitor::Source ? source_ : program_; }

// ---------------------------------------------------------------------------
// Monitors

void MainWindow::syncProgram() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    program_->setProject(state_->project(), s->id);
    if (referenceOutput_) referenceOutput_->sequenceChanged();
    if (remoteReview_) remoteReview_->sequenceChanged();
    program_->requestFrame();
}

void MainWindow::showRemoteGrade() {
    if (auto* open = findChild<RemoteGradePanel*>(QStringLiteral("remoteGradeDialog"))) {
        open->raise();
        open->activateWindow();
        return;
    }
    (new RemoteGradePanel(remoteGrade_, this))->show();
}

void MainWindow::showRemoteReview() {
    if (auto* open = findChild<RemoteReviewPanel*>(QStringLiteral("remoteReviewDialog"))) {
        open->raise();
        open->activateWindow();
        return;
    }
    (new RemoteReviewPanel(remoteReview_, this))->show();
}

int MainWindow::applyRemoteMarkers(Id sequence, const std::vector<output::RemoteMarker>& markers, const QString& undoLabel) {
    // As review notes (core/ReviewPage.h): named after the reviewer, in their colour, their note as the comment, on
    // the sequence the picture they marked was from (when it is still in the project), kept within it.
    const std::string now = QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString();
    std::map<Id, std::vector<ReviewNote>> bySequence;
    for (const output::RemoteMarker& m : markers) {
        const Id seq = m.sequence && state_->project().findSequence(m.sequence) ? m.sequence : sequence;
        const Sequence* s = state_->project().findSequence(seq);
        if (!s) continue;
        const FrameTime end = std::max<FrameTime>(1, s->duration());
        ReviewNote n;
        n.frame = std::clamp<FrameTime>(m.frame, 0, end - 1);
        n.duration = std::clamp<FrameTime>(m.duration, 0, end - n.frame);
        n.author = m.author.empty() ? tr("Reviewer").toStdString() : m.author;
        n.text = m.text;
        n.drawing = m.drawing.empty() ? std::string() : reviewDrawingJson(parseReviewDrawing(m.drawing));
        // (kept apart from review notes imported from files, which a live note must not overwrite)
        n.id = "live-" + (m.id.empty() ? QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString() : m.id);
        n.statusAt = now;
        bySequence[seq].push_back(std::move(n));
    }
    if (bySequence.empty()) return 0;
    MarkerImport result;
    // (notes coming in one after another join one undo step, rather than each holding a copy of the project)
    state_->edit(
        undoLabel.isEmpty() ? tr("Markers from Remote Review") : undoLabel,
        [&](Project& p, Sequence&) {
            for (const auto& [id, notes] : bySequence)
                if (Sequence* s = p.findSequence(id)) {
                    const MarkerImport r = addImportedMarkers(*s, reviewNotesToMarkers(notes));
                    result.added += r.added;
                    result.updated += r.updated;
                }
            return true;
        },
        QStringLiteral("remoteMarkers"));
    const ReviewNote& last = std::prev(bySequence.end())->second.back();
    const Sequence* s = state_->project().findSequence(std::prev(bySequence.end())->first);
    statusBar()->showMessage(markers.size() == 1 ? tr("Marker from %1 at %2: %3")
                                                       .arg(QString::fromStdString(last.author),
                                                            QString::fromStdString(s ? formatTimecode(last.frame, s->fps) : std::string()),
                                                            QString::fromStdString(last.text))
                                                 : tr("%n marker(s) from remote review", nullptr, int(markers.size())),
                             8000);
    return result.added + result.updated;
}

void MainWindow::showReferenceOutput() {
    if (auto* open = findChild<ReferenceOutputPanel*>(QStringLiteral("referenceOutputDialog"))) {
        open->raise();
        open->activateWindow();
        return;
    }
    (new ReferenceOutputPanel(referenceOutput_, this))->show();
}

MonitorCalibrationDialog* MainWindow::showMonitorCalibration() {
    if (auto* open = findChild<MonitorCalibrationDialog*>(QStringLiteral("monitorCalibration"))) {
        open->raise();
        open->activateWindow();
        return open;
    }
    auto* d = new MonitorCalibrationDialog(patchGenerator_, referenceOutput_, this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->show();
    return d;
}

void MainWindow::rebuildSourceProject() {
    const MediaItem* m = state_->project().findMedia(state_->sourceMedia());
    const Sequence* main = state_->sequence();
    if (!m || !main) {
        sourcePanel_->viewer()->setImage(QImage());
        source_->setProject(makeDefaultProject(), 0);
        sourcePanel_->refresh();
        return;
    }
    Project tmp = state_->project();
    int w = m->hasVideo && m->width > 0 ? m->width : main->width;
    int h = m->hasVideo && m->height > 0 ? m->height : main->height;
    Sequence ss = makeSequence(tmp, "Source", w, h, main->fps, 1, 1);
    ss.sampleRate = main->sampleRate;
    ss.filmGauge = main->filmGauge;  // (its readouts count as the sequence's)
    edit::placeMedia(tmp, ss, m->id, 0, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
    sourceSequence_ = ss.id;
    tmp.sequences.push_back(ss);
    bool same = source_->sequence() && source_->sequence()->duration() == ss.duration();
    FrameTime pos = same ? source_->position() : 0;
    source_->pause();
    source_->setProject(tmp, sourceSequence_);
    source_->seek(pos);
    source_->requestFrame();
    sourceDock_->setWindowTitle(tr("Source: %1").arg(QString::fromStdString(m->name)));
    sourcePanel_->refresh();
}

void MainWindow::openInSource(Id media) {
    state_->setSourceMedia(media);
    if (state_->sourceIn() >= 0) source_->seek(state_->sourceIn());  // a subclip: at its start
    sourceDock_->raise();
    active_ = Monitor::Source;
}

// Saves the Source monitor's In–Out as a subclip in the bin.
Id MainWindow::makeSubclip() {
    const Id media = state_->sourceMedia();
    const MediaItem* m = state_->project().findMedia(media);
    if (!m) {
        statusBar()->showMessage(tr("Open a clip in the Source monitor and mark In and Out first"), 5000);
        return 0;
    }
    const double fps = state_->sequence() ? state_->sequence()->fpsValue() : 30.0;
    const FrameTime in = std::max<FrameTime>(0, state_->sourceIn());
    const FrameTime out = state_->sourceOut() >= 0 ? state_->sourceOut() : FrameTime(std::ceil(m->duration * fps)) - 1;
    const Id id = state_->makeSubclip(media, in, out);
    if (!id) {
        statusBar()->showMessage(tr("Only video and audio files can have subclips"), 5000);
        return 0;
    }
    statusBar()->showMessage(tr("Subclip \"%1\" added to the media bin").arg(QString::fromStdString(state_->project().findMedia(id)->name)), 5000);
    return id;
}

// ---------------------------------------------------------------------------
// File commands

bool MainWindow::waitForSaves() { return !state_->saving() || state_->finishSaving(); }

bool MainWindow::waitForWriter(ProjectWriter& writer) {
    // (what is being written is waited for, a second or two for the largest project: said, as the window holds still)
    const QString saving = state_->waitedFor();  // ("" for a version kept of it: quick, and nothing to say)
    if (!saving.isEmpty()) {
        statusBar()->showMessage(tr("Finishing saving %1…").arg(QFileInfo(saving).fileName()));
        statusBar()->repaint();
    }
    QGuiApplication::setOverrideCursor(Qt::WaitCursor);
    // (one that is held up already is said to be at once: a moment for it to be done, no more)
    bool written = writer.wait(std::max(250, writer.untilHeldUp()));
    QGuiApplication::restoreOverrideCursor();
    if (!written) {
        // Held up, on a network drive that stopped answering perhaps, and it may never end: what was changed is kept on
        // this computer, should Montage have to be ended from outside, and the person may go back (and save elsewhere).
        recovery_->copyNow();
        QWidget* over = QApplication::activeModalWidget();
        QMessageBox box(QMessageBox::Information, tr("Montage"), state_->stillSaving(), QMessageBox::NoButton, over ? over : this);
        box.setObjectName(QStringLiteral("saveHeldUp"));
        box.setTextFormat(Qt::PlainText);
        box.setInformativeText(tr("Its drive may have stopped answering. This closes by itself once it is saved. Or stop waiting, and use Save As to "
                                  "keep a copy on another drive. Unsaved changes are kept on this computer meanwhile."));
        box.addButton(tr("Stop Waiting"), QMessageBox::RejectRole);
        QTimer look;
        connect(&look, &QTimer::timeout, &box, [&] {
            if (writer.wait(0)) box.done(QDialog::Accepted);
        });
        look.start(50);
        box.exec();
        written = writer.wait(0);
    }
    if (!saving.isEmpty()) statusBar()->clearMessage();  // (how it went is said next)
    return written;
}

bool MainWindow::maybeSave() {
    if (!waitForSaves()) return false;  // (whether there is anything unsaved is known once they are done)
    if (!state_->isModified()) return true;
    if (state_->readOnly()) {
        // Changes made before someone else took the project over: only a copy can keep them.
        const auto r = QMessageBox::warning(
            this, tr("Montage"),
            tr("Your changes to this project are not saved, and %1 is editing it now. Save them as a copy?")
                .arg(state_->lockHolder().isEmpty() ? tr("someone else") : state_->lockHolder()),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
        if (r == QMessageBox::Cancel) return false;
        if (r == QMessageBox::Save) return saveAs();
        return true;
    }
    auto r = QMessageBox::warning(this, tr("Montage"), tr("The project has unsaved changes. Save them?"),
                                  QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    if (r == QMessageBox::Cancel) return false;
    if (r == QMessageBox::Save) return save();
    return true;
}

void MainWindow::newProject() {
    if (!maybeSave()) return;
    program_->pause();
    state_->newProject();
}

void MainWindow::openDialog() {
    if (!maybeSave()) return;
    QSettings s = appSettings();
    QString folder = s.value("lastProjectDir").toString();
    if (state_->heldUpIn(folder)) folder = QDir::homePath();  // (as startSaveAs)
    if (folder.isEmpty() && QFileInfo(projectsFolder()).isDir()) folder = projectsFolder();  // (none opened or saved yet)
    QString path = QFileDialog::getOpenFileName(this, tr("Open Project"), folder, tr("Montage projects (*.montage);;All files (*)"));
    if (!path.isEmpty()) openProject(path);
}

bool MainWindow::openProject(const QString& path) { return openProjectAs(path, OpenMode::Ask); }

bool MainWindow::openProjectAs(const QString& path, OpenMode mode) {
    QString err;
    program_->pause();
    EditorState::Access access = mode == OpenMode::ReadOnly ? EditorState::Access::ReadOnly
                                 : mode == OpenMode::Edit   ? EditorState::Access::Edit
                                                            : EditorState::Access::Auto;
    if (mode == OpenMode::Ask) {
        const LockStatus st = projectLockStatus(path.toStdString());
        const QString who = QString::fromStdString(st.owner.describe()), file = QFileInfo(path).completeBaseName();
        const QString since = st.owner.since.isValid() ? QLocale().toString(st.owner.since.toLocalTime(), QLocale::ShortFormat) : tr("a while");
        if (st.state == LockState::Theirs) {
            QMessageBox box(QMessageBox::Information, tr("Project in Use"),
                            tr("%1 is editing “%2” (since %3).\n\nOpen it read-only? You can watch, play and export it; it follows their saves, "
                               "and once they close it File › Edit Project lets you edit it.")
                                .arg(who, file, since),
                            QMessageBox::Cancel, this);
            QPushButton* ro = box.addButton(tr("Open Read-Only"), QMessageBox::AcceptRole);
            box.exec();
            if (box.clickedButton() != ro) return false;
            access = EditorState::Access::ReadOnly;
        } else if (st.state == LockState::Stale) {
            QMessageBox box(QMessageBox::Question, tr("Project Left Open"),
                            tr("“%2” was left open by %1, who has not been heard from since %3 (Montage closed unexpectedly, or the "
                               "computer went to sleep).\n\nTake it over and edit it?")
                                .arg(who, file, st.owner.heartbeat.isValid() ? QLocale().toString(st.owner.heartbeat.toLocalTime(), QLocale::ShortFormat) : since),
                            QMessageBox::Cancel, this);
            QPushButton* take = box.addButton(tr("Take Over"), QMessageBox::AcceptRole);
            QPushButton* ro = box.addButton(tr("Open Read-Only"), QMessageBox::ActionRole);
            box.exec();
            if (box.clickedButton() == take) access = EditorState::Access::Edit;
            else if (box.clickedButton() == ro) access = EditorState::Access::ReadOnly;
            else return false;
        }
    }
    if (!state_->open(path, &err, access)) {
        QMessageBox::warning(this, tr("Open Project"), err);
        return false;
    }
    addRecent(path);
    appSettings().setValue("lastProjectDir", QFileInfo(path).absolutePath());
    timeline_->zoomToFit();
    // (a newer Montage's project: the editor's notice that it is read-only, and why, stays)
    if (!state_->fromNewerMontage()) statusBar()->showMessage(tr("Opened %1").arg(path), 4000);
    // Offline files are asked about, unless every one has its proxy here, with sound where the file has sound
    // (editing with the proxies alone).
    if (const std::vector<Id> offline = offlineMedia(state_->project()); !offline.empty()) {
        const bool proxied = std::all_of(offline.begin(), offline.end(), [&](Id id) {
            const MediaItem* m = state_->project().findMedia(id);
            if (!m || m->kind != MediaKind::Video || m->proxyPath.empty() || !QFileInfo::exists(QString::fromStdString(m->proxyPath))) return false;
            forgetFileFacts(m->proxyPath);  // (looked at afresh: it may have been made again)
            return !m->hasAudio || fileHasSound(m->proxyPath);
        });
        if (proxied) statusBar()->showMessage(tr("%n file(s) offline: playing from their proxies", nullptr, int(offline.size())), 8000);
        else showLinkMedia();
    }
    return true;
}

LinkMediaDialog* MainWindow::showLinkMedia() {
    if (offlineMedia(state_->project()).empty()) {
        state_->message(tr("No media is offline"), 3000);
        return nullptr;
    }
    if (!linkMedia_) {
        linkMedia_ = new LinkMediaDialog(state_, this);
        linkMedia_->setAttribute(Qt::WA_DeleteOnClose);
    } else {
        linkMedia_->refresh();
    }
    linkMedia_->show();
    linkMedia_->raise();
    return linkMedia_;
}

bool MainWindow::save() {
    return startSave() && waitForSaves() && !state_->isModified();
}

bool MainWindow::saveAs() {
    return startSaveAs() && waitForSaves() && !state_->isModified();
}

bool MainWindow::startSave() {
    // (a Save As still being written: to its file, which is this project's now)
    const QString path = state_->savingTo();
    return path.isEmpty() ? startSaveAs() : startSaveTo(path);
}

bool MainWindow::startSaveTo(const QString& path) {
    QString err;
    const bool started = state_->startSave(
        path,
        [self = QPointer<MainWindow>(this), path](bool saved, const QString& why) {
            if (!self) return;
            if (!saved) {
                self->statusBar()->clearMessage();
                QMessageBox::warning(self, MainWindow::tr("Save"), why);
                return;
            }
            self->statusBar()->showMessage(MainWindow::tr("Saved %1").arg(path), 3000);
        },
        &err);
    if (!started) {
        QMessageBox::warning(this, tr("Save"), err);
        return false;
    }
    statusBar()->showMessage(tr("Saving %1…").arg(path));
    return true;
}

bool MainWindow::startSaveAs() {
    QSettings s = appSettings();
    QString folder = s.value("lastProjectDir").toString();
    const bool first = folder.isEmpty();  // (the first project saved: the projects folder, made for it)
    if (first) folder = projectsFolder();
    // A save is held up: begun on this computer, as looking into a folder on a drive that does not answer would not end.
    if (state_->heldUpIn(folder)) folder = QDir::homePath();
    else if (first) QDir().mkpath(folder);
    QString path = QFileDialog::getSaveFileName(this, tr("Save Project"), folder + "/Untitled.montage", tr("Montage projects (*.montage)"));
    if (path.isEmpty()) return false;
    if (!path.endsWith(".montage")) path += ".montage";
    return startSaveTo(path);  // (once written, it is noted as a recent project: noteProjectFile)
}

bool MainWindow::takeEditInteractive() {
    bool discard = false;
    if (state_->isModified()) {
        if (QMessageBox::question(this, tr("Edit Project"),
                                  tr("Your changes here are not saved. Discard them and edit the project as it was last saved? (Save As keeps "
                                     "them as a copy instead.)")) != QMessageBox::Yes)
            return false;
        discard = true;
    }
    QString err;
    if (!state_->takeEdit(&err, discard)) {
        if (!err.isEmpty()) QMessageBox::information(this, tr("Edit Project"), err);
        return false;
    }
    return true;
}

bool MainWindow::openProduction(const QString& folder, bool create, const QString& name) {
    if (!isProduction(folder.toStdString())) {
        std::string err;
        if (!create || !createProduction(folder.toStdString(), name.toStdString(), &err)) {
            if (!err.empty()) QMessageBox::warning(this, tr("Production"), QString::fromStdString(err));
            return false;
        }
    }
    appSettings().setValue("lastProductionDir", QDir(folder).absolutePath());
    production_->setFolder(folder);
    productionDock_->show();
    productionDock_->raise();
    return true;
}

void MainWindow::newProjectInProduction(const QString& folder) {
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("New Project in Production"), tr("Name:"), QLineEdit::Normal, tr("Reel 1"), &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    const QString path = QDir(folder).filePath(name + ".montage");
    if (QFileInfo::exists(path)) {
        QMessageBox::warning(this, tr("New Project"), tr("%1 already exists").arg(QDir::toNativeSeparators(path)));
        return;
    }
    if (!maybeSave()) return;
    program_->pause();
    state_->newProject();
    QString err;
    if (!state_->save(path, &err)) {
        QMessageBox::warning(this, tr("New Project"), err);
        return;
    }
    addRecent(path);
    production_->refresh();
}

bool MainWindow::goOnWithNewer() {
    if (!state_->fromNewerMontage()) return true;
    const QString key = state_->filePath() + QLatin1Char('\n') + state_->newerLosses().join(QLatin1Char('\n'));
    if (key == newerAgreed_) return true;  // (asked once for a project)
    const QString lost = state_->newerLosses().join(QStringLiteral(", "));
    QMessageBox box(QMessageBox::Warning, tr("Montage"),
                    tr("A newer version of Montage saved this project, and what goes out from here is without what this version does not know of it."),
                    QMessageBox::Cancel, this);
    box.setObjectName(QStringLiteral("newerProjectBox"));
    box.setTextFormat(Qt::PlainText);
    box.setInformativeText((lost.isEmpty() ? QString() : tr("Left out: %1").arg(lost) + QStringLiteral("\n\n")) +
                           tr("The picture or sound may differ from the project's own. Update Montage to have all of it."));
    QPushButton* go = box.addButton(tr("Go On Without It"), QMessageBox::AcceptRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != go) return false;
    newerAgreed_ = key;
    return true;
}

std::vector<Id> MainWindow::importSequencesFrom(const QString& project, const QStringList& names, QString* error, bool evenNewer) {
    Project from;
    std::string err;
    if (!loadProject(project.toStdString(), from, &err, evenNewer ? NewerProject::Read : NewerProject::Refuse)) {
        if (error) *error = QString::fromStdString(err);
        return {};
    }
    checkStereoMedia(from);
    std::vector<Id> wanted;
    for (const Sequence& s : from.sequences)
        if (names.isEmpty() || names.contains(QString::fromStdString(s.name))) wanted.push_back(s.id);
    if (wanted.empty()) {
        if (error) *error = tr("No such sequence in %1").arg(QFileInfo(project).fileName());
        return {};
    }
    std::vector<Id> made;
    state_->edit(tr("Import from Project"), [&](Project& p, Sequence&) {
        made = importFromProject(p, from, wanted);
        return !made.empty();
    });
    if (made.empty()) {
        if (error && error->isEmpty()) *error = state_->readOnly() ? tr("This project is read-only") : tr("Nothing was imported");
        return {};
    }
    state_->setActiveSequence(made.front());
    statusBar()->showMessage(tr("Imported %n sequence(s) from %1", "", int(made.size())).arg(QFileInfo(project).completeBaseName()), 5000);
    return made;
}

void MainWindow::importFromProjectDialog(QString project) {
    if (project.isEmpty())
        project = QFileDialog::getOpenFileName(this, tr("Import from Project"), appSettings().value("lastProjectDir").toString(),
                                               tr("Montage projects (*.montage)"));
    if (project.isEmpty()) return;
    Project from;
    std::string err;
    if (!loadProject(project.toStdString(), from, &err, NewerProject::Read)) {
        QMessageBox::warning(this, tr("Import from Project"), QString::fromStdString(err));
        return;
    }
    checkStereoMedia(from);
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Import from %1").arg(QFileInfo(project).completeBaseName()));
    dlg.setObjectName(QStringLiteral("importSequencesDialog"));
    auto* v = new QVBoxLayout(&dlg);
    v->addWidget(new QLabel(tr("Sequences to bring in (with the sequences they nest and their media, linked where it is):"), &dlg));
    if (const QString note = newerProjectNote(project); !note.isEmpty()) {
        auto* newer = new QLabel(note, &dlg);
        newer->setObjectName(QStringLiteral("importNewerNote"));
        newer->setTextFormat(Qt::PlainText);
        newer->setWordWrap(true);
        v->addWidget(newer);
    }
    auto* list = new QListWidget(&dlg);
    list->setObjectName(QStringLiteral("importSequences"));
    for (const Sequence& s : from.sequences) {
        auto* item = new QListWidgetItem(QStringLiteral("%1  (%2)").arg(QString::fromStdString(s.name),
                                                                         QString::fromStdString(formatTimecode(s.duration(), s.fps))),
                                         list);
        item->setData(Qt::UserRole, QString::fromStdString(s.name));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    v->addWidget(list);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    v->addWidget(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    QStringList names;
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->checkState() == Qt::Checked) names << list->item(i)->data(Qt::UserRole).toString();
    if (names.isEmpty()) return;
    QString error;
    if (importSequencesFrom(project, names, &error, true).empty()) QMessageBox::warning(this, tr("Import from Project"), error);
}

void MainWindow::noteProjectFile() {
    const QString path = state_->filePath();
    if (path.isEmpty() || path == notedFile_) return;
    addRecent(path);
    appSettings().setValue("lastProjectDir", QFileInfo(path).absolutePath());
}

void MainWindow::addRecent(const QString& path) {
    notedFile_ = path;
    QSettings s = appSettings();
    QStringList recent = s.value("recentProjects").toStringList();
    recent.removeAll(path);
    recent.prepend(path);
    while (recent.size() > 10) recent.removeLast();
    s.setValue("recentProjects", recent);
    rebuildRecentMenu();
}

void MainWindow::rebuildRecentMenu() {
    recentMenu_->clear();
    QStringList recent = appSettings().value("recentProjects").toStringList();
    for (const QString& p : recent) {
        QAction* a = recentMenu_->addAction(QFileInfo(p).fileName(), this, [this, p] {
            if (maybeSave()) openProject(p);
        });
        a->setToolTip(p);
        language::keepUntranslated(a);  // (a file's name)
    }
    recentMenu_->setEnabled(!recent.isEmpty());
}

void MainWindow::exportMedia() {
    program_->pause();
    if (!state_->sequence() || state_->sequence()->duration() == 0) {
        QMessageBox::information(this, tr("Export"), tr("The sequence is empty."));
        return;
    }
    ExportDialog dlg(state_, this);
    dlg.setQueue(queue_);
    dlg.exec();
    if (!queue_->jobs().empty() && queue_->jobs().back().status == RenderQueue::Status::Waiting && !queue_->running()) {
        queueDock_->show();
        queueDock_->raise();
    }
}

void MainWindow::exportFrame() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    QSettings st = appSettings();
    // An HDR sequence's frame goes out for SDR screens (its SDR trim) or as its HDR master (PNG, AVIF, HEIF, or JPEG, AVIF
    // or HEIF with a gain map over the SDR rendition).
    const bool hdr = sequenceColorSpace(*s).hdr();
    const QString sdrPng = tr("PNG for SDR screens (*.png)"), hdrPng = tr("HDR PNG, 16-bit (*.png)"),
                  sdrAvif = tr("AVIF for SDR screens (*.avif)"), hdrAvif = tr("HDR AVIF, 10-bit (*.avif)"),
                  hdrJpeg = tr("HDR JPEG with gain map (*.jpg)"), gainMapAvif = tr("HDR AVIF with gain map (*.avif)"),
                  sdrHeif = tr("HEIF for SDR screens (*.heic)"), hdrHeif = tr("HDR HEIF, 10-bit (*.heic)"),
                  gainMapHeif = tr("HDR HEIF with gain map (*.heic)"), sdrJxl = tr("JPEG XL for SDR screens, lossless (*.jxl)"),
                  hdrJxl = tr("HDR JPEG XL, 16-bit lossless (*.jxl)");
    QStringList hdrFilters{sdrPng, hdrPng, sdrAvif, hdrAvif, gainMapAvif, sdrHeif, hdrHeif, gainMapHeif, hdrJpeg};
    if (jxlAvailable()) hdrFilters << sdrJxl << hdrJxl;
    hdrFilters << tr("JPEG for SDR screens (*.jpg)") << tr("TIFF for SDR screens (*.tif)");
    const QString filters = hdr ? hdrFilters.join(";;")
                            : jxlAvailable() ? tr("Images (*.png *.jpg *.tif *.avif *.heic *.jxl)")
                                             : tr("Images (*.png *.jpg *.tif *.avif *.heic)");
    QString chosen;
    QString path = exportFileName(state_, this, tr("Export Frame"), st.value("lastExportDir").toString() + "/frame.png", filters,
                                  &chosen);
    if (path.isEmpty()) return;
    // The file is what the filter chosen says (not every dialog changes the name's extension to it).
    if (const qsizetype open = chosen.lastIndexOf("(*."); hdr && open >= 0) {
        const QString ext = chosen.mid(open + 2).chopped(1);
        if (!path.endsWith(ext, Qt::CaseInsensitive)) path = QFileInfo(path).dir().filePath(QFileInfo(path).completeBaseName() + ext);
    }
    StillOptions o;
    if (hdr && (chosen == hdrPng || chosen == hdrAvif || chosen == hdrHeif || chosen == hdrJpeg || chosen == gainMapAvif || chosen == gainMapHeif ||
                chosen == hdrJxl))
        o.rendition = "master";
    o.gainMap = hdr && (chosen == gainMapAvif || chosen == gainMapHeif);
    std::string err;
    if (exportStill(state_->project(), *s, state_->playhead(), path.toStdString(), &err, o))
        statusBar()->showMessage(tr("Saved frame to %1").arg(path), 4000);
    else QMessageBox::warning(this, tr("Export Frame"), QString::fromStdString(err));
}

void MainWindow::closeEvent(QCloseEvent* e) {
    // A running script is stopped first (it runs inside this window's event loop), and the window closes once it has.
    if (scripts_ && scripts_->running()) {
        scripts_->stop();
        connect(scripts_, &ScriptConsole::finished, this, [this] { close(); }, Qt::SingleShotConnection);
        state_->message(tr("Stopping the script…"), 5000);
        e->ignore();
        return;
    }
    if (queue_->running() &&
        QMessageBox::question(this, tr("Render Queue"), tr("Renders are in progress. Stop them and quit? They render again when Montage next starts."),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        e->ignore();
        return;
    }
    if (remoteGrade_) remoteGrade_->stop();  // (a client's last notes land before the project is offered for saving)
    if (!maybeSave()) {
        e->ignore();
        return;
    }
    // (a save a later one overtook: the project is another file by now, and the first is to be written too)
    const bool unchanged = !state_->isModified();
    state_->finishBehind();
    if (unchanged && state_->isModified() && !maybeSave()) {  // (an agent's edit, say, while that was waited for)
        e->ignore();
        return;
    }
    queue_->suspend();  // (left as it was, to go on next time)
    backgroundRender_ = false;
    if (backgroundCancel_) *backgroundCancel_ = true;  // a background render stops at its next frame
    program_->pause();
    source_->pause();
    surface_->disconnectSurface();  // faders down, lights off and displays blank, not left showing a closed project
    recovery_->endSession();  // a clean exit: nothing to recover next time
    crash::endedCleanly();    // (and the crashes in a row end)
    if (!crash::safeStart().on) {  // (safe mode showed the default layout: the saved one is kept)
        QSettings s = appSettings();
        s.setValue("window/geometry", saveGeometry());
        s.setValue("window/state", simple_->fullState());  // (the Full layout, also when closed in Simple mode)
        s.setValue("window/rightToLeft", isRightToLeft());
        s.setValue("window/workspace", workspace_);
    }
    e->accept();
}

// ---------------------------------------------------------------------------
// Editing commands

void MainWindow::copySelection(bool cut) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    if (state_->selectedClips().empty()) {
        // A selected gap: its length is kept to paste as empty space; cutting closes it.
        if (const auto& gap = timeline_->selectedGap(); gap && gap->to > gap->from) {
            gapClipboard_ = gap->to - gap->from;
            gapTrack_ = gap->track;
            gapCopiedLast_ = true;
            const QString length = QString::fromStdString(formatTimecode(gapClipboard_, s->fps));
            if (cut) deleteSelection(false);
            statusBar()->showMessage(cut ? tr("Gap cut (%1)").arg(length) : tr("Gap copied (%1)").arg(length), 2000);
        }
        return;
    }
    gapCopiedLast_ = false;
    clipboard_ = edit::copyClips(*s, state_->selectedClips());
    if (cut) deleteSelection(false);
    statusBar()->showMessage(tr("%n clip(s) copied", "", int(clipboard_.size())), 2000);
}

void MainWindow::paste(bool insertMode) {
    if (gapCopiedLast_ && gapClipboard_ > 0) {
        // A gap pastes as empty space at the playhead, on the selected gap's track or the one it came from.
        const auto& gap = timeline_->selectedGap();
        const TrackRef track = gap ? gap->track : gapTrack_;
        const FrameTime at = state_->playhead(), length = gapClipboard_;
        if (state_->apply(tr("Paste Gap"), [track, at, length](Project& p, Sequence& s) { return edit::insertGap(p, s, track, at, length); }))
            timeline_->clearGap();
        return;
    }
    if (clipboard_.empty()) return;
    auto items = clipboard_;
    FrameTime at = state_->playhead();
    std::vector<Id> created;
    bool ok = state_->apply(insertMode ? tr("Paste Insert") : tr("Paste"), [&](Project& p, Sequence& s) {
        auto r = edit::pasteClips(p, s, items, at, insertMode);
        created = r.created;
        return r;
    });
    if (ok) state_->setSelection(created, false);
}

void MainWindow::deleteSelection(bool ripple) {
    if (Id t = state_->selectedTransition()) {
        state_->apply(tr("Delete Transition"), [t](Project&, Sequence& s) { return edit::removeTransition(s, t); });
        return;
    }
    auto sel = state_->selectedClips();
    if (sel.empty()) {
        // A selected gap closes, rippling what follows.
        if (const auto& gap = timeline_->selectedGap()) {
            const TrackRef track = gap->track;
            const FrameTime at = gap->from;
            state_->apply(tr("Ripple Delete Gap"), [track, at](Project& p, Sequence& s) { return edit::closeGap(p, s, track, at); });
            timeline_->clearGap();
        }
        return;
    }
    state_->apply(ripple ? tr("Ripple Delete") : tr("Delete"), [sel, ripple](Project& p, Sequence& s) {
        return edit::removeClips(p, s, sel, ripple);
    });
}

void MainWindow::childEvent(QChildEvent* e) {
    QMainWindow::childEvent(e);
    if (e->type() == QEvent::ChildPolished)
        if (auto* bar = qobject_cast<QTabBar*>(e->child())) {
            bar->setElideMode(Qt::ElideNone);
            bar->setUsesScrollButtons(true);
        }
}

void MainWindow::clearOrRestoreSolo() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    const Id seq = s->id;
    if (const std::vector<Id> soloed = edit::soloedTracks(*s); !soloed.empty()) {
        if (state_->apply(tr("Clear Solo"), [](Project&, Sequence& sq) { return edit::setSoloedTracks(sq, {}); })) {
            soloMemory_[seq] = soloed;
            state_->message(tr("Solo cleared: Clear Solo again brings it back"), 4000);
        }
        return;
    }
    auto it = soloMemory_.find(seq);
    if (it == soloMemory_.end()) {
        state_->message(tr("No track is soloed"), 3000);
        return;
    }
    const std::vector<Id> tracks = it->second;
    if (state_->apply(tr("Restore Solo"), [tracks](Project&, Sequence& sq) { return edit::setSoloedTracks(sq, tracks); }))
        soloMemory_.erase(it);
}

void MainWindow::addEdit(bool allTracks) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    FrameTime t = state_->playhead();
    if (allTracks) {
        state_->apply(tr("Add Edit to All Tracks"), [t](Project& p, Sequence& sq) { return edit::razorAll(p, sq, t); });
        return;
    }
    // Cut the selected clips under the playhead, or the targeted tracks if nothing is selected.
    std::vector<TrackRef> tracks;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id)) {
            const Clip& c = trackAt(*s, loc->track)->clips[loc->index];
            if (c.contains(t)) tracks.push_back(loc->track);
        }
    if (tracks.empty()) tracks = {{TrackKind::Video, state_->targetVideoTrack()}, {TrackKind::Audio, state_->targetAudioTrack()}};
    // (With the tracks grouped with them: core/TrackGroups.h razorTogether.)
    state_->apply(tr("Add Edit"), [t, tracks](Project& p, Sequence& sq) { return edit::razorTogether(p, sq, tracks, t); });
}

void MainWindow::addTransitionsToSelection(std::optional<TrackKind> only) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    std::vector<Id> clips;
    for (Id id : state_->selectedClips())
        if (const auto loc = edit::locate(*s, id); loc && (!only || loc->track.kind == *only)) clips.push_back(id);
    if (clips.empty()) {
        state_->message(tr("Select the clips to give transitions"));
        return;
    }
    const FrameTime dur = FrameTime(std::llround(s->fpsValue()));
    state_->apply(tr("Apply Default Transitions"), [clips, dur](Project& p, Sequence& sq) {
        return edit::addTransitionsToClips(p, sq, clips, "cross_dissolve", "crossfade", dur);
    });
}

void MainWindow::addDefaultTransition(bool audio) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    // Several clips of the kind selected: every edit point of each.
    int selected = 0;
    for (Id id : state_->selectedClips())
        if (const auto loc = edit::locate(*s, id); loc && loc->track.kind == (audio ? TrackKind::Audio : TrackKind::Video)) ++selected;
    if (selected > 1) {
        addTransitionsToSelection(audio ? TrackKind::Audio : TrackKind::Video);
        return;
    }
    FrameTime t = state_->playhead();
    TrackRef ref{audio ? TrackKind::Audio : TrackKind::Video, audio ? state_->targetAudioTrack() : state_->targetVideoTrack()};
    // Prefer a selected clip's nearest edge; otherwise the edit point nearest the playhead on the targeted track.
    Id clipId = 0;
    edit::Edge edge = edit::Edge::In;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == ref.kind) {
            const Clip& c = trackAt(*s, loc->track)->clips[loc->index];
            clipId = c.id;
            edge = std::llabs(t - c.start) <= std::llabs(c.end() - t) ? edit::Edge::In : edit::Edge::Out;
            break;
        }
    if (!clipId) {
        const Track* tr = trackAt(*s, ref);
        if (!tr) return;
        FrameTime best = std::numeric_limits<FrameTime>::max();
        for (const Clip& c : tr->clips) {
            if (std::llabs(c.start - t) < best) {
                best = std::llabs(c.start - t);
                clipId = c.id;
                edge = edit::Edge::In;
            }
            if (std::llabs(c.end() - t) < best) {
                best = std::llabs(c.end() - t);
                clipId = c.id;
                edge = edit::Edge::Out;
            }
        }
    }
    if (!clipId) {
        state_->message(tr("No clip on the targeted track"));
        return;
    }
    FrameTime dur = FrameTime(std::llround(s->fpsValue()));
    std::string type = audio ? "crossfade" : "cross_dissolve";
    state_->apply(audio ? tr("Add Audio Crossfade") : tr("Add Transition"),
                  [=](Project& p, Sequence& sq) { return edit::addTransition(p, sq, clipId, edge, type, dur); });
}

void MainWindow::speedDialog() {
    const Clip* c = state_->primaryClip();
    if (!c) return;
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Speed / Duration"));
    dlg.setObjectName(QStringLiteral("speedDurationDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* speed = new QDoubleSpinBox(&dlg);
    speed->setRange(1, 10000);
    speed->setDecimals(1);
    speed->setSuffix(QStringLiteral(" %"));
    speed->setValue(c->speed * 100);
    form->addRow(tr("Speed:"), speed);
    auto* pitch = new QCheckBox(tr("Maintain Audio Pitch"), &dlg);
    pitch->setToolTip(tr("Sound played faster or slower keeps its pitch instead of rising or falling"));
    pitch->setChecked(c->timing.p("maintain_pitch", 0) > 0.5);
    form->addRow(QString(), pitch);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() == QDialog::Accepted) setSelectionSpeed(speed->value() / 100.0, pitch->isChecked());
}

bool MainWindow::animateSelectionToAudio(Id effect, const std::string& param, int track, int band, double low, double high) {
    const auto sel = state_->selectedClips();
    if (sel.empty()) return false;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = state_->apply(tr("Animate to Audio"), [sel, effect, param, track, band, low, high](Project& p, Sequence& s) {
        edit::Result last = edit::Result::fail("Select a picture clip");
        bool any = false;
        for (Id id : sel) {
            bool video = false;
            for (const Track& t : s.videoTracks)
                for (const Clip& c : t.clips) video = video || c.id == id;
            if (!video) continue;
            last = edit::animateToAudio(p, s, id, effect, param, track, AudioBand(std::clamp(band, 0, 3)), low, high);
            any = any || last.ok;
        }
        return any ? edit::Result{} : last;
    });
    QApplication::restoreOverrideCursor();
    return ok;
}

bool MainWindow::alignSelection(const std::string& where) {
    Align a;
    if (!parseAlign(where, a)) return false;
    const auto sel = state_->selectedClips();
    if (sel.empty()) return false;
    const FrameTime playhead = state_->playhead();
    return state_->apply(tr("Align in Frame"), [sel, a, playhead](Project& p, Sequence& s) {
        edit::Result last = edit::Result::fail(tr("Select picture clips").toStdString());
        bool any = false;
        for (Id id : sel) {
            const Clip* c = edit::clipById(s, id);
            if (!c) continue;
            // At the playhead when it is over the clip, else at its start.
            const FrameTime t = c->contains(playhead) ? playhead : c->start;
            const edit::Result r = edit::alignClip(p, s, id, t, a);
            if (r.ok) any = true;
            else last = r;
        }
        return any ? edit::Result{} : last;
    });
}

bool MainWindow::setSelectionChannels(const std::vector<int>& channels) {
    const auto sel = state_->selectedClips();
    if (sel.empty()) return false;
    return state_->apply(tr("Audio Channels"), [sel, channels](Project& p, Sequence& s) {
        edit::Result last = edit::Result::fail(tr("Select clips with sound").toStdString());
        bool any = false;
        std::set<Id> done;  // each sound clip once (a picture and its sound are both selected)
        for (Id id : sel) {
            if (done.count(id)) continue;
            for (Id l : edit::linkedClips(s, id)) done.insert(l);
            const edit::Result r = edit::setClipChannels(p, s, id, channels);
            if (r.ok) any = true;
            else if (!r.error.empty() || !last.ok) last = r;
        }
        return any ? edit::Result{} : last;
    });
}

bool MainWindow::splitSelectionChannels(bool pairs) {
    const auto sel = state_->selectedClips();
    if (sel.empty()) return false;
    return state_->apply(pairs ? tr("Split into Stereo Pairs") : tr("Split into Mono Clips"), [sel, pairs](Project& p, Sequence& s) {
        edit::Result last = edit::Result::fail(tr("Select clips with sound").toStdString()), all;
        bool any = false;
        std::set<Id> done;
        for (Id id : sel) {
            if (done.count(id) || !edit::clipById(s, id)) continue;
            for (Id l : edit::linkedClips(s, id)) done.insert(l);
            const edit::Result r = edit::splitAudioChannels(p, s, id, pairs);
            if (r.ok) {
                any = true;
                all.created.insert(all.created.end(), r.created.begin(), r.created.end());
            } else {
                last = r;
            }
        }
        return any ? all : last;
    });
}

void MainWindow::audioChannelsDialog() {
    const Clip* c = state_->primaryClip();
    const Sequence* s = state_->sequence();
    if (!c || !s) return;
    // The sound clip: this one, or the sound linked to a picture.
    const Clip* sound = nullptr;
    for (Id id : edit::linkedClips(*s, c->id))
        if (const auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio && !sound) sound = edit::clipById(*s, id);
    const MediaItem* m = sound ? state_->project().findMedia(sound->mediaId) : nullptr;
    if (!m || sourceChannelCount(*m) == 0) {
        state_->message(tr("Select a clip with sound"));
        return;
    }
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("audioChannelsDialog"));
    dlg.setWindowTitle(tr("Audio Channels"));
    auto* layout = new QVBoxLayout(&dlg);
    layout->addWidget(new QLabel(tr("Channels of %1 the clip plays (none ticked: the stereo mix).").arg(QString::fromStdString(m->name)), &dlg));
    const std::vector<std::string> names = sourceChannelNames(*m);
    std::vector<QCheckBox*> boxes;
    for (size_t i = 0; i < names.size(); ++i) {
        auto* box = new QCheckBox(tr("%1: %2").arg(i + 1).arg(QString::fromStdString(names[i])), &dlg);
        box->setObjectName(QStringLiteral("channel%1").arg(i + 1));
        box->setChecked(std::find(sound->channels.begin(), sound->channels.end(), int(i)) != sound->channels.end());
        layout->addWidget(box);
        boxes.push_back(box);
    }
    layout->addWidget(new QLabel(tr("One channel plays in the centre, two as left and right."), &dlg));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    layout->addWidget(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    std::vector<int> chosen;
    for (size_t i = 0; i < boxes.size(); ++i)
        if (boxes[i]->isChecked()) chosen.push_back(int(i));
    setSelectionChannels(chosen);
}

void MainWindow::animateToAudioDialog() {
    const Clip* c = state_->primaryClip();
    const Sequence* s = state_->sequence();
    if (!c || !s) return;
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Animate to Audio"));
    dlg.setObjectName(QStringLiteral("animateToAudioDialog"));
    auto* form = new QFormLayout(&dlg);
    // What moves: the Transform's settings, then the clip's other effects' number settings.
    auto* what = new QComboBox(&dlg);
    auto addParams = [&](const Effect& e, const QString& prefix, Id id) {
        if (const EffectInfo* info = findEffectInfo(e.type))
            for (const ParamInfo& pi : info->params)
                if (pi.kind == ParamKind::Number || pi.kind == ParamKind::Percent || pi.kind == ParamKind::Angle)
                    what->addItem(prefix + language::engine(pi.label), QVariantList{QVariant::fromValue<qulonglong>(id), QString::fromStdString(pi.name)});
    };
    addParams(c->motion.empty() ? makeEffect("transform", 0) : c->motion, tr("Transform › "), 0);
    auto named = [](const std::string& type) {
        const EffectInfo* info = findEffectInfo(type);
        return (info ? language::engine(info->displayName) : QString::fromStdString(type)) + QStringLiteral(" › ");
    };
    if (c->isGenerator()) addParams(c->generator, named(c->generator.type), c->generator.id);
    for (const Effect& e : c->effects) addParams(e, named(e.type), e.id);
    what->setCurrentIndex(std::max(0, what->findText(tr("Transform › ") + language::engine("Scale"), Qt::MatchStartsWith)));
    form->addRow(tr("Setting:"), what);
    auto* track = new QSpinBox(&dlg);
    track->setRange(0, std::max(1, int(s->audioTracks.size())));
    track->setValue(1);
    track->setSpecialValueText(tr("All tracks"));
    track->setPrefix(tr("A"));
    form->addRow(tr("Audio track:"), track);
    auto* band = new QComboBox(&dlg);
    band->addItems({tr("All frequencies"), tr("Lows (beats, bass)"), tr("Mids (voices)"), tr("Highs (hi-hats, sibilance)")});
    form->addRow(tr("Listen to:"), band);
    auto* low = new QDoubleSpinBox(&dlg);
    auto* high = new QDoubleSpinBox(&dlg);
    for (auto* b : {low, high}) {
        b->setRange(-100000, 100000);
        b->setDecimals(2);
    }
    low->setValue(100);
    high->setValue(115);
    form->addRow(tr("When quiet:"), low);
    form->addRow(tr("At the loudest:"), high);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted || what->currentIndex() < 0) return;
    const QVariantList target = what->currentData().toList();
    animateSelectionToAudio(Id(target.at(0).toULongLong()), target.at(1).toString().toStdString(), track->value(), band->currentIndex(),
                            low->value(), high->value());
}

void MainWindow::vfxPullDialog() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    std::vector<Id> clips = state_->selectedClips();
    if (clips.empty()) {
        state_->message(tr("Select the shots to pull on the timeline"), 5000);
        return;
    }
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Export VFX Pulls"));
    dlg.setObjectName(QStringLiteral("exportVfxPullsDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* format = new QComboBox(&dlg);
    format->addItem(tr("OpenEXR (half float, linear)"), QStringLiteral("exr"));
    format->addItem(tr("DPX (10-bit, the footage's own colour)"), QStringLiteral("dpx"));
    format->addItem(tr("TIFF (16-bit)"), QStringLiteral("tiff"));
    form->addRow(tr("Format:"), format);
    auto* handles = new QSpinBox(&dlg);
    handles->setRange(0, 100);
    handles->setValue(appSettings().value("vfx/handles", 8).toInt());
    handles->setSuffix(tr(" frames"));
    form->addRow(tr("Handles:"), handles);
    auto* scaleHandles = new QCheckBox(tr("Scale the handles by each shot's speed"), &dlg);
    scaleHandles->setObjectName(QStringLiteral("vfxScaleHandles"));
    scaleHandles->setToolTip(tr("A shot at 400 % with 8 handles pulls 32 source frames either side"));
    scaleHandles->setChecked(appSettings().value("vfx/scaleHandles", false).toBool());
    form->addRow(scaleHandles);
    auto* cutIn = new QSpinBox(&dlg);
    cutIn->setRange(0, 100000);
    cutIn->setValue(1001);
    form->addRow(tr("First frame of the cut:"), cutIn);
    auto* amf = new QCheckBox(tr("Write ACES Metadata Files (the frames' colour space and the grade's CDL and looks)"), &dlg);
    amf->setObjectName(QStringLiteral("vfxAmf"));
    amf->setChecked(appSettings().value("vfx/amf", true).toBool());
    form->addRow(amf);
    auto* fdl = new QCheckBox(tr("Write Framing Decision Lists (the plate's framing, and what the cut shows of it)"), &dlg);
    fdl->setObjectName(QStringLiteral("vfxFdl"));
    fdl->setChecked(appSettings().value("vfx/fdl", true).toBool());
    form->addRow(fdl);
    // OpenEXR: its compressions, and more layers in each frame.
    auto* compression = new QComboBox(&dlg);
    compression->setObjectName(QStringLiteral("vfxCompression"));
    auto* sourceLayers = new QCheckBox(tr("Copy the source render's other layers and Cryptomattes"), &dlg);
    sourceLayers->setObjectName(QStringLiteral("vfxSourceLayers"));
    sourceLayers->setChecked(appSettings().value("vfx/sourceLayers", false).toBool());
    auto* mattes = new QCheckBox(tr("Add the clips' masks as mattes"), &dlg);
    mattes->setObjectName(QStringLiteral("vfxMattes"));
    mattes->setChecked(appSettings().value("vfx/mattes", false).toBool());
    auto* clipNegative = new QCheckBox(tr("Clip values below 0"), &dlg);
    clipNegative->setObjectName(QStringLiteral("vfxClipNegative"));
    clipNegative->setChecked(appSettings().value("vfx/clipNegative", false).toBool());
    auto* clipOver = new QCheckBox(tr("Clip values over 1"), &dlg);
    clipOver->setObjectName(QStringLiteral("vfxClipOver"));
    clipOver->setChecked(appSettings().value("vfx/clipOver", false).toBool());
    if (exrAvailable()) {
        for (const std::string& c : exrCompressions()) compression->addItem(language::engine(exrCompressionLabel(c)), QString::fromStdString(c));
        compression->setCurrentIndex(std::max(0, compression->findData(appSettings().value("vfx/compression", "zip").toString())));
        form->addRow(tr("OpenEXR compression:"), compression);
        form->addRow(sourceLayers);
        form->addRow(mattes);
        auto* clipping = new QHBoxLayout;
        clipping->addWidget(clipNegative);
        clipping->addWidget(clipOver);
        clipping->addStretch();
        form->addRow(clipping);
        auto update = [=] {
            const bool exr = format->currentData().toString() == QLatin1String("exr");
            compression->setEnabled(exr);
            sourceLayers->setEnabled(exr);
            mattes->setEnabled(exr);
            clipNegative->setEnabled(exr);
            clipOver->setEnabled(exr);
        };
        connect(format, &QComboBox::currentIndexChanged, &dlg, update);
        update();
    } else {
        compression->hide();
        sourceLayers->hide();
        mattes->hide();
        clipNegative->hide();
        clipOver->hide();
    }
    // The shots' names, and a compositing script each writing its first version where the returns are looked for.
    auto* names = new QLineEdit(&dlg);
    names->setObjectName(QStringLiteral("vfxNamePattern"));
    names->setPlaceholderText(tr("The clips' names"));
    names->setToolTip(tr("{sequence}, {shot} (010, 020... in the cut's order), {clip} and {layer} (the clip's track), as {sequence}_{shot}"));
    names->setText(appSettings().value("vfx/namePattern").toString());
    form->addRow(tr("Shot names:"), names);
    auto* scripts = new QCheckBox(tr("Write a compositing script (Nuke) for each shot, writing its first version to the returns folder"), &dlg);
    scripts->setObjectName(QStringLiteral("vfxScripts"));
    scripts->setChecked(appSettings().value("vfx/scripts", false).toBool());
    form->addRow(scripts);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    const QString folder = exportFolder(state_, this, tr("Folder for the Pulls"), appSettings().value("vfx/folder").toString());
    if (folder.isEmpty()) return;
    appSettings().setValue("vfx/folder", folder);
    appSettings().setValue("vfx/handles", handles->value());
    appSettings().setValue("vfx/amf", amf->isChecked());
    appSettings().setValue("vfx/fdl", fdl->isChecked());
    VfxPullOptions o;
    o.amf = amf->isChecked();
    o.fdl = fdl->isChecked();
    if (exrAvailable() && format->currentData().toString() == QLatin1String("exr")) {
        appSettings().setValue("vfx/compression", compression->currentData());
        appSettings().setValue("vfx/sourceLayers", sourceLayers->isChecked());
        appSettings().setValue("vfx/mattes", mattes->isChecked());
        o.compression = compression->currentData().toString().toStdString();
        if (o.compression == "zip") o.compression.clear();  // (FFmpeg's writer, unless layers are wanted)
        o.sourceLayers = sourceLayers->isChecked();
        o.mattes = mattes->isChecked();
        appSettings().setValue("vfx/clipNegative", clipNegative->isChecked());
        appSettings().setValue("vfx/clipOver", clipOver->isChecked());
        o.clipNegative = clipNegative->isChecked();
        o.clipOver = clipOver->isChecked();
    }
    o.scaleHandles = scaleHandles->isChecked();
    appSettings().setValue("vfx/scaleHandles", o.scaleHandles);
    o.folder = folder.toStdString();
    o.format = format->currentData().toString().toStdString();
    o.handles = handles->value();
    o.cutIn = cutIn->value();
    o.namePattern = names->text().trimmed().toStdString();
    o.scripts = scripts->isChecked();
    appSettings().setValue("vfx/namePattern", names->text().trimmed());
    appSettings().setValue("vfx/scripts", o.scripts);
    // (the returns folder kept, if the sequence has one; else one in the pulls' folder)
    o.returns = !s->vfxReturns.empty() ? s->vfxReturns : QDir(folder).filePath(QStringLiteral("returns")).toStdString();
    o.returnsPattern = s->vfxPattern;
    // A background job (DialogJobs.h): the shots are kept with the sequence as one undo step when it ends
    // (DialogTasks.cpp), unless the clips have moved meanwhile. Taken up after a crash, the shots it had pulled are
    // passed over.
    QJsonArray ids;
    for (Id c : clips) ids.append(QString::number(c));
    const QJsonObject options{{"folder", folder}, {"format", QString::fromStdString(o.format)}, {"handles", o.handles}, {"cutIn", o.cutIn},
                              {"colorSpace", QString::fromStdString(o.colorSpace)}, {"amf", o.amf}, {"fdl", o.fdl},
                              {"compression", QString::fromStdString(o.compression)}, {"sourceLayers", o.sourceLayers}, {"mattes", o.mattes},
                              {"stMaps", o.stMaps}, {"namePattern", QString::fromStdString(o.namePattern)}, {"scripts", o.scripts},
                              {"scaleHandles", o.scaleHandles}, {"clipNegative", o.clipNegative}, {"clipOver", o.clipOver},
                              {"returns", QString::fromStdString(o.returns)}, {"returnsPattern", QString::fromStdString(o.returnsPattern)}};
    const TaskOutcome r = dialogJobs_->run(state_, QStringLiteral("vfx-pull"), tr("Pulling shots..."),
                                           QJsonObject{{"sequence", QString::number(s->id)}, {"clips", ids}, {"options", options}}, this);
    if (r.how == TaskOutcome::Failed && !r.error.isEmpty()) QMessageBox::warning(this, tr("Export VFX Pulls"), r.error);
    if (r.done() && r.applied.contains("message")) statusBar()->showMessage(r.applied.value("message").toString(), 8000);
}

CleanFeedWindow* MainWindow::showCleanFeed(int screenIndex) {
    if (!cleanFeed_) {
        cleanFeed_ = new CleanFeedWindow(this);
        connect(program_, &PlaybackController::frameRendered, cleanFeed_, [this](const QImage& img, FrameTime) {
            if (cleanFeed_->isVisible()) cleanFeed_->setFrame(img);
        });
        program_->shownBy(cleanFeed_, [feed = cleanFeed_] { return feed->isVisible() ? int(std::lround(feed->width() * feed->devicePixelRatioF())) : 0; });
        connect(cleanFeed_, &CleanFeedWindow::closed, this, [this] { statusBar()->showMessage(tr("Video output off"), 2000); });
    }
    const QList<QScreen*> screens = QGuiApplication::screens();
    QScreen* target = screenIndex >= 0 && screenIndex < screens.size() ? screens[screenIndex] : screen();
    if (target) {
        cleanFeed_->setScreen(target);
        cleanFeed_->setGeometry(target->geometry());
    }
    cleanFeed_->showFullScreen();
    cleanFeed_->raise();
    cleanFeed_->activateWindow();
    program_->requestFrame();
    return cleanFeed_;
}

void MainWindow::hideCleanFeed() {
    if (cleanFeed_ && cleanFeed_->isVisible()) cleanFeed_->close();
}

bool MainWindow::setSelectionSpeed(double sp, bool maintainPitch) {
    auto sel = state_->selectedClips();
    if (sel.empty()) return false;
    return state_->apply(tr("Speed / Duration"), [sel, sp, maintainPitch](Project& p, Sequence& s) {
        // One call per link group: setSpeed changes linked partners itself and ripples once.
        bool changed = false;
        std::set<Id> done;
        for (Id id : sel) {
            const Clip* cc = edit::clipById(s, id);
            if (!cc || done.count(id)) continue;
            for (Id l : edit::linkedClips(s, id)) done.insert(l);
            changed = edit::setMaintainPitch(p, s, id, maintainPitch) || changed;
            if (std::fabs(cc->speed - sp) < 1e-9) continue;
            const edit::Result r = edit::setSpeed(p, s, id, sp, true, cc->reverse);
            if (!r.ok) return r;
            changed = true;
        }
        return changed ? edit::Result{} : edit::Result::fail({});  // the same again is no edit
    });
}

void MainWindow::nudge(int frames) {
    auto sel = state_->selectedClips();
    if (sel.empty()) return;
    state_->apply(tr("Nudge"), [sel, frames](Project& p, Sequence& s) { return edit::moveClips(p, s, sel, frames, 0, 0); });
}

void MainWindow::matchFrame() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    // Through nested sequences and multicam clips to the file underneath.
    if (const auto match = edit::matchSource(state_->project(), *s, state_->playhead())) {
        openInSource(match->media);
        source_->seek(FrameTime(std::floor(match->frame + 1e-6)));
        return;
    }
    state_->message(tr("No video clip under the playhead"));
}

bool MainWindow::saveCopyForAnotherEditor(const QString& path) {
    Project copy = state_->project();
    setMergeBase(copy, copy);
    std::string err;
    if (!saveProject(copy, path.toStdString(), &err)) {
        QMessageBox::warning(this, tr("Save a Copy for Another Editor"), QString::fromStdString(err.empty() ? "Cannot save the copy" : err));
        return false;
    }
    statusBar()->showMessage(tr("Saved a copy to %1: Merge Project brings its changes back").arg(QDir::toNativeSeparators(path)), 6000);
    return true;
}

MergeDialog* MainWindow::mergeProjectDialog(const QString& theirs) {
    if (!state_->sequence()) return nullptr;
    auto* dlg = new MergeDialog(state_, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    if (!theirs.isEmpty()) dlg->setTheirs(theirs);
    dlg->show();
    return dlg;
}

CompareDialog* MainWindow::compareWith(Id before) {
    if (!state_->sequence() || !state_->project().findSequence(before)) return nullptr;
    auto* dlg = new CompareDialog(state_, before, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    return dlg;
}

QString MainWindow::selectionSummary() const {
    const Sequence* s = state_->sequence();
    if (!s || state_->selectedClips().empty()) return {};
    FrameTime first = std::numeric_limits<FrameTime>::max(), last = std::numeric_limits<FrameTime>::min();
    int n = 0;
    if (state_->selectedClips().size() > 8) {
        for (TrackRef r : allTracks(*s))
            for (const Clip& c : trackAt(*s, r)->clips)
                if (state_->isSelected(c.id)) {
                    first = std::min(first, c.start);
                    last = std::max(last, c.end());
                    ++n;
                }
    } else {
        for (Id id : state_->selectedClips())
            if (const Clip* c = edit::clipById(*s, id)) {
                first = std::min(first, c->start);
                last = std::max(last, c->end());
                ++n;
            }
    }
    if (!n) return {};
    const QString length = QString::fromStdString(formatTimecode(last - first, s->fps));
    return n == 1 ? tr("1 clip selected · %1").arg(length) : tr("%1 clips selected · %2").arg(n).arg(length);
}

bool MainWindow::reverseMatchFrame() {
    // The Source monitor's frame, found in the sequence: the first use after the playhead (round to the first), so
    // pressing it again steps through every use.
    const Sequence* s = state_->sequence();
    const Id media = state_->sourceMedia();
    if (!s || !media) {
        state_->message(tr("Open a clip in the Source monitor first"));
        return false;
    }
    const auto uses = edit::sourceFrameUses(*s, media, double(source_->position()));
    if (uses.empty()) {
        state_->message(tr("This frame is not used in %1").arg(QString::fromStdString(s->name)));
        return false;
    }
    const FrameTime now = state_->playhead();
    auto it = std::find_if(uses.begin(), uses.end(), [now](const edit::FrameUse& u) { return u.at > now; });
    if (it == uses.end()) it = uses.begin();
    state_->setPlayhead(it->at);
    state_->setSelection({it->clip});
    active_ = Monitor::Program;
    programDock_->raise();
    state_->message(uses.size() > 1 ? tr("Use %1 of %2 of this frame; Reverse Match Frame again for the next")
                                          .arg(int(it - uses.begin()) + 1)
                                          .arg(uses.size())
                                    : tr("Found the frame at %1").arg(QString::fromStdString(formatTimecode(it->at, s->fps))));
    return true;
}

void MainWindow::addMarker() {
    if (active_ == Monitor::Source) return;
    FrameTime t = state_->playhead();
    int n = state_->sequence() ? int(state_->sequence()->markers.size()) + 1 : 1;
    state_->edit(tr("Add Marker"), [t, n](Project&, Sequence& s) {
        edit::addMarker(s, Marker{t, 0, "Marker " + std::to_string(n), "", 0});
        return true;
    });
}

void MainWindow::addChapterMarker() {
    if (active_ == Monitor::Source || !state_->sequence()) return;
    const FrameTime t = state_->playhead();
    int n = 1;
    for (const Marker& m : state_->sequence()->markers) n += m.chapter;
    // A marker already at the playhead becomes a chapter; otherwise a new one is added.
    state_->edit(tr("Add Chapter Marker"), [t, n](Project&, Sequence& s) {
        for (Marker& m : s.markers)
            if (m.t == t) {
                if (m.chapter) return false;
                m.chapter = true;
                return true;
            }
        edit::addMarker(s, Marker{t, 0, "Chapter " + std::to_string(n), "", 0, true});
        return true;
    });
}

void MainWindow::addAdBreakMarker() {
    if (active_ == Monitor::Source || !state_->sequence()) return;
    const Sequence* seq = state_->sequence();
    // An ad break at the playhead, as long as In to Out when the playhead is the In point (else a place for one).
    const FrameTime t = state_->playhead();
    const FrameTime length = seq->inPoint == t && seq->outPoint >= t ? seq->outPoint + 1 - t : 0;  // (Out is the last frame in)
    int n = 1;
    for (const Marker& m : seq->markers) n += m.adBreak;
    state_->edit(tr("Add Ad Break Marker"), [t, n, length](Project&, Sequence& s) {
        for (Marker& m : s.markers)
            if (m.t == t) {
                if (m.adBreak) return false;
                m.adBreak = true;
                if (length > 0) m.duration = length;
                return true;
            }
        Marker m{t, length, "Ad Break " + std::to_string(n), "", 0};
        m.adBreak = true;
        edit::addMarker(s, m);
        return true;
    });
}

bool MainWindow::selectNearestEdit() {
    const Sequence* s = state_->sequence();
    const int vt = state_->targetVideoTrack();
    if (!s || vt < 0 || vt >= int(s->videoTracks.size())) return false;
    const Track& t = s->videoTracks[size_t(vt)];
    const FrameTime at = state_->playhead();
    // Every clip start and end on the target track is an edit point; the nearest wins.
    FrameTime best = -1;
    for (const Clip& c : t.clips)
        for (FrameTime f : {c.start, c.end()})
            if (best < 0 || std::llabs(f - at) < std::llabs(best - at)) best = f;
    if (best < 0) {
        statusBar()->showMessage(tr("No edit on the target video track"), 4000);
        return false;
    }
    TrimEdit e;
    e.track = {TrackKind::Video, vt};
    for (const Clip& c : t.clips) {
        if (c.end() == best) e.outgoing = c.id;
        if (c.start == best) e.incoming = c.id;
    }
    e.side = e.outgoing && e.incoming ? 0 : e.outgoing ? 1 : 2;
    selectTrimEdit(e);
    state_->setPlayhead(best);
    showTrimEdit();
    return true;
}

void MainWindow::cycleTrimSide() {
    if (!trimEdit_) return;
    // Roll, then the outgoing side, then the incoming side (sides only where there is a clip).
    for (int i = 0; i < 3; ++i) {
        trimEdit_->side = (trimEdit_->side + 1) % 3;
        const int side = trimEdit_->side;
        if ((side == 0 && trimEdit_->outgoing && trimEdit_->incoming) || (side == 1 && trimEdit_->outgoing) || (side == 2 && trimEdit_->incoming)) break;
    }
    showTrimEdit();
}

bool MainWindow::trimSelectedEdit(FrameTime delta) {
    if (!trimEdit_) {
        statusBar()->showMessage(tr("Select an edit to trim first (Shift+T)"), 4000);
        return false;
    }
    const TrimEdit e = *trimEdit_;
    const bool ok = state_->apply(tr("Trim"), [e, delta](Project& p, Sequence& s) {
        if (e.side == 0) return edit::roll(p, s, e.outgoing, e.incoming, delta);
        if (e.side == 1) return edit::trim(p, s, e.outgoing, edit::Edge::Out, delta, edit::TrimMode::Ripple);
        return edit::trim(p, s, e.incoming, edit::Edge::In, delta, edit::TrimMode::Ripple);
    });
    showTrimEdit();
    return ok;
}

bool MainWindow::extendEdit() {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    const FrameTime target = state_->playhead();
    // In Trim mode: the selected edit, on its side, to the playhead.
    if (trimEdit_) {
        const Clip* out = trimEdit_->outgoing ? edit::clipById(*s, trimEdit_->outgoing) : nullptr;
        const Clip* in = trimEdit_->incoming ? edit::clipById(*s, trimEdit_->incoming) : nullptr;
        if (!out && !in) return false;
        const FrameTime cut = trimEdit_->side == 2 && in ? in->start : out ? out->end() : in->start;
        return target != cut && trimSelectedEdit(target - cut);
    }
    // Else each selected clip's nearest edge, or the clip edge nearest the playhead on the target video track.
    std::vector<Id> clips = state_->selectedClips();
    if (clips.empty()) {
        if (const Track* t = trackAt(*s, {TrackKind::Video, state_->targetVideoTrack()})) {
            FrameTime best = std::numeric_limits<FrameTime>::max();
            Id nearest = 0;
            for (const Clip& c : t->clips)
                for (FrameTime e : {c.start, c.end()})
                    if (std::llabs(e - target) < best) best = std::llabs(e - target), nearest = c.id;
            if (nearest) clips.push_back(nearest);
        }
    }
    if (clips.empty()) {
        state_->message(tr("Select a clip or an edit to extend to the playhead"));
        return false;
    }
    return state_->apply(tr("Extend Edit"), [clips, target](Project& p, Sequence& sq) {
        edit::Result last = edit::Result::fail(""), all;
        bool any = false;
        for (Id id : clips) {
            const edit::Result r = edit::extendEdit(p, sq, id, target);
            if (r.ok) any = true;
            else if (!r.error.empty()) last = r;
        }
        return any ? all : last;
    });
}

bool MainWindow::shuttleTrim(int direction) {
    if (!trimEdit_ || !state_->sequence() || direction == 0) return false;
    if (!startTrimShuttle()) return false;
    // Again the same way: faster (up to 8x); the other way: 1x that way.
    double& v = trimShuttle_->speed;
    v = (v > 0) == (direction > 0) && v != 0 ? std::clamp(v * 2, -8.0, 8.0) : double(direction);
    trimShuttleLast_ = QDateTime::currentMSecsSinceEpoch();
    if (!trimShuttleManual_) trimShuttleTimer_->start();
    statusBar()->showMessage(tr("Dynamic trim at %1x: K keeps it, Esc puts it back").arg(v), 4000);
    return true;
}

bool MainWindow::shuttleTrimAt(double speed) {
    if (!trimEdit_ || !state_->sequence()) return false;
    if (speed == 0) return stopTrimShuttle(true);
    if (!startTrimShuttle()) return false;
    // (what played at the speed before counted up to now)
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!trimShuttleManual_ && trimShuttle_->speed != 0) advanceTrimShuttle(double(now - trimShuttleLast_) / 1000.0);
    if (!trimShuttle_) return false;
    trimShuttle_->speed = speed;
    trimShuttleLast_ = now;
    if (!trimShuttleManual_) trimShuttleTimer_->start();
    statusBar()->showMessage(tr("Dynamic trim at %1x: the shuttle's middle keeps it").arg(speed), 4000);
    return true;
}

bool MainWindow::startTrimShuttle() {
    if (!trimShuttle_) {
        if (state_->inGesture()) return false;
        activeController()->shuttle(0);
        trimShuttle_.emplace();
        state_->beginGesture(tr("Dynamic Trim"));
        if (!trimShuttleTimer_) {
            trimShuttleTimer_ = new QTimer(this);
            trimShuttleTimer_->setInterval(20);
            connect(trimShuttleTimer_, &QTimer::timeout, this, [this] {
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                advanceTrimShuttle(double(now - trimShuttleLast_) / 1000.0);
                trimShuttleLast_ = now;
            });
        }
    }
    return true;
}

void MainWindow::advanceTrimShuttle(double seconds) {
    const Sequence* s = state_->sequence();
    if (!trimShuttle_ || !trimEdit_ || !s || trimShuttle_->speed == 0) return;
    trimShuttle_->played += trimShuttle_->speed * seconds * s->fpsValue();
    const FrameTime want = FrameTime(std::llround(trimShuttle_->played));
    if (want == trimShuttle_->applied) return;
    const TrimEdit e = *trimEdit_;
    auto trim = [e](Project& p, Sequence& sq, FrameTime delta) {
        if (delta == 0) return true;
        if (e.side == 0) return edit::roll(p, sq, e.outgoing, e.incoming, delta).ok;
        if (e.side == 1) return edit::trim(p, sq, e.outgoing, edit::Edge::Out, delta, edit::TrimMode::Ripple).ok;
        return edit::trim(p, sq, e.incoming, edit::Edge::In, delta, edit::TrimMode::Ripple).ok;
    };
    // As far as the media (or the clip) allows: a frame at a time back towards the last trim that worked.
    const FrameTime from = trimShuttle_->applied;
    FrameTime reached = from;
    // How far a trim really moved the edit (edits stop short at a clip's or its media's end).
    auto moved = [e](const Sequence& before, const Sequence& after) -> FrameTime {
        const Id id = e.side == 2 ? e.incoming : e.outgoing;
        const Clip* a = edit::clipById(before, id);
        const Clip* b = edit::clipById(after, id);
        if (!a || !b) return 0;
        return e.side == 2 ? a->duration - b->duration : b->end() - a->end();
    };
    state_->updateGesture([&](Project& p, Sequence& sq) {
        for (FrameTime d = want; d != from; d += want > from ? -1 : 1) {
            Project trial = p;
            Sequence& ts = *trial.findSequence(sq.id);
            if (trim(trial, ts, d)) {
                reached = moved(sq, ts);
                break;
            }
        }
        trim(p, sq, reached);
    });
    trimShuttle_->applied = reached;
    if (reached != want) {
        trimShuttle_->played = double(reached);
        trimShuttle_->speed = 0;
        if (trimShuttleTimer_) trimShuttleTimer_->stop();
        statusBar()->showMessage(tr("The trim can go no further: K keeps it, Esc puts it back"), 5000);
    }
    showTrimEdit();
}

bool MainWindow::stopTrimShuttle(bool keep) {
    if (!trimShuttle_) return false;
    if (trimShuttleTimer_) trimShuttleTimer_->stop();
    const FrameTime applied = trimShuttle_->applied;
    trimShuttle_.reset();
    state_->endGesture(keep);
    showTrimEdit();
    if (keep && applied) statusBar()->showMessage(tr("Trimmed %1 frame(s)").arg(applied), 4000);
    return true;
}

namespace {
bool sameEdit(const MainWindow::TrimEdit& a, const MainWindow::TrimEdit& b) { return a.outgoing == b.outgoing && a.incoming == b.incoming; }
}  // namespace

void MainWindow::rememberTrimEdit(const TrimEdit& e) {
    // Once each, the latest last.
    trimHistory_.erase(std::remove_if(trimHistory_.begin(), trimHistory_.end(), [&](const TrimEdit& o) { return sameEdit(o, e); }),
                       trimHistory_.end());
    trimHistory_.push_back(e);
    if (trimHistory_.size() > 32) trimHistory_.erase(trimHistory_.begin());
}

void MainWindow::selectTrimEdit(const TrimEdit& e) {
    if (trimEdit_ && !sameEdit(*trimEdit_, e)) rememberTrimEdit(*trimEdit_);
    trimEdit_ = e;
    trimSelection_ = state_->selectedClips();
}

bool MainWindow::reselectLastEditPoints() {
    const Sequence* s = state_->sequence();
    // Its clips still there, and a roll's still meeting.
    auto usable = [&](const TrimEdit& e) {
        const Clip* out = s && e.outgoing ? edit::clipById(*s, e.outgoing) : nullptr;
        const Clip* in = s && e.incoming ? edit::clipById(*s, e.incoming) : nullptr;
        if ((e.outgoing && !out) || (e.incoming && !in) || (!out && !in)) return false;
        return !(out && in) || out->end() == in->start;
    };
    while (!trimHistory_.empty()) {
        const TrimEdit e = trimHistory_.back();
        trimHistory_.pop_back();
        if (!usable(e) || (trimEdit_ && sameEdit(*trimEdit_, e))) continue;
        stopTrimShuttle(true);
        selectTrimEdit(e);
        showTrimEdit();
        return true;
    }
    statusBar()->showMessage(tr("No edit points to reselect"), 4000);
    return false;
}

void MainWindow::endTrimMode() {
    stopTrimShuttle(false);
    if (!trimEdit_) return;
    rememberTrimEdit(*trimEdit_);
    trimEdit_.reset();
    timeline_->clearTrimEdit();
    programPanel_->endTrimView();
}

void MainWindow::showTrimEdit() {
    const Sequence* s = state_->sequence();
    const Clip* out = s && trimEdit_ && trimEdit_->outgoing ? edit::clipById(*s, trimEdit_->outgoing) : nullptr;
    const Clip* in = s && trimEdit_ && trimEdit_->incoming ? edit::clipById(*s, trimEdit_->incoming) : nullptr;
    if (!trimEdit_ || (!out && !in)) {
        endTrimMode();
        return;
    }
    timeline_->setTrimEdit(trimEdit_->outgoing, trimEdit_->incoming, trimEdit_->side);
    // The playhead and the two-up follow the edit: the outgoing side's last frame and the incoming side's first.
    const FrameTime cut = trimEdit_->side == 2 && in ? in->start : out ? out->end() : in->start;
    const FrameTime left = trimEdit_->side == 2 && in ? in->start - 1 : cut - 1, right = trimEdit_->side == 1 && out ? out->end() : cut;
    state_->setPlayhead(cut);
    auto label = [&](const Clip* c, FrameTime f) {
        return (c ? QString::fromStdString(c->name) + QStringLiteral("  ") : QString()) + QString::fromStdString(formatTimecode(f, s->fps));
    };
    emit timeline_->trimViewChanged(left, right, label(out, left), label(in, right));
    const char* sides[] = {QT_TR_NOOP("both sides (roll)"), QT_TR_NOOP("the outgoing side"), QT_TR_NOOP("the incoming side")};
    statusBar()->showMessage(tr("Trimming %1: Ctrl+Left/Right a frame, with Shift five; Alt+T changes side; Esc ends").arg(tr(sides[trimEdit_->side])), 6000);
}

void MainWindow::addClipMarker() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    const FrameTime t = state_->playhead();
    // The selected clip under the playhead (picture or sound), else the picture there.
    const Clip* target = nullptr;
    for (Id id : state_->selectedClips())
        if (const Clip* c = edit::clipById(*s, id); c && c->contains(t)) {
            target = c;
            break;
        }
    if (!target) target = clipForCommand();
    if (!target) {
        statusBar()->showMessage(tr("Select a clip under the playhead to mark it"), 5000);
        return;
    }
    const Id id = target->id;
    const std::string name = "Marker " + std::to_string(target->markers.size() + 1);
    state_->edit(tr("Add Clip Marker"), [id, t, name](Project&, Sequence& sq) { return edit::addClipMarker(sq, id, t, Marker{0, 0, name, "", 0}); });
}

bool MainWindow::exportMarkers(const QString& path) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext == QLatin1String("pdf")) return exportMarkersPdf(path);
    const std::string text = ext == QLatin1String("txt") ? markersToAvidLocators(*s) : ext == QLatin1String("edl") ? markersToResolveEdl(*s) : markersToCsv(*s);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(text.data(), qint64(text.size())) != qint64(text.size())) {
        statusBar()->showMessage(tr("Cannot write %1").arg(path), 6000);
        return false;
    }
    statusBar()->showMessage(tr("Exported %n marker(s) to %1", nullptr, int(s->markers.size())).arg(QFileInfo(path).fileName()), 6000);
    return true;
}

bool MainWindow::exportMarkersPdf(const QString& path) {
    // Resolve 21.1's marker list as a PDF: a page header, then each marker with a picture of its frame, timecode,
    // length, colour and notes, for a review or a client.
    const Sequence* s = state_->sequence();
    if (!s) return false;
    QTextDocument doc;
    const double fps = s->fpsValue();
    auto tc = [&](FrameTime f) { return QString::fromStdString(formatTimecode(f, s->fps)); };
    QString html = QStringLiteral("<h2>%1</h2><p style='color:#555'>%2 · %3 × %4 · %5 fps · %6</p>")
                       .arg(QString(s->name.c_str()).toHtmlEscaped(),
                            tr("%n marker(s)", nullptr, int(s->markers.size())))
                       .arg(s->width)
                       .arg(s->height)
                       .arg(fps, 0, 'f', 3)
                       .arg(QLocale().toString(QDateTime::currentDateTime(), QLocale::ShortFormat));
    html += QStringLiteral("<table cellspacing='0' cellpadding='4' border='1' style='border-collapse:collapse' width='100%'>"
                           "<tr style='background:#eee'><th></th><th>#</th><th>%1</th><th>%2</th><th>%3</th><th>%4</th><th>%5</th></tr>")
                .arg(tr("Marker"), tr("Timecode"), tr("Duration"), tr("Marker Colour"), tr("Notes"));
    RenderOptions o;
    o.scale = std::min(1.0, 192.0 / std::max(1, s->width));
    o.displaySpace = "rec709";
    for (size_t i = 0; i < s->markers.size(); ++i) {
        const Marker& mk = s->markers[i];
        QString picture;
        if (s->duration() > 0) {
            const Image view = renderProgramFrame(state_->project(), *s, std::clamp<FrameTime>(mk.t, 0, s->duration() - 1), o);
            if (!view.empty()) {
                QImage img(view.width, view.height, QImage::Format_RGBA8888);
                toRgba8(view, img.bits(), size_t(img.bytesPerLine()));
                const QUrl url(QStringLiteral("marker:%1").arg(i));
                doc.addResource(QTextDocument::ImageResource, url, img);
                picture = QStringLiteral("<img src='%1' width='%2'>").arg(url.toString()).arg(img.width());
            }
        }
        const QColor colour = theme::labelColor(mk.color);
        const QString swatch = colour.isValid() ? QStringLiteral("<span style='background:%1'>&nbsp;&nbsp;&nbsp;&nbsp;</span> %2")
                                                      .arg(colour.name(), language::engine(theme::labelName(mk.color)))
                                                : QString();
        html += QStringLiteral("<tr><td>%1</td><td>%2</td><td><b>%3</b>%4</td><td>%5</td><td>%6</td><td>%7</td><td>%8</td></tr>")
                    .arg(picture)
                    .arg(i + 1)
                    .arg(QString::fromStdString(mk.name).toHtmlEscaped(), mk.chapter ? tr(" (chapter)") : QString(), tc(mk.t),
                         mk.duration > 0 ? tc(mk.duration) : QString(), swatch, QString::fromStdString(mk.comment).toHtmlEscaped());
    }
    html += QStringLiteral("</table>");
    doc.setHtml(html);
    QPdfWriter writer(path);
    writer.setPageSize(QPageSize(QPageSize::A4));
    writer.setPageOrientation(QPageLayout::Landscape);
    writer.setTitle(tr("Markers: %1").arg(QString::fromStdString(s->name)));
    writer.setCreator(QStringLiteral("Montage"));
    doc.print(&writer);
    if (!QFileInfo(path).exists() || QFileInfo(path).size() == 0) {
        statusBar()->showMessage(tr("Cannot write %1").arg(path), 6000);
        return false;
    }
    statusBar()->showMessage(tr("Exported %n marker(s) to %1", nullptr, int(s->markers.size())).arg(QFileInfo(path).fileName()), 6000);
    return true;
}

int MainWindow::importMarkers(const QString& path) {
    const Sequence* s = state_->sequence();
    QFile f(path);
    if (!s || !f.open(QIODevice::ReadOnly)) {
        statusBar()->showMessage(tr("Cannot read %1").arg(path), 6000);
        return 0;
    }
    std::vector<Marker> markers;
    std::string err;
    if (!parseMarkerList(f.readAll().toStdString(), *s, markers, &err)) {
        statusBar()->showMessage(QString::fromStdString(err), 6000);
        return 0;
    }
    MarkerImport result;
    state_->edit(tr("Import Markers"), [&](Project&, Sequence& sq) {
        result = addImportedMarkers(sq, markers);
        return true;
    });
    QString msg = tr("Imported %n marker(s)", nullptr, result.added);
    if (result.updated) msg += tr(", brought %n up to date", nullptr, result.updated);
    statusBar()->showMessage(msg, 6000);
    return result.added + result.updated;
}

int MainWindow::importAle(const QString& path, bool cdlToClips) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        state_->message(tr("Cannot read %1").arg(path), 6000);
        return -1;
    }
    AleTable table;
    std::string err;
    if (!parseAle(f.readAll().toStdString(), table, &err)) {
        state_->message(QString::fromStdString(err), 6000);
        return -1;
    }
    AleImport result;
    state_->edit(tr("Import ALE"), [&](Project& p, Sequence&) {
        result = applyAle(p, table, cdlToClips);
        return !result.matched.empty();
    });
    QString msg = tr("ALE: %1 of %2 rows matched media").arg(result.matched.size()).arg(result.rows);
    if (result.cdls) msg += tr(", %n CDL(s)", nullptr, result.cdls);
    if (result.clips) msg += tr(", %n clip(s) graded", nullptr, result.clips);
    if (!result.unmatched.empty()) msg += tr("; not found: %1").arg(QString::fromStdString(result.unmatched.front())) + (result.unmatched.size() > 1 ? tr(" and %n more", nullptr, int(result.unmatched.size() - 1)) : QString());
    state_->message(msg, 8000);
    return int(result.matched.size());
}

bool MainWindow::exportFilmLists(const QString& path, Id earlier) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    const Project& p = state_->project();
    const FilmLists lists = filmLists(p, *s);
    std::optional<CutChanges> changes;
    if (const Sequence* old = earlier ? p.findSequence(earlier) : nullptr) {
        std::string err;
        changes = cutChanges(p, *old, *s, &err);
        if (!err.empty()) {
            state_->message(QString::fromStdString(err), 6000);
            return false;
        }
    }
    QString err;
    if (!writeFilmLists(lists, changes ? &*changes : nullptr, path, &err)) {
        state_->message(err, 6000);
        return false;
    }
    state_->message(tr("Wrote film lists of %n event(s) to %1", nullptr, int(lists.events.size())).arg(QFileInfo(path).fileName()), 6000);
    return true;
}

int MainWindow::importFdl(const QString& path) {
    std::string json, err;
    FdlDocument doc;
    if (!readFdlFile(path.toStdString(), json, doc, &err)) {
        state_->message(QString::fromStdString(err), 8000);
        return -1;
    }
    const std::vector<Id> chosen = bin_ ? bin_->selectedMedia() : std::vector<Id>{};
    if (!state_->sequence()) {
        state_->message(tr("Open a sequence first"), 6000);
        return 0;
    }
    int attached = 0;
    state_->edit(tr("Import FDL"), [&](Project& p, Sequence&) {
        attached = attachFdl(p, json, chosen, &err);
        return attached > 0;
    });
    if (!attached) {
        state_->message(QString::fromStdString(err), 8000);
        return 0;
    }
    state_->message(tr("FDL attached to %n media item(s)", nullptr, attached), 6000);
    for (MonitorPanel* m : {sourcePanel_, programPanel_})
        if (m) m->viewer()->update();
    return attached;
}

bool MainWindow::exportFdl(const QString& path) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    std::string err;
    const std::string json = sequenceFdl(state_->project(), *s, state_->selectedClips(), &err);
    QSaveFile f(path);
    if (json.empty() || !f.open(QIODevice::WriteOnly) || f.write(json.data(), qint64(json.size())) != qint64(json.size()) || !f.commit()) {
        state_->message(json.empty() ? QString::fromStdString(err) : tr("Cannot write %1").arg(path), 6000);
        return false;
    }
    state_->message(tr("Wrote the FDL %1").arg(QFileInfo(path).fileName()), 6000);
    return true;
}

int MainWindow::frameWithFdl(const QString& templatePath, const QString& templateId, bool resizeSequence) {
    std::string templates;
    if (!templatePath.isEmpty()) {
        FdlDocument doc;
        std::string err;
        if (!readFdlFile(templatePath.toStdString(), templates, doc, &err)) {
            state_->message(QString::fromStdString(err), 8000);
            return -1;
        }
    }
    std::vector<Id> framed;
    std::vector<std::string> skipped;
    std::string err;
    const std::vector<Id> clips = state_->selectedClips();
    state_->edit(tr("Frame with FDL"), [&](Project& p, Sequence& s) {
        framed = frameClipsWithFdl(p, s, clips, templates, templateId.toStdString(), resizeSequence, &skipped, &err);
        return !framed.empty();
    });
    QString msg = framed.empty() ? QString::fromStdString(err) : tr("Framed %n clip(s)", nullptr, int(framed.size()));
    if (!framed.empty() && !skipped.empty())
        msg += tr("; not %1").arg(QString::fromStdString(skipped.front())) + (skipped.size() > 1 ? tr(" and %n more", nullptr, int(skipped.size() - 1)) : QString());
    state_->message(msg, 8000);
    return int(framed.size());
}

void MainWindow::fdlFramingDialog() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Frame with FDL Template"));
    dlg.setObjectName(QStringLiteral("fdlTemplateDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* file = new QLineEdit(&dlg);
    file->setObjectName(QStringLiteral("fdlTemplateFile"));
    file->setPlaceholderText(tr("The footage's own FDL"));
    auto* browse = new QPushButton(tr("Choose…"), &dlg);
    auto* fileRow = new QHBoxLayout;
    fileRow->addWidget(file, 1);
    fileRow->addWidget(browse);
    form->addRow(tr("Canvas templates from:"), fileRow);
    auto* templ = new QComboBox(&dlg);
    templ->setObjectName(QStringLiteral("fdlTemplate"));
    form->addRow(tr("Template:"), templ);
    auto* resize = new QCheckBox(tr("Make the sequence the template's canvas size"), &dlg);
    resize->setObjectName(QStringLiteral("fdlResize"));
    form->addRow(QString(), resize);
    // The templates on offer: the file's, or those of the footage in the sequence.
    auto fill = [this, file, templ, s] {
        templ->clear();
        std::vector<FdlTemplate> list;
        FdlDocument doc;
        std::string json;
        if (!file->text().trimmed().isEmpty()) {
            if (readFdlFile(file->text().trimmed().toStdString(), json, doc, nullptr)) list = doc.templates;
        } else {
            for (const Track& t : s->videoTracks)
                for (const Clip& c : t.clips)
                    if (const MediaItem* m = c.mediaId ? state_->project().findMedia(c.mediaId) : nullptr; m && mediaFdl(*m, doc))
                        for (const FdlTemplate& ft : doc.templates)
                            if (std::none_of(list.begin(), list.end(), [&](const FdlTemplate& x) { return x.id == ft.id; })) list.push_back(ft);
        }
        for (const FdlTemplate& ft : list)
            templ->addItem(QStringLiteral("%1 (%2 × %3)").arg(QString::fromStdString(ft.label.empty() ? ft.id : ft.label)).arg(ft.width).arg(ft.height),
                           QString::fromStdString(ft.id));
    };
    connect(browse, &QPushButton::clicked, &dlg, [&] {
        const QString path = QFileDialog::getOpenFileName(&dlg, tr("Canvas Templates"), QString(), tr("ASC Framing Decision Lists (*.fdl *.json);;All files (*)"));
        if (!path.isEmpty()) file->setText(path);
        fill();
    });
    connect(file, &QLineEdit::editingFinished, &dlg, fill);
    fill();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    if (templ->count() == 0) {
        state_->message(tr("No canvas templates: choose an FDL with some"), 6000);
        return;
    }
    frameWithFdl(file->text().trimmed(), templ->currentData().toString(), resize->isChecked());
}

bool MainWindow::exportAle(const QString& path) {
    std::vector<Id> ids = bin_->selectedMedia();
    if (ids.empty())
        for (const MediaItem& m : state_->project().media) ids.push_back(m.id);
    const Sequence* s = state_->sequence();
    const AleTable table = aleFromMedia(state_->project(), ids, s ? s->fps : Rational{24, 1});
    if (table.rows.empty()) {
        state_->message(tr("No media to log: stills and sequences are left out of an ALE"), 6000);
        return false;
    }
    QSaveFile f(path);
    const std::string text = writeAle(table);
    if (!f.open(QIODevice::WriteOnly) || f.write(text.data(), qint64(text.size())) != qint64(text.size()) || !f.commit()) {
        state_->message(tr("Cannot write %1").arg(path), 6000);
        return false;
    }
    state_->message(tr("Wrote %n media item(s) to %1", nullptr, int(table.rows.size())).arg(QFileInfo(path).fileName()), 6000);
    return true;
}

int MainWindow::importCdl(const QString& path) {
    const Sequence* s = state_->sequence();
    QFile f(path);
    if (!s || !f.open(QIODevice::ReadOnly)) {
        state_->message(tr("Cannot read %1").arg(path), 6000);
        return 0;
    }
    std::string err;
    const std::vector<Cdl> cdls = parseCdlXml(f.readAll().toStdString(), &err);
    if (cdls.empty()) {
        state_->message(QString::fromStdString(err), 6000);
        return 0;
    }
    std::vector<Id> clips;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Video) clips.push_back(id);
    if (clips.empty()) {
        state_->message(tr("Select the video clips to grade with the CDL"), 6000);
        return 0;
    }
    int graded = 0;
    state_->edit(tr("Import CDL"), [&](Project& p, Sequence& sq) {
        for (Id id : clips) {
            Clip* c = edit::clipById(sq, id);
            if (!c || c->isGenerator()) continue;
            const Cdl* use = cdls.size() == 1 ? &cdls.front() : nullptr;
            if (!use) {
                // A collection: the correction named after this clip, its file or its tape.
                std::vector<std::string> names{c->name};
                if (const MediaItem* m = p.findMedia(c->mediaId)) {
                    names.push_back(m->name);
                    if (!m->path.empty()) names.push_back(QFileInfo(QString::fromStdString(uninterpretedPath(m->path))).fileName().toStdString());
                    if (auto tape = m->metadata.find("tape"); tape != m->metadata.end()) names.push_back(tape->second);
                }
                use = matchCdl(cdls, names);
            }
            if (!use) continue;
            setClipCdl(p, *c, *use);
            ++graded;
        }
        return graded > 0;
    });
    QString msg = graded ? tr("Graded %n clip(s) with the CDL", nullptr, graded) : tr("No correction in the file matched the selected clips");
    if (!err.empty()) msg += tr(" (%1)").arg(QString::fromStdString(err));  // corrections left out
    state_->message(msg, 8000);
    return graded;
}

bool MainWindow::exportCdl(const QString& path) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    std::vector<const Clip*> clips;
    for (Id id : state_->selectedClips())
        if (const Clip* c = edit::clipById(*s, id)) clips.push_back(c);
    if (clips.empty())
        for (const Track& t : s->videoTracks)
            for (const Clip& c : t.clips) clips.push_back(&c);
    std::vector<Cdl> cdls;
    for (const Clip* c : clips) {
        Cdl cdl;
        if (!clipCdl(*c, 0, cdl)) continue;
        if (cdl.id.empty()) cdl.id = c->name;
        cdls.push_back(cdl);
    }
    if (cdls.empty()) {
        state_->message(tr("No clip here has an ASC CDL"), 6000);
        return false;
    }
    const CdlFormat format = cdlFormatFor(path.toStdString());
    if (format == CdlFormat::Cc && cdls.size() > 1) {
        state_->message(tr("A .cc file holds one correction: select one clip, or export a .ccc or .cdl"), 6000);
        return false;
    }
    QSaveFile f(path);
    const std::string xml = writeCdlXml(cdls, format);
    if (!f.open(QIODevice::WriteOnly) || f.write(xml.data(), qint64(xml.size())) != qint64(xml.size()) || !f.commit()) {
        state_->message(tr("Cannot write %1").arg(path), 6000);
        return false;
    }
    state_->message(tr("Wrote %n CDL(s) to %1", nullptr, int(cdls.size())).arg(QFileInfo(path).fileName()), 6000);
    return true;
}

int MainWindow::importAmf(const QString& path, int setSpace) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    AmfDocument amf;
    std::string err;
    if (!readAmf(path.toStdString(), amf, &err)) {
        state_->message(QString::fromStdString(err), 6000);
        return 0;
    }
    // The selected clips (those the AMF names, when it names some of them), else the clips it names.
    std::vector<Id> clips, named;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Video) {
            clips.push_back(id);
            if (amfMatchesClip(amf, state_->project(), *edit::clipById(*s, id))) named.push_back(id);
        }
    if (!named.empty()) clips = named;
    AmfImportOptions o;
    if (!amf.outputSpace.empty() && (amf.outputSpace != s->colorSpace || (findColorSpace(amf.outputSpace)->hdr() && amf.outputPeakNits != s->hdrPeakNits))) {
        if (setSpace < 0) {
            const ColorSpace* out = findColorSpace(amf.outputSpace);
            const QString what = out->hdr() ? tr("%1 at %2 nits").arg(language::engine(out->label)).arg(amf.outputPeakNits)
                                            : language::engine(out->label);
            setSpace = QMessageBox::question(this, tr("Import ACES Metadata"),
                                             tr("Its output transform is for %1. Make that the sequence's colour space?").arg(what)) == QMessageBox::Yes;
        }
        o.setSequenceSpace = setSpace > 0;
    }
    AmfImportResult r;
    state_->edit(tr("Import ACES Metadata"), [&](Project& p, Sequence& sq) {
        r = applyAmf(p, sq, clips, amf, o);
        return r.clips > 0;
    });
    QStringList notes;
    for (const std::string& n : r.notes) notes << QString::fromStdString(n);
    QString msg = r.clips ? tr("Gave %n clip(s) the ACES pipeline from %1", nullptr, r.clips).arg(QFileInfo(path).fileName()) : QString();
    if (!notes.isEmpty()) msg = msg.isEmpty() ? notes.join(QStringLiteral("; ")) : msg + tr(" (%1)").arg(notes.join(QStringLiteral("; ")));
    if (msg.isEmpty()) msg = tr("No clip here took the ACES Metadata File");
    state_->message(msg, 10000);
    return r.clips;
}

int MainWindow::exportAmf(const QString& target) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    std::vector<const Clip*> clips;
    for (Id id : state_->selectedClips())
        if (const Clip* c = edit::clipById(*s, id); c && c->mediaId && !c->isGenerator()) clips.push_back(c);
    if (clips.empty()) return 0;
    int written = 0;
    QStringList notes;
    std::set<QString> used;
    for (const Clip* c : clips) {
        QString path = target;
        if (clips.size() > 1) {
            // One per clip in the folder, named after it.
            QString base = QString::fromStdString(c->name).replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]+")), QStringLiteral("_"));
            if (base.isEmpty() || base.startsWith(QLatin1Char('.'))) base = QStringLiteral("clip") + base;
            QString name = base;
            for (int n = 2; used.count(name); ++n) name = base + QStringLiteral("_%1").arg(n);
            used.insert(name);
            path = QDir(target).filePath(name + QStringLiteral(".amf"));
        }
        std::vector<std::string> said;
        std::string err;
        if (!writeClipAmf(state_->project(), *s, *c, path.toStdString(), &said, {}, &err)) {
            state_->message(QString::fromStdString(err), 6000);
            return written;
        }
        for (const std::string& n : said)
            if (!notes.contains(QString::fromStdString(n))) notes << QString::fromStdString(n);
        ++written;
    }
    QString msg = tr("Wrote %n ACES Metadata File(s)", nullptr, written);
    if (!notes.isEmpty()) msg += tr(" (%1)").arg(notes.join(QStringLiteral("; ")));
    state_->message(msg, 10000);
    return written;
}

bool MainWindow::setBinauralHrtfChoice(const QString& choice, bool quiet) {
    auto refuse = [&](const QString& why) {
        if (!quiet) QMessageBox::warning(this, tr("Binaural Monitoring"), why);
        return false;
    };
    if (!choice.isEmpty()) {
        if (!sofaSupported()) return refuse(tr("This build of Montage cannot read SOFA files (it was built without libmysofa)."));
        if (choice == "ku100") {
            if (!sadieKu100Pack().installed() &&
                (quiet || !ensureModelPack(this, sadieKu100Pack(), tr("Binaural Monitoring"),
                                           tr("Ambisonic sound is heard through the head-related impulse responses of a Neumann KU100 "
                                              "dummy head, measured for the University of York's SADIE II database (Apache-2.0)."))))
                return false;
        } else {
            std::string why;
            if (!readSofa(choice.toStdString(), 48000, &why))
                return refuse(tr("%1 cannot be used: %2").arg(QFileInfo(choice).fileName(), QString::fromStdString(why)));
        }
    }
    setBinauralHrtf(choice.toStdString());
    appSettings().setValue("playback/binauralHrtf", choice);
    return true;
}

int MainWindow::suggestChapterMarkers(double minSeconds, bool ask) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    std::string err;
    auto find = [&](double secs) {
        ChapterOptions o;
        o.minSeconds = secs;
        return montage::suggestChapters(state_->project(), *s, o, &err);
    };
    std::vector<SuggestedChapter> chapters = find(minSeconds);
    // (With the dialog, the language model can still be asked when the wording alone finds no chapters.)
    if (chapters.empty() && (!ask || !languageModelAvailable())) {
        state_->message(QString::fromStdString(err), 6000);
        return 0;
    }
    bool replace = true;
    if (ask) {
        QDialog dlg(this);
        dlg.setObjectName(QStringLiteral("suggestChaptersDialog"));
        dlg.setWindowTitle(tr("Suggest Chapters"));
        auto* lay = new QVBoxLayout(&dlg);
        auto* form = new QFormLayout;
        auto* shortest = new QSpinBox(&dlg);
        shortest->setObjectName(QStringLiteral("chapterMinSeconds"));
        shortest->setRange(10, 3600);
        shortest->setSuffix(tr(" s"));
        shortest->setValue(int(minSeconds));
        form->addRow(tr("Shortest chapter:"), shortest);
        lay->addLayout(form);
        // The language model reads the whole talk: chapters where it moves on, titled as a person would.
        auto* askModel = new QPushButton(tr("Ask the Language Model"), &dlg);
        askModel->setObjectName(QStringLiteral("chapterAskModel"));
        askModel->setToolTip(tr("Find the chapters and title them with a language model on this computer (Granite 4.0 Micro)"));
        askModel->setEnabled(languageModelAvailable());
        auto* note = new QLabel(chapters.empty() ? QString::fromStdString(err) : QString(), &dlg);
        note->setWordWrap(true);
        auto* askRow = new QHBoxLayout;
        askRow->addWidget(askModel);
        askRow->addWidget(note, 1);
        lay->addLayout(askRow);
        auto* table = new QTableWidget(0, 2, &dlg);
        table->setObjectName(QStringLiteral("chapterTable"));
        table->setHorizontalHeaderLabels({tr("Starts"), tr("Title (double-click to rename)")});
        table->horizontalHeader()->setStretchLastSection(true);
        table->verticalHeader()->hide();
        table->setMinimumSize(420, 220);
        lay->addWidget(table, 1);
        auto* keep = new QCheckBox(tr("Keep the chapter markers already there"), &dlg);
        keep->setObjectName(QStringLiteral("keepChapters"));
        lay->addWidget(keep);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        buttons->button(QDialogButtonBox::Ok)->setText(tr("Add Chapters"));
        auto fill = [&] {
            buttons->button(QDialogButtonBox::Ok)->setEnabled(!chapters.empty());
            table->setRowCount(int(chapters.size()));
            for (int r = 0; r < int(chapters.size()); ++r) {
                auto* when = new QTableWidgetItem(QString::fromStdString(formatTimecode(chapters[size_t(r)].start, s->fps)));
                when->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
                table->setItem(r, 0, when);
                table->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(chapters[size_t(r)].title)));
            }
            table->resizeColumnToContents(0);
        };
        fill();
        connect(shortest, &QSpinBox::valueChanged, &dlg, [&](int v) {
            if (auto again = find(v); !again.empty()) {
                chapters = std::move(again);
                fill();
                note->clear();  // (the chapters are the wording's again, not the language model's)
            }
        });
        connect(askModel, &QPushButton::clicked, &dlg, [&] {
            if (!ensureModelPack(&dlg, languageModel(), tr("Suggest Chapters"),
                                 tr("The chapters are found by Granite 4.0 Micro (IBM, Apache-2.0 licence), which runs on this computer.")))
                return;
            ChapterOptions o;
            o.minSeconds = shortest->value();
            const Project project = state_->project();
            const Sequence seq = *s;
            using Out = std::pair<std::vector<SuggestedChapter>, std::string>;
            const Out r = withProgress<Out>(&dlg, tr("Reading the talk…"), [&](const auto& progress) {
                Out out;
                std::atomic<bool> stop{false};
                if (auto lm = LanguageModel::load({}, &out.second))
                    out.first = writeChapters(project, seq, o, *lm, &out.second, [&](double f) { stop = !progress(f, QString()); }, &stop);
                return out;
            });
            if (r.first.empty()) {
                note->setText(r.second == "Cancelled" ? QString() : QString::fromStdString(r.second));
                return;
            }
            chapters = r.first;
            fill();
            note->setText(tr("Chapters from the language model: check the titles"));
        });
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        lay->addWidget(buttons);
        if (dlg.exec() != QDialog::Accepted) return 0;
        for (int r = 0; r < table->rowCount() && r < int(chapters.size()); ++r)
            if (const QString t = table->item(r, 1)->text().trimmed(); !t.isEmpty()) chapters[size_t(r)].title = t.toStdString();
        replace = !keep->isChecked();
    }
    if (!state_->edit(tr("Suggest Chapters"), [&](Project&, Sequence& sq) { return edit::addSuggestedChapters(sq, chapters, replace).ok; }))
        return 0;
    state_->message(tr("%n chapter marker(s) added; Copy Chapters for YouTube lists them", "", int(chapters.size())), 6000);
    return int(chapters.size());
}

int MainWindow::breathControl(double amountDb) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    std::vector<Id> clips;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio) clips.push_back(id);
    if (clips.empty()) {
        statusBar()->showMessage(tr("Select the dialogue clips whose breaths to turn down"), 5000);
        return 0;
    }
    // A volume line driven by an expression, or whose keys repeat, is left (keys added there would change the rest).
    const size_t asked = clips.size();
    std::erase_if(clips, [&](Id id) { return !volumeTakesBreathKeys(*edit::clipById(*s, id)); });
    if (clips.empty()) {
        statusBar()->showMessage(tr("Breath Control leaves a clip whose volume has an expression or repeating keys"), 6000);
        return 0;
    }
    // Found off the interface thread (each file's sound is read once), then keyed in one undo step; Cancel keys none.
    const Project project = state_->project();
    const Sequence seq = *s;
    struct Out {
        std::vector<std::pair<Id, TimeSpans>> found;
        std::string error;
        bool cancelled = false;
    };
    const Out r = withProgress<Out>(this, tr("Finding breaths…"), [&](const auto& progress) {
        Out out;
        std::atomic<bool> stop{false};
        std::map<std::string, AudioBufferPtr> decoded;
        for (size_t i = 0; i < clips.size() && !stop; ++i) {
            const Clip* c = edit::clipById(seq, clips[i]);
            if (!c) continue;
            std::string err;
            TimeSpans b = breathsInClip(project, seq, *c, &err, &stop, &decoded);
            if (!err.empty()) out.error = err;
            out.found.push_back({clips[i], std::move(b)});
            stop = !progress(double(i + 1) / double(clips.size()), QString());
        }
        out.cancelled = stop;
        return out;
    });
    if (r.cancelled) return 0;
    int keyed = 0;
    state_->edit(tr("Breath Control"), [&](Project&, Sequence& sq) {
        for (const auto& [id, breaths] : r.found)
            if (Clip* c = edit::clipById(sq, id)) keyed += lowerBreaths(*c, sq, breaths, amountDb);
        return keyed > 0;
    });
    statusBar()->showMessage(keyed ? tr("%n breath(s) turned down by %1 dB", "", keyed).arg(amountDb)
                                   : !r.error.empty()       ? QString::fromStdString(r.error)
                                   : clips.size() < asked   ? tr("No breaths found (clips whose volume has an expression or repeating keys are left)")
                                                            : tr("No breaths found"),
                             6000);
    return keyed;
}

QString MainWindow::copyYoutubeChapters() {
    const Sequence* s = state_->sequence();
    if (!s) return {};
    // Within In to Out when both are set, as the export would be.
    const bool range = s->inPoint >= 0 && s->outPoint >= 0;
    std::string warning;
    const QString text = QString::fromStdString(youtubeChapters(*s, range ? s->inPoint : 0, range ? s->outPoint + 1 : -1, &warning));
    if (!text.isEmpty()) QGuiApplication::clipboard()->setText(text);
    statusBar()->showMessage(warning.empty() ? tr("Copied %n chapter(s) for YouTube", nullptr, int(text.count(QLatin1Char('\n'))))
                                             : (text.isEmpty() ? QString() : tr("Copied chapters for YouTube. ")) + QString::fromStdString(warning),
                             8000);
    return text;
}

void MainWindow::jumpMarker(bool forward) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    FrameTime t = state_->playhead(), best = -1;
    for (const auto& m : s->markers) {
        if (forward && m.t > t && (best < 0 || m.t < best)) best = m.t;
        if (!forward && m.t < t && m.t > best) best = m.t;
    }
    if (best >= 0) program_->seek(best);
}

void MainWindow::markClip() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    FrameTime t = state_->playhead();
    const Clip* c = edit::clipAt(*s, {TrackKind::Video, state_->targetVideoTrack()}, t);
    if (!c) c = edit::clipAt(*s, {TrackKind::Audio, state_->targetAudioTrack()}, t);
    if (!c) return;
    state_->setInPoint(c->start);
    state_->setOutPoint(c->end() - 1);
}

void MainWindow::detectScenes(bool markOnly) {
    const Clip* c = state_->primaryClip();
    const Sequence* s = state_->sequence();
    if (markOnly && s && (!c || !edit::locate(*s, c->id) || edit::locate(*s, c->id)->track.kind != TrackKind::Video)) {
        // (the programme: the longest picture clip)
        c = nullptr;
        for (const Track& t : s->videoTracks)
            for (const Clip& k : t.clips)
                if (!k.isGenerator() && k.enabled && (!c || k.duration > c->duration)) c = &k;
    }
    const MediaItem* m = c ? state_->project().findMedia(c->mediaId) : nullptr;
    if (!m || m->kind != MediaKind::Video || !s) {
        state_->message(markOnly ? tr("There is no video clip to detect shot changes in") : tr("Select a video clip to detect scene cuts in"));
        return;
    }
    const Id clipId = c->id;
    const FramesOf frames(*m, analysisSource(*m));  // (a proxy reads quicker, and is there when the file is not)
    // A background job (DialogJobs.h): watched behind its progress dialog or left to run, its cuts are applied as one
    // undo step when it ends (DialogTasks.cpp), unless the clip has moved meanwhile.
    const QJsonObject input{{"sequence", QString::number(s->id)}, {"clips", QJsonArray{QString::number(clipId)}},
                            {"path", QString::fromStdString(frames.path)}, {"fps", frames.fps}, {"lead", frames.lead}, {"markOnly", markOnly}};
    const TaskOutcome r = dialogJobs_->run(state_, QStringLiteral("scene-detect"),
                                           tr("Detecting scene cuts in %1...").arg(QString::fromStdString(m->name)), input, this);
    if (r.how == TaskOutcome::Failed && !r.error.isEmpty()) state_->message(r.error, 6000);
    if (r.done() && r.applied.contains("message")) state_->message(r.applied.value("message").toString(), 5000);
}

void MainWindow::normalizeLoudness() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    std::vector<Id> audio;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio) audio.push_back(id);
    if (audio.empty()) {
        state_->message(tr("Select audio clips to normalize"));
        return;
    }
    const QStringList targets = {tr("-14 LUFS (streaming: YouTube, Spotify)"), tr("-16 LUFS (podcasts, Apple)"),
                                 tr("-23 LUFS (broadcast, EBU R128)"), tr("-24 LUFS (broadcast, ATSC A/85)")};
    const double values[] = {-14, -16, -23, -24};
    bool ok = false;
    QString choice = QInputDialog::getItem(this, tr("Normalize Loudness"), tr("Target loudness:"), targets, 0, false, &ok);
    if (!ok) return;
    double target = values[std::max<qsizetype>(0, targets.indexOf(choice))];
    QApplication::setOverrideCursor(Qt::WaitCursor);
    std::vector<std::pair<Id, double>> gains;  // clip -> dB change
    for (Id id : audio) {
        const Clip* c = edit::clipById(*s, id);
        const MediaItem* m = c ? state_->project().findMedia(c->mediaId) : nullptr;
        if (!m || !m->hasAudio || m->path.empty()) continue;
        AudioBufferPtr buf = MediaPool::instance().audio(audioKey(m->path, c->channels), s->sampleRate);
        if (!buf) continue;
        double perFrame = double(s->sampleRate) / s->fpsValue();
        int64_t first = int64_t(std::llround(c->sourceIn * perFrame));
        int64_t count = int64_t(std::llround(c->sourceExtent() * perFrame));
        LoudnessResult r = measureLoudness(*buf, first, count);
        if (r.valid) gains.push_back({id, target - r.integrated});
    }
    QApplication::restoreOverrideCursor();
    if (gains.empty()) {
        state_->message(tr("Nothing to normalize: the selected clips are silent"));
        return;
    }
    state_->edit(tr("Normalize Loudness"), [gains](Project&, Sequence& sq) {
        for (const auto& [id, delta] : gains) {
            Clip* c = edit::clipById(sq, id);
            if (!c) continue;
            Param& g = c->audio.params["gain_db"];
            g.value = std::clamp(g.value + delta, -60.0, 24.0);
            for (auto& k : g.keys) k.v = std::clamp(k.v + delta, -60.0, 24.0);
        }
        return true;
    });
    state_->message(tr("Normalized %n clip(s) to %1 LUFS", "", int(gains.size())).arg(target), 5000);
}

void MainWindow::autoColor() {
    const Sequence* s = state_->sequence();
    const Clip* c = state_->primaryClip();
    const MediaItem* m = c ? state_->project().findMedia(c->mediaId) : nullptr;
    if (!s || !m || (m->kind != MediaKind::Video && m->kind != MediaKind::Image)) {
        state_->message(tr("Select a video clip to colour-balance"));
        return;
    }
    // Analyse the clip's own frame under the playhead (or its first frame).
    FrameTime t = c->contains(state_->playhead()) ? state_->playhead() : c->start;
    double sec = m->kind == MediaKind::Video ? std::max(0.0, c->sourceFrameAt(t) / s->fpsValue()) : 0.0;
    Image frame = renderMediaFrame(state_->project(), *m, sec, 320, 180);
    Id clipId = c->id;
    state_->edit(tr("Auto Colour"), [clipId, &frame](Project& p, Sequence& sq) {
        Clip* cc = edit::clipById(sq, clipId);
        if (!cc) return false;
        Effect e = autoColorCorrection(frame, p.newId());
        // Replace an earlier auto correction instead of stacking another.
        for (auto& existing : cc->effects)
            if (existing.type == "color_correct" && existing.strings.count("auto")) {
                e.id = existing.id;
                e.strings["auto"] = "1";
                existing = e;
                return true;
            }
        e.strings["auto"] = "1";
        cc->effects.insert(cc->effects.begin(), e);
        return true;
    });
    inspectorDock_->raise();
}

void MainWindow::printerLight(int channel, int points) {
    static const char* names[3] = {"printer_r", "printer_g", "printer_b"};
    const QString label = tr("Printer Lights");
    for (int i = 0; i < 3; ++i)
        if ((channel < 0 || channel == i) && !tangent_->set(names[i], tangent_->value(names[i]) + points, label)) return;
    auto shown = [&](int i) {
        const int v = int(std::lround(tangent_->value(names[i])));
        return QStringLiteral("%1%2").arg(v > 0 ? "+" : "").arg(v);
    };
    state_->message(tr("Printer lights: R %1  G %2  B %3").arg(shown(0), shown(1), shown(2)), 3000);
}

void MainWindow::scriptCutDialog() {
    ScriptCutDialog dlg(state_, bin_ ? bin_->selectedMedia() : std::vector<Id>{}, this);
    if (dlg.exec() != QDialog::Accepted) return;
    const ScriptCutResult r = ScriptCutDialog::build(state_, dlg.script(), dlg.options(), dlg.sequenceName());
    if (!r.sequence) {
        state_->message(tr("None of the script's lines were found in the transcribed takes"), 6000);
        return;
    }
    state_->message(tr("Built %1: %2 line(s) placed, %3 alternate(s), %4 not found")
                        .arg(dlg.sequenceName())
                        .arg(r.placed)
                        .arg(r.alternates)
                        .arg(r.missing),
                    8000);
}

void MainWindow::setColourReference() {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to take a colour reference from"));
        return;
    }
    const FrameTime t = std::clamp<FrameTime>(state_->playhead(), 0, s->duration() - 1);
    colourRef_ = colourReferenceFrame(state_->project(), *s, t);
    {
        RenderOptions o;
        o.scale = std::min(1.0, 1280.0 / std::max(1, s->width));
        o.displaySpace = "rec709";
        const Image view = renderProgramFrame(state_->project(), *s, t, o);
        colourRefView_ = QImage(view.width, view.height, QImage::Format_RGBA8888);
        toRgba8(view, colourRefView_.bits(), size_t(colourRefView_.bytesPerLine()));
    }
    // Named after the top clip with a picture at the playhead.
    colourRefName_ = QString::fromStdString(s->name);
    const std::vector<bool> mattes = hiddenMatteTracks(*s, t);
    for (int i = int(s->videoTracks.size()) - 1; i >= 0; --i)
        if (const Clip* c = edit::clipAt(*s, TrackRef{TrackKind::Video, i}, t); c && !s->videoTracks[size_t(i)].muted && !mattes[size_t(i)]) {
            colourRefName_ = QString::fromStdString(c->name);
            break;
        }
    state_->message(tr("Colour reference: %1 at %2. Select clips and choose Match Colour to Reference.")
                        .arg(colourRefName_, QString::fromStdString(formatTimecode(t, s->fps))),
                    6000);
    if (compareRef_ && compareRef_->isChecked()) setCompareWithReference(true);
}

void MainWindow::setCompareWithReference(bool on) {
    if (on && colourRefView_.isNull()) {
        state_->message(tr("Park on the look to compare with and choose Clip › Set Colour Reference first"), 5000);
        on = false;
    }
    if (compareRef_) {
        QSignalBlocker b(compareRef_);
        compareRef_->setChecked(on);
    }
    if (!programPanel_) return;
    if (on && gallery_) gallery_->wipeEnded();
    if (on && masterBeside_) setMasterBeside(false);
    if (on && conformView().on()) setConformView({});
    if (on) programPanel_->viewer()->setCompare(colourRefView_, tr("Reference: %1").arg(colourRefName_));
    else programPanel_->viewer()->clearCompare();
}

const ConformView& MainWindow::conformView() const { return program_->conformView(); }

void MainWindow::setConformView(const ConformView& v) {
    const ConformView was = program_->conformView();
    if (was == v) return;
    if (v.on()) {
        // (one comparison at a time in the Program monitor)
        if (compareRef_ && compareRef_->isChecked()) setCompareWithReference(false);
        if (masterBeside_) setMasterBeside(false);
        if (gallery_) gallery_->wipeEnded();
        if (programDock_) programDock_->raise();
    }
    const bool wiped = was.on() && was.mode == ConformViewMode::Wipe;
    program_->setConformView(v);
    if (programPanel_ && wiped && !(v.on() && v.mode == ConformViewMode::Wipe)) programPanel_->viewer()->clearCompare();
}

bool MainWindow::setAgentLink(bool on) {
    // (not turned on or off against a facility's lock: it stays as the lock has it)
    if (on != prefs::toggle(QStringLiteral("agentLink/enabled")) && !mayChange(this, QStringLiteral("agentLink/enabled"))) {
        if (agentLinkAction_) agentLinkAction_->setChecked(liveLink_->running());
        return false;
    }
    QString err;
    const bool ok = on ? liveLink_->start(0, &err) : (liveLink_->stop(), true);
    if (!ok) statusBar()->showMessage(tr("The agent link could not start: %1").arg(err), 8000);
    const bool running = liveLink_->running();
    prefs::set(QStringLiteral("agentLink/enabled"), running);
    if (agentLinkAction_) agentLinkAction_->setChecked(running);
    if (ok && on) statusBar()->showMessage(tr("AI agents can now edit this project (montage-cli mcp --live, or %1)").arg(liveLink_->url()), 8000);
    return ok;
}

void MainWindow::agentLinkDialog() {
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("agentLinkWindow"));
    dlg.setWindowTitle(tr("Agent Link"));
    auto* lay = new QVBoxLayout(&dlg);
    auto* intro = new QLabel(tr("With the agent link on, Claude and other MCP clients use Montage's tools on the project open here. "
                                "Each change they make is one undo step named \"Assistant: …\", and they can read and move the playhead "
                                "and selection. Only programs on this computer that have the key can connect."),
                             &dlg);
    intro->setWordWrap(true);
    lay->addWidget(intro);
    auto* enabled = new QCheckBox(tr("Let AI agents edit the project open in Montage"), &dlg);
    enabled->setObjectName(QStringLiteral("agentLinkEnabled"));
    enabled->setChecked(liveLink_->running());
    lay->addWidget(enabled);
    auto* form = new QFormLayout;
    QString cli = QCoreApplication::applicationDirPath() + QStringLiteral("/montage-cli");
#ifdef Q_OS_WIN
    cli += QStringLiteral(".exe");
#endif
    auto* stdioCmd = new QLineEdit(&dlg);
    stdioCmd->setObjectName(QStringLiteral("agentLinkStdio"));
    stdioCmd->setReadOnly(true);
    auto* httpCmd = new QLineEdit(&dlg);
    httpCmd->setObjectName(QStringLiteral("agentLinkHttp"));
    httpCmd->setReadOnly(true);
    form->addRow(tr("Claude Code / Desktop:"), stdioCmd);
    form->addRow(tr("HTTP clients:"), httpCmd);
    lay->addLayout(form);
    auto refresh = [&] {
        stdioCmd->setText(QStringLiteral("claude mcp add montage-live -- \"%1\" mcp --live").arg(QDir::toNativeSeparators(cli)));
        httpCmd->setText(liveLink_->running() ? QStringLiteral("claude mcp add --transport http montage-live %1 --header \"Authorization: Bearer %2\"")
                                                    .arg(liveLink_->url(), liveLink_->token())
                                              : tr("(off)"));
    };
    refresh();
    connect(enabled, &QCheckBox::toggled, &dlg, [&](bool on) {
        setAgentLink(on);
        enabled->setChecked(liveLink_->running());
        refresh();
    });
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    QPushButton* copy = buttons->addButton(tr("Copy Command"), QDialogButtonBox::ActionRole);
    connect(copy, &QPushButton::clicked, &dlg, [&] { QGuiApplication::clipboard()->setText(stdioCmd->text()); });
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);
    dlg.resize(640, dlg.sizeHint().height());
    dlg.exec();
}

int MainWindow::keyOutScreen() {
    if (!state_->sequence()) return 0;
    std::vector<Id> clips(state_->selectedClips().begin(), state_->selectedClips().end());
    if (clips.empty())
        if (const Clip* c = clipForCommand()) clips.push_back(c->id);
    const FrameTime at = state_->playhead();
    int n = 0;
    std::string err;
    state_->edit(tr("Key Out Screen"), [&](Project& p, Sequence& sq) {
        for (Id id : clips)
            if (const auto loc = edit::locate(sq, id); loc && loc->track.kind == TrackKind::Video && keyScreen(p, sq, id, at, &err)) ++n;
        return n > 0;
    });
    state_->message(n ? tr("Keyed %n clip(s): fine-tune the Keyer in the Inspector (View: Matte or Status shows the matte)", "", n)
                      : (err.empty() ? tr("Select a green or blue screen clip") : QString::fromStdString(err)),
                    6000);
    return n;
}

int MainWindow::matchColour() {
    if (!state_->sequence()) return 0;
    if (colourRef_.empty()) {
        state_->message(tr("Park on the look to match and choose Clip › Set Colour Reference first"), 5000);
        return 0;
    }
    const std::vector<Id> clips(state_->selectedClips().begin(), state_->selectedClips().end());
    const Image ref = colourRef_;
    const FrameTime at = state_->playhead();
    int n = 0;
    state_->edit(tr("Match Colour"), [&](Project& p, Sequence& sq) {
        n = matchClipColour(p, sq, clips, ref, at);
        return n > 0;
    });
    if (n == 0) {
        state_->message(tr("Select the video clips to match"));
        return 0;
    }
    state_->message(tr("Matched %n clip(s) to %1", "", n).arg(colourRefName_), 5000);
    inspectorDock_->raise();
    return n;
}

namespace {
// The selected picture clip, else the top one at the playhead; 0 when there is none.
Id lensClip(EditorState* state) {
    const Sequence* s = state->sequence();
    if (!s) return 0;
    const FrameTime at = state->playhead();
    for (Id id : state->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Video && edit::clipById(*s, id)->mediaId) return id;
    for (auto t = s->videoTracks.rbegin(); t != s->videoTracks.rend(); ++t)
        for (const Clip& c : t->clips)
            if (c.mediaId && c.contains(at)) return c.id;
    return 0;
}
}  // namespace

bool MainWindow::correctLens() {
    const Id clip = lensClip(state_);
    if (!clip) {
        state_->message(tr("Select the video clip to correct (or park on it)"));
        return false;
    }
    return montage::correctLens(this, state_, clip);
}

bool MainWindow::calibrateLens() {
    const Id clip = lensClip(state_);
    if (!clip) {
        state_->message(tr("Select the video clip to calibrate from (or park on it)"));
        return false;
    }
    return montage::calibrateLens(this, state_, clip);
}

int MainWindow::matchColourChart() {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    // The selected picture clip, else the top one at the playhead.
    const FrameTime at = state_->playhead();
    const Clip* clip = nullptr;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Video) {
            clip = edit::clipById(*s, id);
            break;
        }
    for (auto t = s->videoTracks.rbegin(); !clip && t != s->videoTracks.rend(); ++t)
        for (const Clip& c : t->clips)
            if (c.mediaId && c.contains(at)) {
                clip = &c;
                break;
            }
    const Image frame = clip ? chartFrame(state_->project(), *s, *clip, at) : Image{};
    if (frame.empty()) {
        state_->message(tr("Select the clip showing the colour chart (or park on it)"));
        return 0;
    }
    const Id clipId = clip->id;
    // (Measured in the sequence's working space, as the effect receives the picture; shown and searched as Rec.709.)
    ChartMatchDialog dlg(frame, chartView(frame, *s), sequenceColorSpace(*s), QString::fromStdString(clip->name), this);
    if (chartDialogHook_) chartDialogHook_(&dlg);
    if (dlg.exec() != QDialog::Accepted) return 0;
    ChartFit fit = dlg.fit();
    CrosstalkFit cross;
    if (dlg.asCrosstalk() && dlg.ready()) {
        bool complete = false;
        cross = fitCrosstalk(sampleChart(frame, dlg.quad(), sequenceColorSpace(*s), &complete));
        fit.ok = cross.ok && complete, fit.deltaEBefore = cross.deltaEBefore, fit.deltaEAfter = cross.deltaEAfter;
    }
    if (!fit.ok || !dlg.ready()) {
        state_->message(tr("The chart could not be matched: put its outline on the patches"), 5000);
        return 0;
    }
    int n = 0;
    const bool all = dlg.sameMedia();
    state_->edit(tr("Match Colour Chart"), [&](Project& p, Sequence& sq) {
        const std::vector<Id> clips = all ? clipsOfSameMedia(sq, clipId) : std::vector<Id>{clipId};
        n = dlg.asCrosstalk() ? applyCrosstalkToClips(p, sq, clips, cross) : applyChartMatchToClips(p, sq, clips, fit);
        return n > 0;
    });
    if (n)
        state_->message(tr("Chart matched on %n clip(s): delta E %1 as shot, %2 now", "", n).arg(fit.deltaEBefore, 0, 'f', 1).arg(fit.deltaEAfter, 0, 'f', 1), 6000);
    return n;
}

namespace {

// The window's job store for its dialogs (DialogJobs.h), found from any widget under it.
DialogJobs* dialogJobsOf(QWidget* w) {
    for (; w; w = w->parentWidget())
        if (auto* win = qobject_cast<MainWindow*>(w)) return win->dialogJobs();
    return nullptr;
}

// Runs `work` off the UI thread behind a progress dialog with Cancel; false if
// it fails (the error shown in the status bar) or is cancelled. The job is kept in the job store while it runs and
// after (`job`: one already begun there, as the Project Manager's is; else it is begun here), so montage_job lists
// it and can ask it to stop.
bool runWithProgress(QWidget* parent, EditorState* state, const QString& title,
                     const std::function<bool(const std::function<void(double)>&, const std::atomic<bool>*, std::string*)>& work,
                     const QString& job = {}) {
    QProgressDialog progress(title, QObject::tr("Cancel"), 0, 1000, parent);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(400);
    auto done = std::make_shared<std::atomic<double>>(0.0);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    QObject::connect(&progress, &QProgressDialog::canceled, parent, [cancel] { *cancel = true; });
    DialogJobs* const jobs = dialogJobsOf(parent);
    const QString id = !job.isEmpty() ? job : jobs ? jobs->begin(QStringLiteral("dialog"), title) : QString();
    QTimer tick;
    QObject::connect(&tick, &QTimer::timeout, &progress, [&progress, done, cancel, jobs, id] {
        progress.setValue(int(*done * 1000));
        if (!jobs) return;
        jobs->setProgress(id, *done);
        if (jobs->cancelAsked(id)) *cancel = true;
    });
    tick.start(100);
    using Out = std::pair<bool, std::string>;
    QFutureWatcher<Out> watcher;
    QEventLoop wait;
    QObject::connect(&watcher, &QFutureWatcher<Out>::finished, &wait, &QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run(longWork(), [work, done, cancel] {
        std::string err;
        const bool ok = work([done](double f) { *done = f; }, cancel.get(), &err);
        return Out{ok, err};
    }));
    if (!watcher.isFinished()) wait.exec();
    tick.stop();
    progress.disconnect(parent);
    progress.close();
    const Out r = watcher.result();
    if (jobs) jobs->end(id, r.first, *cancel, QString::fromStdString(r.second));
    if (!r.first && !*cancel && !r.second.empty()) state->message(QString::fromStdString(r.second), 6000);
    return r.first && !*cancel;
}

}  // namespace

bool MainWindow::exportPaperwork(const QString& list, const QString& path) {
    const Sequence* s = state_->sequence();
    PaperworkList which;
    if (!s || !paperworkListFromId(list.toStdString(), which)) return false;
    PaperworkOptions o;
    // The on-screen text where the model to read it is at hand.
    o.onScreenText = (which == PaperworkList::DialogueList || which == PaperworkList::AsBroadcast) && ocrAvailable() && ocrModel().installed();
    const Project p = state_->project();
    const Sequence seq = *s;
    const std::string file = path.toStdString();
    const bool ok = runWithProgress(this, state_, tr("Writing the %1…").arg(language::engine(paperworkListName(which))),
                                    [&](const auto&, const std::atomic<bool>* cancel, std::string* err) {
                                        o.cancel = cancel;
                                        return writePaperwork(p, seq, which, file, o, err);
                                    });
    if (ok) state_->message(tr("Wrote %1").arg(QDir::toNativeSeparators(path)), 5000);
    return ok;
}

void MainWindow::exportPaperworkDialog(const QString& list) {
    const Sequence* s = state_->sequence();
    PaperworkList which;
    if (!s || !paperworkListFromId(list.toStdString(), which) || !goOnWithNewer()) return;
    const bool text = which == PaperworkList::DialogueList || which == PaperworkList::AsBroadcast;
    QString filter;
    const QString name = QStringLiteral("%1 %2").arg(QString::fromStdString(s->name), language::engine(paperworkListName(which)));
    QString path = exportFileName(
        state_, this, tr("Export %1").arg(language::engine(paperworkListName(which))),
        QDir(appSettings().value(QStringLiteral("export/lastDirectory")).toString()).filePath(name),
        tr("Excel workbook (*.xlsx);;CSV (*.csv);;PDF (*.pdf)") + (text ? tr(";;Text (*.txt)") : QString()), &filter);
    if (path.isEmpty()) return;
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QLatin1String("xlsx") && suffix != QLatin1String("csv") && suffix != QLatin1String("pdf") && !(text && suffix == QLatin1String("txt")))
        path += filter.contains(QLatin1String("*.csv"))   ? QStringLiteral(".csv")
                : filter.contains(QLatin1String("*.pdf")) ? QStringLiteral(".pdf")
                : filter.contains(QLatin1String("*.txt")) ? QStringLiteral(".txt")
                                                          : QStringLiteral(".xlsx");
    appSettings().setValue(QStringLiteral("export/lastDirectory"), QFileInfo(path).absolutePath());
    exportPaperwork(list, path);
}

int MainWindow::arrangeLayout(edit::Layout layout, double gap) {
    // The selected video clips; with fewer than two, every video clip under the playhead.
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    std::vector<Id> ids;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Video) ids.push_back(id);
    if (ids.size() < 2) {
        ids.clear();
        for (int i = 0; i < int(s->videoTracks.size()); ++i)
            if (const Clip* c = edit::clipAt(*s, {TrackKind::Video, i}, state_->playhead()); c && !s->videoTracks[size_t(i)].muted)
                ids.push_back(c->id);
    }
    if (ids.empty()) {
        state_->message(tr("Select the video clips to arrange, or put the playhead over them"));
        return 0;
    }
    edit::LayoutOptions o;
    o.gap = gap;
    const bool ok = state_->apply(tr("Layout"), [&](Project& p, Sequence& sq) { return edit::arrangeLayout(p, sq, ids, layout, o); });
    if (ok) state_->setSelection(ids);
    return ok ? int(ids.size()) : 0;
}

int MainWindow::setSelectedRole(const QString& role) {
    const std::vector<Id> sel = state_->selectedClips();
    if (sel.empty()) {
        state_->message(tr("Select the clips to give a role"));
        return 0;
    }
    int changed = 0;
    state_->edit(role.isEmpty() ? tr("Clear Audio Role") : tr("Audio Role: %1").arg(role), [&](Project&, Sequence& s) {
        changed = edit::setClipRole(s, sel, role.toStdString());
        return changed > 0;
    });
    if (changed) state_->message(role.isEmpty() ? tr("Cleared the role of %n audio clip(s)", nullptr, changed)
                                                : tr("%1 on %n audio clip(s)", nullptr, changed).arg(role));
    else state_->message(tr("No audio clips selected to change"));
    return changed;
}

int MainWindow::detectRoles() {
    // Listens to the audio (Auto Mix's classifier): the selected clips get what they are heard as; with nothing
    // selected, every audio clip without a role does.
    const Sequence* seq = state_->sequence();
    if (!seq) return 0;
    const std::vector<Id> sel = state_->selectedClips().empty() ? std::vector<Id>{} : edit::expandLinks(*seq, state_->selectedClips());
    const Project snap = state_->project();
    const Sequence s = *seq;
    std::vector<ClipMix> plan;
    const bool ok = runWithProgress(this, state_, tr("Listening to the audio…"), [&](const auto& progress, const std::atomic<bool>* cancel, std::string* err) {
        plan = planMix(snap, s, MixOptions{}, progress, cancel, err);
        if (plan.empty() && err->empty()) *err = "There is no audio to listen to";
        return !plan.empty();
    });
    if (!ok) return 0;
    int changed = 0;
    state_->edit(tr("Detect Roles"), [&](Project&, Sequence& sq) {
        for (const ClipMix& m : plan) {
            if (m.guess.role == AudioRole::Silence) continue;
            Clip* c = edit::clipById(sq, m.clip);
            if (!c) continue;
            const bool chosen = sel.empty() ? c->role.empty() : std::find(sel.begin(), sel.end(), c->id) != sel.end();
            const std::string role = audioRoleName(m.guess.role);
            if (!chosen || c->role == role) continue;
            c->role = role;
            ++changed;
        }
        return changed > 0;
    });
    state_->message(changed ? tr("Gave %n clip(s) a role", nullptr, changed) : tr("No clips needed a role"), 6000);
    return changed;
}

bool MainWindow::rippleTrimToPlayhead(bool previous) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    const FrameTime t = state_->playhead();
    const FrameTime edit = previous ? edit::previousClipEdge(*s, t) : edit::nextClipEdge(*s, t);
    const bool ok = state_->apply(previous ? tr("Ripple Trim Previous Edit") : tr("Ripple Trim Next Edit"),
                                  [t, previous](Project& p, Sequence& sq) { return edit::rippleTrimToPlayhead(p, sq, t, previous); });
    // The playhead stays on the join (it moves back to where the cut now is).
    if (ok && previous) state_->setPlayhead(edit);
    return ok;
}

unsigned MainWindow::askAttributes(const QString& title, bool removing) {
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("attributesDialog"));
    dlg.setWindowTitle(title);
    auto* lay = new QVBoxLayout(&dlg);
    const std::pair<const char*, QString> items[] = {{"attrMotion", tr("Motion (position, scale, rotation, crop)")},
                                                     {"attrOpacity", tr("Opacity and blend mode")},
                                                     {"attrTimeRemap", tr("Time Remapping")},
                                                     {"attrVolume", tr("Volume and pan")},
                                                     {"attrEffects", removing ? tr("Effects") : tr("Effects (added after the clip's own)")},
                                                     {"attrGrade", removing ? tr("Colour nodes") : tr("Colour nodes (replacing the clip's)")},
                                                     {"attrTrims", removing ? tr("Trim passes") : tr("Trim passes (replacing the clip's)")}};
    std::vector<QCheckBox*> boxes;
    QSettings settings = appSettings();
    for (const auto& [name, label] : items) {
        auto* b = new QCheckBox(label, &dlg);
        b->setObjectName(QString::fromLatin1(name));
        b->setChecked(settings.value(QStringLiteral("attributes/") + QString::fromLatin1(name), true).toBool());
        lay->addWidget(b);
        boxes.push_back(b);
    }
    auto* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(box, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(box);
    if (dlg.exec() != QDialog::Accepted) return 0;
    unsigned what = 0;
    for (size_t i = 0; i < boxes.size(); ++i) {
        settings.setValue(QStringLiteral("attributes/") + boxes[i]->objectName(), boxes[i]->isChecked());
        if (boxes[i]->isChecked()) what |= 1u << i;
    }
    return what;
}

bool MainWindow::pasteAttributes(unsigned what) {
    if (!state_->sequence() || !what) return false;
    if (clipboard_.empty()) {
        state_->message(tr("Copy a clip first, then select clips and paste its attributes"));
        return false;
    }
    std::vector<Id> to(state_->selectedClips().begin(), state_->selectedClips().end());
    if (to.empty()) {
        state_->message(tr("Select the clips to paste onto"));
        return false;
    }
    // The first copied picture clip gives the picture attributes, the first sound clip the volume.
    const edit::ClipboardItem* video = nullptr;
    const edit::ClipboardItem* audio = nullptr;
    for (const auto& item : clipboard_) {
        if (!video && item.track.kind == TrackKind::Video) video = &item;
        if (!audio && item.track.kind == TrackKind::Audio) audio = &item;
    }
    return state_->apply(tr("Paste Attributes"), [&](Project& p, Sequence& s) {
        edit::Result r = edit::Result::fail("Nothing to paste onto");
        if (video) {
            edit::Result rv = edit::pasteAttributes(p, s, video->clip, TrackKind::Video, to, what & ~unsigned(edit::AttrVolume), video->sharedNodes);
            if (rv.ok) r = rv;
        }
        if (audio) {
            const unsigned audioWhat = what & unsigned(edit::AttrVolume | edit::AttrEffects | edit::AttrTimeRemap);
            edit::Result ra = edit::pasteAttributes(p, s, audio->clip, TrackKind::Audio, to, video ? audioWhat & ~unsigned(edit::AttrTimeRemap) : audioWhat);
            if (ra.ok) r = ra;
        }
        return r;
    });
}

bool MainWindow::removeAttributes(unsigned what) {
    if (!state_->sequence() || !what) return false;
    std::vector<Id> ids(state_->selectedClips().begin(), state_->selectedClips().end());
    if (ids.empty()) {
        state_->message(tr("Select the clips to change"));
        return false;
    }
    return state_->apply(tr("Remove Attributes"), [&](Project& p, Sequence& s) { return edit::removeAttributes(p, s, ids, what); });
}

bool MainWindow::exportClipLut(const QString& path, int size) {
    const Clip* c = clipForCommand();
    if (!c) return false;
    const FrameTime t = std::clamp<FrameTime>(state_->playhead() - c->start, 0, std::max<FrameTime>(0, c->duration - 1));
    std::vector<std::string> skipped;
    const WorkingSpaceScope working(state_->sequence() ? &sequenceColorSpace(*state_->sequence()) : nullptr);
    const Lut3D lut = bakeClipLut(*state_->sequence(), *c, t, size, &skipped);
    std::string err;
    if (!writeCubeLut(lut, path.toStdString(), c->name, &err)) {
        statusBar()->showMessage(QString::fromStdString(err), 6000);
        return false;
    }
    QStringList left;
    for (const std::string& n : skipped) left << QString::fromStdString(n);
    statusBar()->showMessage(left.isEmpty() ? tr("Exported the grade of \"%1\" as %2").arg(QString::fromStdString(c->name), QFileInfo(path).fileName())
                                            : tr("Exported the grade as %1, without %2 (a LUT holds only colour changes)")
                                                  .arg(QFileInfo(path).fileName(), left.join(QStringLiteral(", "))),
                             8000);
    return true;
}

bool MainWindow::rebuildLutAsGrade(const QString& residualPath, Id lutEffect) {
    const Clip* c = clipForCommand();
    const Sequence* seq = state_->sequence();
    if (!c || !seq) return false;
    const Id clip = c->id;
    std::function<void(float[3])> lut;
    const ColorSpace* space = nullptr;
    std::string err;
    Id resolved = 0;
    if (!edit::lutGradeSource(*seq, clip, lutEffect, lut, space, &err, &resolved)) {
        state_->message(QString::fromStdString(err), 6000);
        return false;
    }
    const ColorSpace* working = &sequenceColorSpace(*seq);
    const Clip* before = edit::clipById(*seq, clip);
    const auto at = std::find_if(before->effects.begin(), before->effects.end(), [&](const Effect& e) { return e.id == resolved; });
    const std::string lutPath = at != before->effects.end() ? at->s("path") : std::string();
    LutGrade fit;
    if (!runWithProgress(this, state_, tr("Rebuilding the LUT as a grade…"), [&](const auto& progress, const std::atomic<bool>* cancel, std::string* error) {
            const WorkingSpaceScope scope(working);
            return fitLutGrade(lut, *space, fit, error, progress, cancel);
        }))
        return false;
    if (!state_->apply(tr("Rebuild LUT as Grade"), [&](Project& p, Sequence& s) {
            // (the clip may have been changed while the fit ran)
            const Clip* now = edit::clipById(s, clip);
            const bool same = now && std::any_of(now->effects.begin(), now->effects.end(), [&](const Effect& e) {
                return e.id == resolved && e.s("path") == lutPath;
            });
            if (!same) return edit::Result::fail("The clip's LUT changed while it was being rebuilt");
            return edit::applyLutGrade(p, s, clip, resolved, residualPath.toStdString(), fit);
        }))
        return false;
    const Clip* after = edit::clipById(*state_->sequence(), clip);
    const bool residual = after && std::any_of(after->effects.begin(), after->effects.end(), [&](const Effect& e) {
        return e.type == "lut" && e.s("path") == residualPath.toStdString();
    });
    QString msg = tr("Rebuilt the LUT as a grade: delta E %1 (largest %2)").arg(fit.meanDeltaE, 0, 'f', 2).arg(fit.maxDeltaE, 0, 'f', 2);
    if (residual) msg += tr(", %1 with the residual LUT").arg(fit.residualMeanDeltaE, 0, 'f', 2);
    if (fit.clips) msg += tr("; the LUT clips (%1)").arg(QString::fromStdString(fit.clipNote));
    state_->message(msg, 10000);
    return true;
}

bool MainWindow::measureCommandClipGrain(GrainProfile& profile, std::string& clipName) {
    const Clip* c = clipForCommand();
    const Sequence* seq = state_->sequence();
    if (!c || !seq || c->isGenerator()) {
        state_->message(tr("Select a clip of footage under the playhead to measure its grain"), 5000);
        return false;
    }
    const Project project = state_->project();
    const Sequence copy = *seq;
    const Clip clip = *c;
    clipName = clip.name;
    return runWithProgress(this, state_, tr("Measuring the grain of %1…").arg(QString::fromStdString(clip.name)),
                           [&](const auto& progress, const std::atomic<bool>* cancel, std::string* error) {
                               const WorkingSpaceScope scope(&sequenceColorSpace(copy));
                               return measureClipGrain(project, copy, clip, {}, profile, error, progress, cancel);
                           });
}

bool MainWindow::saveGrainProfile(QString name, int where) {
    if (!clipForCommand() || clipForCommand()->isGenerator()) {
        state_->message(tr("Select a clip of footage under the playhead to measure its grain"), 5000);
        return false;
    }
    if (name.isEmpty() || where < 0) {
        // Asked for: the name, and where it is kept.
        QDialog dlg(this);
        dlg.setWindowTitle(tr("Save Grain Profile"));
        dlg.setObjectName(QStringLiteral("saveGrainProfileDialog"));
        auto* form = new QFormLayout(&dlg);
        auto* nameEdit = new QLineEdit(tr("Grain of %1").arg(QString::fromStdString(clipForCommand()->name)), &dlg);
        nameEdit->setObjectName(QStringLiteral("grainProfileName"));
        auto* whereBox = new QComboBox(&dlg);
        whereBox->setObjectName(QStringLiteral("grainProfileWhere"));
        whereBox->addItem(tr("This project"), 0);
        whereBox->addItem(tr("This project and my library"), 1);
        whereBox->setCurrentIndex(1);
        form->addRow(tr("Name:"), nameEdit);
        form->addRow(tr("Keep in:"), whereBox);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        form->addRow(buttons);
        if (dlg.exec() != QDialog::Accepted) return false;
        name = nameEdit->text().trimmed();
        where = whereBox->currentData().toInt();
    }
    const std::string key = name.toStdString();
    if (std::string why; !checkGrainProfileName(key, &why)) {
        state_->message(QString::fromStdString(why), 5000);
        return false;
    }
    GrainProfile profile;
    std::string clipName;
    if (!measureCommandClipGrain(profile, clipName)) return false;
    // Kept as montage_grain's save_as keeps it: in the library too when asked, and in the project (one undo step).
    if (where == 1)
        if (std::string why; !saveUserGrainProfile(key, profile, &why)) {
            state_->message(tr("Could not save the profile: %1").arg(QString::fromStdString(why)));
            return false;
        }
    const std::string text = grainProfileText(profile);
    if (!state_->apply(tr("Save Grain Profile"), [&](Project& p, Sequence&) {
            p.grainProfiles[key] = text;
            return edit::Result{};
        }))
        return false;
    state_->message(where == 1 ? tr("Saved the grain of %1 as the profile %2, in this project and your library")
                                     .arg(QString::fromStdString(clipName), name)
                               : tr("Saved the grain of %1 as the profile %2 in this project").arg(QString::fromStdString(clipName), name),
                    10000);
    return true;
}

bool MainWindow::showGrainAsDecoded(bool on, const std::string& filmGrain) {
    QAction* action = findChild<QAction*>(QStringLiteral("grainAsDecoded"));
    auto checked = [&](bool v) {
        if (!action) return;
        const QSignalBlocker quiet(action);
        action->setChecked(v);
    };
    if (!on) {
        program_->setGrainAsDecoded(nullptr);
        checked(false);
        return true;
    }
    const Sequence* seq = state_->sequence();
    if (!seq || seq->duration() <= 0) {
        checked(false);
        state_->message(tr("Grain as Decoded needs a sequence with something in it"), 5000);
        return false;
    }
    const Project project = state_->project();
    const Sequence copy = *seq;
    auto grain = std::make_shared<GrainAsDecoded>();
    if (!runWithProgress(this, state_, tr("Measuring each shot's grain…"), [&](const auto& progress, const std::atomic<bool>* cancel, std::string* error) {
            const WorkingSpaceScope scope(&sequenceColorSpace(copy));
            return grain->prepare(project, copy, filmGrain, cancel, error, progress);
        })) {
        checked(false);
        return false;
    }
    const auto withGrain = std::count_if(grain->shots().begin(), grain->shots().end(), [](const Av1GrainShot& sh) { return sh.grain.apply; });
    program_->setGrainAsDecoded(grain);
    checked(true);
    state_->message(tr("Grain as Decoded: %1 of %2 shots carry grain as parameters").arg(withGrain).arg(grain->shots().size()), 8000);
    return true;
}

QString MainWindow::measureGrainAsPreset() {
    GrainProfile profile;
    std::string clipName;
    if (!measureCommandClipGrain(profile, clipName)) return {};
    EffectPreset preset;
    preset.name = tr("Grain of %1").arg(QString::fromStdString(clipName)).toStdString();
    preset.video = true;
    Effect e = makeEffect("grain_match", 0);
    e.strings["profile"] = grainProfileText(profile);
    setEffectGrainModel(e, fitGrainModel(profile));  // (the model fitted too, for Grain: Model)
    preset.effects.push_back(e);
    QString error;
    const QString file = presets::save(preset, &error);
    if (file.isEmpty()) {
        state_->message(tr("Could not save the preset: %1").arg(error));
        return {};
    }
    effects_->reload();
    state_->message(tr("Measured the grain of %1 (about %2 px, colours alike by %3): saved as the preset %4 in the Effects panel's Presets")
                        .arg(QString::fromStdString(clipName), QString::number(grainSize(profile), 'f', 1),
                             QString::number((profile.correlation[0] + profile.correlation[1] + profile.correlation[2]) / 3, 'f', 2),
                             QString::fromStdString(preset.name)),
                    10000);
    return file;
}

void MainWindow::syncSequenceTabs() {
    if (!sequenceTabs_) return;
    const Project& p = state_->project();
    std::erase_if(openSequences_, [&](Id id) { return !p.findSequence(id); });
    if (p.activeSequence && std::find(openSequences_.begin(), openSequences_.end(), p.activeSequence) == openSequences_.end())
        openSequences_.push_back(p.activeSequence);
    const QSignalBlocker block(sequenceTabs_);
    while (sequenceTabs_->count() > int(openSequences_.size())) sequenceTabs_->removeTab(sequenceTabs_->count() - 1);
    while (sequenceTabs_->count() < int(openSequences_.size())) sequenceTabs_->addTab(QString());
    for (int i = 0; i < int(openSequences_.size()); ++i) {
        const Sequence* s = p.findSequence(openSequences_[size_t(i)]);
        sequenceTabs_->setTabText(i, s ? QString::fromStdString(s->name) : QString());
        if (openSequences_[size_t(i)] == p.activeSequence) sequenceTabs_->setCurrentIndex(i);
    }
    sequenceTabs_->setTabsClosable(openSequences_.size() > 1);
}

bool MainWindow::runProjectManager(const ConsolidateOptions& o) {
    if (o.folder.empty()) {
        statusBar()->showMessage(tr("Choose a folder to copy the project to"), 5000);
        return false;
    }
    const Project project = state_->project();
    ConsolidateResult res;
    // Kept in the job store with the project as it is now: cut short by a crash, it is taken up again when Montage
    // next starts (DialogJobs.h).
    const QString title = o.trim ? tr("Consolidating the project…") : tr("Collecting the project's media…");
    const QString job = dialogJobs_->beginConsolidate(project, o, title);
    const ConsolidateOptions run = dialogJobs_->tracked(job, o);
    const bool ok = runWithProgress(this, state_, title,
                                    [&](const std::function<void(double)>& progress, const std::atomic<bool>* cancel, std::string* error) {
                                        return consolidateProject(project, run, &res, progress, cancel, error);
                                    }, job);
    if (!ok) return false;
    QString text = tr("Copied the project to %1: %n file(s) copied", nullptr, res.copied).arg(QString::fromStdString(res.projectPath));
    if (res.trimmed) text += tr(", %n consolidated", nullptr, res.trimmed);
    if (res.framesCopied) text += tr(" (%n frame(s) copied without coding again)", nullptr, res.framesCopied);
    if (res.baked) text += tr(", %n clip(s) baked", nullptr, res.baked);
    if (!res.leftOut.empty()) text += tr(", %n clip(s) nothing shows left out", nullptr, int(res.leftOut.size()));
    if (!res.missing.empty()) text += tr(", %n missing", nullptr, int(res.missing.size()));
    if (!res.warnings.empty()) text += tr(", %n note(s)", nullptr, int(res.warnings.size()));
    statusBar()->showMessage(text, 10000);
    // The clips left out, each with why, and what was not kept as it was, where someone can read them through.
    if ((!res.leftOut.empty() || !res.warnings.empty()) && isVisible()) {
        QStringList lines;
        for (const std::string& l : res.leftOut) lines << QString::fromStdString(l);
        for (const std::string& w : res.warnings) lines << QString::fromStdString(w);
        const QString said = res.leftOut.empty() ? tr("%n thing(s) in the new project are not as they were.", nullptr, int(res.warnings.size()))
                                                 : tr("%n clip(s) nothing shows were left out of the new project.", nullptr, int(res.leftOut.size()));
        auto* box = new QMessageBox(QMessageBox::Information, tr("Project Manager"), said, QMessageBox::Ok, this);
        box->setDetailedText(lines.join(QLatin1Char('\n')));
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setObjectName(QStringLiteral("projectManagerLeftOut"));
        box->setModal(false);
        box->show();
    }
    return true;
}

namespace {
// The clip an audition command acts on: the selected one, else the video clip under the playhead.
const Clip* auditionClip(const EditorState* state, const Clip* underPlayhead) {
    const Sequence* s = state->sequence();
    if (!s) return nullptr;
    for (Id id : state->selectedClips())
        if (const Clip* c = edit::clipById(*s, id); c && !c->isGenerator()) return c;
    return underPlayhead;
}
}  // namespace

QString MainWindow::saveEffectsAsPreset(const QString& name) {
    const Sequence* s = state_->sequence();
    const Clip* c = state_->primaryClip();
    const auto loc = c && s ? edit::locate(*s, c->id) : std::nullopt;
    if (!c || !loc || c->effects.empty()) {
        state_->message(tr("Select a clip with effects to save them as a preset"));
        return {};
    }
    EffectPreset preset;
    preset.name = name.trimmed().isEmpty() ? c->name : name.trimmed().toStdString();
    preset.video = loc->track.kind == TrackKind::Video;
    preset.effects = flattenedEffects(*s, *c);  // (colour nodes as the stack they amount to)
    QString error;
    const QString file = presets::save(preset, &error);
    if (file.isEmpty()) {
        state_->message(tr("Could not save the preset: %1").arg(error));
        return {};
    }
    effects_->reload();
    state_->message(tr("Saved preset %1 (in the Effects panel's Presets)").arg(QString::fromStdString(preset.name)), 4000);
    return file;
}

int MainWindow::applyEffectPreset(const QString& file) {
    EffectPreset preset;
    QString error;
    if (!presets::load(file, preset, &error)) {
        state_->message(tr("Could not read the preset: %1").arg(error));
        return 0;
    }
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    const TrackKind kind = preset.video ? TrackKind::Video : TrackKind::Audio;
    std::vector<Id> targets;
    for (Id id : state_->selectedClips())
        if (const auto loc = edit::locate(*s, id); loc && loc->track.kind == kind) targets.push_back(id);
    if (targets.empty()) {
        state_->message(preset.video ? tr("Select the video clips to put the preset on") : tr("Select the audio clips to put the preset on"));
        return 0;
    }
    state_->edit(tr("Apply Preset %1").arg(QString::fromStdString(preset.name)), [&](Project& p, Sequence& sq) {
        for (Id id : targets)
            if (Clip* c = edit::clipById(sq, id)) applyPreset(p, *c, preset);
        return true;
    });
    return int(targets.size());
}

Id MainWindow::closeUp(double zoom) {
    const Sequence* s = state_->sequence();
    const Clip* c = clipForCommand();
    const MediaItem* m = c ? state_->project().findMedia(c->mediaId) : nullptr;
    if (!s || !c || !m || m->kind == MediaKind::Sequence || m->kind == MediaKind::Audio) {
        state_->message(tr("Put the playhead over a video clip for a close-up"));
        return 0;
    }
    FrameTime from = c->start, to = c->end();
    if (s->inPoint >= 0 && s->outPoint >= s->inPoint && s->inPoint < c->end() && s->outPoint >= c->start) {
        from = std::max(s->inPoint, c->start);
        to = std::min(s->outPoint + 1, c->end());
    }
    // The face in the middle frame of the stretch, if there is a face model.
    double u = 0.5, v = 0.45;
    bool face = false;
    if (faceSearchAvailable() && faceModel().installed()) {
        if (auto model = FaceModel::load()) {
            const double sec = m->kind == MediaKind::Video ? c->sourceFrameAt((from + to) / 2) / s->fpsValue() : 0.0;
            if (Frame16Ptr f = MediaPool::instance().videoFrame(m->path, sec, 0, 0)) {
                const auto faces = model->detect(*f);
                if (!faces.empty() && f->width > 0 && f->height > 0) {
                    u = (faces.front().x + faces.front().w / 2) / f->width;
                    v = (faces.front().y + faces.front().h / 2) / f->height;
                    face = true;
                }
            }
        }
    }
    const Id clip = c->id;
    Id created = 0;
    state_->apply(tr("Close Up"), [&](Project& p, Sequence& sq) {
        edit::Result r = edit::closeUp(p, sq, clip, from, to, zoom, u, v);
        if (r.ok && !r.created.empty()) created = r.created.front();
        return r;
    });
    if (created) state_->message(face ? tr("Close-up framed on the face") : tr("No face found: the close-up is on the middle of the picture"), 4000);
    return created;
}

int MainWindow::joinThroughEdits() {
    if (!state_->sequence()) return 0;
    const std::vector<Id> ids = state_->selectedClips();
    int joined = 0;
    state_->edit(tr("Join Through Edits"), [&](Project& p, Sequence& s) {
        joined = edit::joinThroughEdits(p, s, ids);
        return joined > 0;
    });
    state_->message(joined ? tr("Joined %n through edit(s)", "", joined) : tr("No through edits to join"), 3000);
    return joined;
}

int MainWindow::addTakesFromBin() {
    const Clip* c = auditionClip(state_, clipForCommand());
    const Sequence* s = state_->sequence();
    if (!c || !s) {
        state_->message(tr("Select the clip to add takes to"));
        return 0;
    }
    std::vector<Id> ids = bin_->selectedMedia();
    if (ids.empty() && state_->sourceMedia()) ids.push_back(state_->sourceMedia());
    std::vector<std::pair<Id, double>> media;
    const double fps = s->fpsValue();
    for (Id id : ids) {
        const MediaItem* m = state_->project().findMedia(id);
        if (!m) continue;
        if (m->subclipOf) media.push_back({m->subclipOf, m->subclipIn * fps});
        else if (id == state_->sourceMedia() && state_->sourceIn() >= 0) media.push_back({id, double(state_->sourceIn())});
        else media.push_back({id, 0.0});
    }
    if (media.empty()) {
        state_->message(tr("Select the takes in the Media bin, or open one in the Source monitor"));
        return 0;
    }
    const Id clip = c->id;
    if (!state_->apply(tr("Add Takes"), [clip, media](Project& p, Sequence& sq) { return edit::addTakes(p, sq, clip, media); }))
        return 0;
    const Clip* after = edit::clipById(*state_->sequence(), clip);
    state_->message(tr("Audition: %n take(s) — Ctrl+Alt+Right and Left try them in place", "", after ? int(after->takes.size()) : 0), 5000);
    return int(media.size());
}

bool MainWindow::cycleTake(int step) {
    const Clip* c = auditionClip(state_, clipForCommand());
    if (!c || c->takes.empty()) {
        state_->message(tr("Select an audition (a clip with takes) to try its takes"));
        return false;
    }
    const Id clip = c->id;
    return state_->apply(step > 0 ? tr("Next Take") : tr("Previous Take"),
                         [clip, step](Project& p, Sequence& s) { return edit::cycleGroupTake(p, s, clip, step); });
}

bool MainWindow::stepVfxVersion(int step) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    std::vector<Id> clips;
    for (Id id : state_->selectedClips())
        if (vfxShotOfClip(*s, id)) clips.push_back(id);
    if (clips.empty())
        if (const Clip* c = clipForCommand(); c && vfxShotOfClip(*s, c->id)) clips.push_back(c->id);
    if (clips.empty()) {
        state_->message(tr("Select VFX shots (clips pulled for visual effects) to step their versions"));
        return false;
    }
    QString why;
    const bool done = state_->edit(step > 0 ? tr("Next VFX Version") : tr("Previous VFX Version"), [&](Project& p, Sequence& seq) {
        bool any = false;
        for (Id clip : clips) {
            const edit::Result r = edit::stepVfxVersion(p, seq, clip, step);
            if (r.ok) any = true;
            else why = QString::fromStdString(r.error);
        }
        return any;
    });
    if (!done && !why.isEmpty()) state_->message(why);
    return done;
}

VfxShotsDialog* MainWindow::showVfxShots() {
    if (!vfxShots_) {
        vfxShots_ = new VfxShotsDialog(state_, this);
        vfxShots_->setAttribute(Qt::WA_DeleteOnClose);
    }
    vfxShots_->show();
    vfxShots_->raise();
    return vfxShots_;
}

bool MainWindow::finalizeAudition() {
    const Clip* c = auditionClip(state_, clipForCommand());
    if (!c || c->takes.empty()) {
        state_->message(tr("Select an audition (a clip with takes) to finalize"));
        return false;
    }
    const Id clip = c->id;
    return state_->apply(tr("Finalize Audition"), [clip](Project& p, Sequence& s) { return edit::finalizeAudition(p, s, clip); });
}

const Clip* MainWindow::clipForCommand() const {
    const Sequence* s = state_->sequence();
    if (!s) return nullptr;
    const FrameTime t = state_->playhead();
    for (Id id : state_->selectedClips()) {
        auto loc = edit::locate(*s, id);
        const Clip* c = edit::clipById(*s, id);
        if (loc && loc->track.kind == TrackKind::Video && c && c->contains(t)) return c;
    }
    const int target = state_->targetVideoTrack();
    if (target >= 0 && target < int(s->videoTracks.size()))
        if (const Clip* c = edit::clipAt(*s, {TrackKind::Video, target}, t)) return c;
    for (int i = int(s->videoTracks.size()) - 1; i >= 0; --i)
        if (const Clip* c = edit::clipAt(*s, {TrackKind::Video, i}, t)) return c;
    return nullptr;
}

const Clip* MainWindow::musicClip() const {
    const Sequence* s = state_->sequence();
    if (!s) return nullptr;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio) return edit::clipById(*s, id);
    const FrameTime t = state_->playhead();
    for (int i = int(s->audioTracks.size()) - 1; i >= 0; --i)
        if (const Clip* c = edit::clipAt(*s, {TrackKind::Audio, i}, t)) return c;
    return nullptr;
}

bool MainWindow::setVoiceReference() {
    const Clip* c = musicClip();
    const Sequence* s = state_->sequence();
    if (!c || !s) {
        state_->message(tr("Select the audio clip whose voice is right"));
        return false;
    }
    const Id clip = c->id, seqId = s->id;
    const QString name = QString::fromStdString(c->name);
    auto project = std::make_shared<const Project>(state_->project());
    std::vector<double> spectrum;
    if (!runWithProgress(this, state_, tr("Listening to the voice..."), [&, project](const auto&, const auto*, std::string* err) {
            const Sequence* sq = project->findSequence(seqId);
            const Clip* k = sq ? edit::clipById(*sq, clip) : nullptr;
            return k && clipSpeechSpectrum(*project, *sq, *k, spectrum, err);
        }))
        return false;
    voiceRef_ = spectrum;
    voiceRefName_ = name;
    voiceRefClip_ = clip;
    voiceRefGeneration_ = state_->projectGeneration();
    state_->message(tr("Voice reference: %1. Select dialogue clips and choose Match Voice to Reference.").arg(name), 6000);
    return true;
}

int MainWindow::matchVoice() {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    if (voiceRef_.empty()) {
        state_->message(tr("Select the clip whose voice is right and choose Clip › Set Voice Reference first"), 5000);
        return 0;
    }
    std::vector<Id> clips;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio) clips.push_back(id);
    if (clips.empty()) {
        state_->message(tr("Select the audio clips to match"));
        return 0;
    }
    auto project = std::make_shared<const Project>(state_->project());
    const Id seqId = s->id;
    const std::vector<double> reference = voiceRef_;
    std::map<Id, VoiceEq> fits;
    if (!runWithProgress(this, state_, tr("Matching voices..."), [&, project](const auto& progress, const auto* cancel, std::string* err) {
            const Sequence* sq = project->findSequence(seqId);
            if (!sq) return false;
            for (size_t i = 0; i < clips.size(); ++i) {
                if (cancel && cancel->load()) return false;
                progress(double(i) / double(clips.size()));
                std::vector<double> spectrum;
                if (const Clip* k = edit::clipById(*sq, clips[i]); k && clipSpeechSpectrum(*project, *sq, *k, spectrum, err))
                    fits[clips[i]] = fitVoiceEq(spectrum, reference);
            }
            return !fits.empty();
        }))
        return 0;
    state_->edit(tr("Match Voice"), [&](Project& p, Sequence& sq) {
        for (const auto& [id, eq] : fits)
            if (Clip* k = edit::clipById(sq, id)) applyVoiceEq(p, *k, eq);
        return true;
    });
    state_->message(tr("Matched %n clip(s) to %1", "", int(fits.size())).arg(voiceRefName_), 5000);
    inspectorDock_->raise();
    return int(fits.size());
}

int MainWindow::matchDialogue(const DialogueMatchOptions& o, bool roomTone) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    const Clip* ref = voiceRefClip_ && voiceRefGeneration_ == state_->projectGeneration() ? edit::clipById(*s, voiceRefClip_) : nullptr;
    if (!ref) {
        state_->message(tr("Select the production take and choose Clip › Set Voice Reference first"), 5000);
        return 0;
    }
    const Id refId = ref->id, seqId = s->id;
    const QString refName = QString::fromStdString(ref->name);
    const double refGain = ref->audio.p("gain_db", ref->duration / 2, 0);
    std::vector<Id> clips;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio && id != refId) clips.push_back(id);
    if (clips.empty()) {
        state_->message(tr("Select the audio clips to match"));
        return 0;
    }
    auto project = std::make_shared<Project>(state_->project());
    std::vector<std::pair<Id, DialogueMatchPlan>> plans;
    RoomToneProfile tone;
    if (!runWithProgress(this, state_, tr("Matching dialogue..."), [&, project](const auto& progress, const auto* cancel, std::string* err) {
            Sequence* sq = project->findSequence(seqId);
            if (!sq || montage::matchDialogue(*project, *sq, refId, clips, o, &plans, err, progress, cancel) == 0) return false;
            // (the room tone learned once, from the reference)
            if (const Clip* k = roomTone ? edit::clipById(*sq, refId) : nullptr) {
                std::string why;
                clipRoomTone(*project, *sq, *k, tone, &why);
            }
            return true;
        }))
        return 0;
    // Room tone for each clip's length, written beside the project and imported.
    std::map<Id, Id> toneMedia;  // clip -> its room tone
    if (roomTone && !tone.valid()) state_->message(tr("No room tone could be learned from %1").arg(refName), 5000);
    if (roomTone && tone.valid()) {
        QStringList paths;
        std::vector<Id> forClip;
        for (const auto& [id, plan] : plans) {
            const Clip* k = edit::clipById(*s, id);
            if (!k) continue;
            const int64_t samples = int64_t(std::llround(double(k->duration) / s->fpsValue() * tone.sampleRate));
            const QString path = newRoomTonePath(s->name);
            std::string err;
            if (!writeStereoWav(path.toStdString(), synthesizeRoomTone(tone, samples, uint32_t(k->start + 1)), tone.sampleRate, &err)) {
                state_->message(QString::fromStdString(err), 6000);
                break;
            }
            paths << path;
            forClip.push_back(id);
        }
        const std::vector<Id> media = paths.isEmpty() ? std::vector<Id>{} : state_->importFiles(paths, nullptr, QStringLiteral("Room Tone"));
        for (size_t i = 0; i < media.size() && i < forClip.size(); ++i) toneMedia[forClip[i]] = media[i];
    }
    s = nullptr;  // (importing changed the project)
    // One step: each clip matched, and its room tone on the first audio track below it that is free there (a new one if
    // none is), at the reference's volume.
    state_->edit(tr("Match Dialogue"), [&](Project& p, Sequence& sq) {
        for (const auto& [id, plan] : plans)
            if (Clip* k = edit::clipById(sq, id)) applyDialogueMatch(p, sq, *k, plan, o);
        for (const auto& [id, media] : toneMedia) {
            auto loc = edit::locate(sq, id);
            const Clip* k = edit::clipById(sq, id);
            if (!loc || !k) continue;
            const FrameTime from = k->start, to = k->end();
            std::optional<TrackRef> under;
            for (int j = loc->track.index + 1; j < int(sq.audioTracks.size()) && !under; ++j) {
                TrackGap gap;
                if (gapAt(sq, {TrackKind::Audio, j}, from, gap) && gap.end >= to) under = TrackRef{TrackKind::Audio, j};
            }
            if (!under) under = edit::addTrack(p, sq, TrackKind::Audio);
            if (!edit::placeMedia(p, sq, media, from, 0, to - from, {TrackKind::Video, 0}, *under, false).ok) continue;
            if (const Track* t = trackAt(sq, *under))
                for (const Clip& c : t->clips)
                    if (c.start == from && c.mediaId == media) edit::clipById(sq, c.id)->audio.params["gain_db"] = Param(refGain);
        }
        return true;
    });
    state_->message(tr("Matched %n clip(s) to %1", "", int(plans.size())).arg(refName), 5000);
    inspectorDock_->raise();
    return int(plans.size());
}

void MainWindow::matchDialogueDialog() {
    QDialog d(this);
    d.setWindowTitle(tr("Match Dialogue to Reference"));
    d.setObjectName(QStringLiteral("matchDialogueDialog"));
    auto* form = new QVBoxLayout(&d);
    form->addWidget(new QLabel(tr("Make the selected clips sound like the voice reference (the production take):"), &d));
    auto box = [&](const QString& text, const char* name, bool on) {
        auto* b = new QCheckBox(text, &d);
        b->setObjectName(QLatin1String(name));
        b->setChecked(on);
        form->addWidget(b);
        return b;
    };
    QCheckBox* room = box(tr("Room: its reverberation"), "room", true);
    QCheckBox* tone = box(tr("Tone: its EQ"), "tone", true);
    QCheckBox* overTime = box(tr("Follow its tone over time"), "toneOverTime", false);
    QCheckBox* level = box(tr("Level: its loudness"), "level", true);
    QCheckBox* fill = box(tr("Room tone under each clip"), "roomTone", false);
    connect(tone, &QCheckBox::toggled, overTime, &QWidget::setEnabled);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    form->addWidget(buttons);
    if (d.exec() != QDialog::Accepted) return;
    DialogueMatchOptions o;
    o.room = room->isChecked(), o.tone = tone->isChecked(), o.toneOverTime = o.tone && overTime->isChecked(), o.level = level->isChecked();
    matchDialogue(o, fill->isChecked());
}

int MainWindow::matchEq(const MatchEqOptions& o) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    const Clip* ref = voiceRefClip_ && voiceRefGeneration_ == state_->projectGeneration() ? edit::clipById(*s, voiceRefClip_) : nullptr;
    if (!ref) {
        state_->message(tr("Select the clip that sounds right and choose Clip › Set Voice Reference first"), 5000);
        return 0;
    }
    const Id refId = ref->id, seqId = s->id;
    const QString refName = QString::fromStdString(ref->name);
    std::vector<Id> clips;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio && id != refId) clips.push_back(id);
    if (clips.empty()) {
        state_->message(tr("Select the audio clips to match"));
        return 0;
    }
    auto project = std::make_shared<Project>(state_->project());
    std::vector<std::pair<Id, MatchEq>> plans;
    if (!runWithProgress(this, state_, tr("Matching EQ and level..."), [&, project](const auto& progress, const auto* cancel, std::string* err) {
            Sequence* sq = project->findSequence(seqId);
            return sq && matchEqToReference(*project, *sq, refId, clips, o, &plans, err, progress, cancel) > 0;
        }))
        return 0;
    // One step: each clip's match EQ, its bands and Output as any Parametric EQ's.
    state_->edit(tr("Match EQ and Level"), [&](Project& p, Sequence& sq) {
        for (const auto& [id, eq] : plans)
            if (Clip* k = edit::clipById(sq, id)) applyMatchEq(p, *k, eq);
        return true;
    });
    state_->message(tr("Matched %n clip(s) to %1", "", int(plans.size())).arg(refName), 5000);
    inspectorDock_->raise();
    return int(plans.size());
}

void MainWindow::matchEqDialog() {
    QDialog d(this);
    d.setWindowTitle(tr("Match EQ and Level to Reference"));
    d.setObjectName(QStringLiteral("matchEqDialog"));
    auto* form = new QVBoxLayout(&d);
    form->addWidget(new QLabel(tr("Make the selected clips' tone and loudness those of the reference clip, as a Parametric EQ "
                                  "you can edit:"), &d));
    auto box = [&](const QString& text, const char* name, bool on) {
        auto* b = new QCheckBox(text, &d);
        b->setObjectName(QLatin1String(name));
        b->setChecked(on);
        form->addWidget(b);
        return b;
    };
    QCheckBox* tone = box(tr("Tone: its EQ"), "tone", true);
    QCheckBox* level = box(tr("Level: its loudness"), "level", true);
    QCheckBox* speech = box(tr("Listen to the louder moments only (speech)"), "speech", false);
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("At most"), &d));
    auto* bands = new QSpinBox(&d);
    bands->setObjectName(QStringLiteral("maxBands"));
    bands->setRange(2, kEqMaxBands);
    bands->setValue(kEqMaxBands);
    row->addWidget(bands);
    row->addWidget(new QLabel(tr("bands"), &d));
    row->addStretch();
    form->addLayout(row);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    auto update = [=] { buttons->button(QDialogButtonBox::Ok)->setEnabled(tone->isChecked() || level->isChecked()); };
    connect(tone, &QCheckBox::toggled, &d, update);
    connect(level, &QCheckBox::toggled, &d, update);
    connect(tone, &QCheckBox::toggled, speech, &QWidget::setEnabled);
    connect(tone, &QCheckBox::toggled, bands, &QWidget::setEnabled);
    form->addWidget(buttons);
    if (d.exec() != QDialog::Accepted) return;
    MatchEqOptions o;
    o.tone = tone->isChecked(), o.level = level->isChecked(), o.speech = speech->isChecked(), o.maxBands = bands->value();
    matchEq(o);
}

int MainWindow::addBeatMarkers(bool everyBeat) {
    const Clip* c = musicClip();
    if (!c) {
        state_->message(tr("Select a music clip"));
        return 0;
    }
    // A background job (app/AnalysisTasks.h): the file's beat grid, kept on disk once found (render/MusicEdit.h); the
    // markers go on the clip as one undo step when it ends, unless the clip has moved meanwhile.
    QJsonObject input = mediaAnalysisInput(QStringLiteral("beats"), {c->mediaId});
    input["sequence"] = QString::number(state_->sequence()->id);
    input["clips"] = QJsonArray{QString::number(c->id)};
    input["clip"] = QString::number(c->id);
    input["everyBeat"] = everyBeat;
    const TaskOutcome r = runMediaAnalysis(state_, input, tr("Finding the beat..."), this);
    if (r.how == TaskOutcome::Failed && !r.error.isEmpty()) state_->message(r.error, 6000);
    if (!r.done()) return 0;
    if (r.applied.contains("message")) state_->message(r.applied.value("message").toString(), 5000);
    return r.applied.value("markers").toInt();
}

Id MainWindow::makeHighlights(double seconds, const QString& lookFor) {
    std::vector<Id> media;
    for (Id id : bin_ ? bin_->selectedMedia() : std::vector<Id>{})
        if (const MediaItem* m = state_->project().findMedia(id); m && m->kind == MediaKind::Video) media.push_back(id);
    if (media.empty())
        for (const MediaItem& m : state_->project().media)
            if (m.kind == MediaKind::Video) media.push_back(m.id);
    if (media.empty()) {
        state_->message(tr("Import some video to make highlights from"));
        return 0;
    }
    HighlightOptions o;
    o.seconds = seconds;
    std::string err;
    if (!lookFor.trimmed().isEmpty() && visualSearchAvailable()) {
        if (!ensureModelPack(this, visualModel(), tr("Make Highlights"),
                             tr("Looking for something in the footage uses CLIP, which runs on this computer.")))
            return 0;
        if (!indexVideos(state_, media, this)) return 0;
        if (auto clip = ClipModel::load(&err)) o.lookFor = clip->text(lookFor.trimmed().toStdString(), &err);
    }
    auto project = std::make_shared<const Project>(state_->project());
    std::vector<HighlightMoment> moments;
    if (!runWithProgress(this, state_, tr("Finding the highlights..."), [&, project](const auto& progress, const auto* cancel, std::string* e) {
            moments = findHighlights(*project, media, o, progress, cancel, e);
            return !moments.empty();
        }))
        return 0;
    Id seq = 0;
    state_->edit(tr("Make Highlights"), [&](Project& p, Sequence&) {
        seq = makeHighlightSequence(p, moments);
        return seq != 0;
    });
    if (seq) {
        state_->setActiveSequence(seq);
        state_->message(tr("%n moment(s) in a new Highlights sequence", "", int(moments.size())), 6000);
    }
    return seq;
}

double MainWindow::analyseIntelligibility(const QString& preset) {
    const Sequence* s = state_->sequence();
    if (!s) return -1;
    IntelligibilityLimits limits;
    if (!intelligibilityPreset(preset.toStdString(), limits)) return -1;
    const Project project = state_->project();
    const Sequence seq = *s;
    const uint64_t revision = state_->history().revision(), generation = state_->projectGeneration();
    Intelligibility r;
    if (!runWithProgress(this, state_, tr("Measuring dialogue intelligibility…"), [&](const auto& progress, const auto* cancel, std::string* e) {
            r = measureIntelligibility(project, seq, {}, progress, cancel, e);
            return r.valid;
        }))
        return -1;
    // (Edits made while it measured leave it stale; another project opened meanwhile, unused.)
    if (generation != state_->projectGeneration()) return -1;
    intelligibility_[seq.id] = {r, limits, revision, generation};
    showIntelligibility();
    const auto hard = r.under(limits.poor, 2.0);
    state_->message(tr("Dialogue intelligibility %1 on average; %n stretch(es) hard to follow (red in the ruler)", "", int(hard.size()))
                        .arg(r.average, 0, 'f', 2),
                    8000);
    return r.average;
}

bool MainWindow::loudnessReport(const LoudnessReportSpec& spec, const QString& base) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    const Project project = state_->project();
    const Sequence seq = *s;
    const uint64_t revision = state_->history().revision(), generation = state_->projectGeneration();
    DialogueLoudnessOptions o;
    o.layout = true;
    o.leqm = true;
    o.log = true;
    DialogueLoudness d;
    if (!runWithProgress(this, state_, tr("Measuring the loudness…"), [&](const auto& progress, const auto* cancel, std::string* e) {
            d = measureDialogueLoudness(project, seq, o, progress, cancel, e);
            return !d.log.empty() && (!e || e->empty());
        }))
        return false;
    if (generation != state_->projectGeneration()) return false;
    loudnessRuns_[seq.id] = {d, spec, revision, generation};
    showLoudnessLane();
    QString written;
    if (!base.isEmpty()) {
        std::string e;
        if (!writeLoudnessCsv((base + ".csv").toStdString(), d, spec, seq, &e) || !writeLoudnessPdf((base + ".pdf").toStdString(), d, spec, seq, &e)) {
            state_->message(tr("Loudness report not written: %1").arg(QString::fromStdString(e)), 8000);
            return false;
        }
        written = tr("; report in %1").arg(QDir::toNativeSeparators(base + ".pdf"));
    }
    const size_t overs = loudnessOvers(d, spec).size();
    state_->message(tr("Integrated %1 LUFS, range %2 LU, true peak %3 dBTP, Leq(M) %4; %n stretch(es) over a limit%5", "", int(overs))
                        .arg(d.programme, 0, 'f', 1).arg(d.range, 0, 'f', 1).arg(d.truePeak, 0, 'f', 1).arg(d.leqm, 0, 'f', 1).arg(written),
                    10000);
    return true;
}

void MainWindow::showLoudnessLane() {
    std::erase_if(loudnessRuns_, [this](const auto& run) { return run.second.generation != state_->projectGeneration(); });
    const Sequence* s = state_->sequence();
    const auto it = s ? loudnessRuns_.find(s->id) : loudnessRuns_.end();
    if (it == loudnessRuns_.end()) {
        timeline_->setLoudnessLane({}, false);
        return;
    }
    const LoudnessRun& run = it->second;
    const double fps = s->fpsValue();
    // Each 100 ms step where there is sound, coloured by the worst stretch over a limit it falls in.
    const std::vector<LoudnessOver> overs = loudnessOvers(run.result, run.spec);
    std::vector<TimelineWidget::IntelligibilitySpan> spans;
    double prev = run.result.log.empty() ? 0 : run.result.log.front().t - 0.1;
    for (const LoudnessLogPoint& pt : run.result.log) {
        const double from = prev;
        prev = pt.t;
        if (pt.momentary < -70 && pt.shortTerm < -70) continue;
        int st = 0;
        for (const LoudnessOver& v : overs)
            if (from < v.to - 1e-9 && pt.t > v.from + 1e-9) st = std::max(st, v.truePeak ? 2 : 1);
        const FrameTime a = FrameTime(std::floor(from * fps + 1e-6)), e = std::max(a + 1, FrameTime(std::ceil(pt.t * fps - 1e-6)));
        if (!spans.empty() && spans.back().status == st && spans.back().end >= a) spans.back().end = std::max(spans.back().end, e);
        else spans.push_back({a, e, st});
    }
    timeline_->setLoudnessLane(std::move(spans), run.revision != state_->history().revision());
}

void MainWindow::watchQualityCheck(QualityCheckDialog* dlg) {
    const uint64_t generation = state_->projectGeneration();
    connect(dlg, &QualityCheckDialog::compared, this, [this, dlg, generation](Id sequence, uint64_t revision) {
        if (generation != state_->projectGeneration()) return;
        // The lane: red where a frame is past a limit, amber on the worst frames, green elsewhere (one pass over the
        // frames and the spans past the limits, both in order).
        const EncodeComparison& result = dlg->comparison();
        QualityRun run{dlg->settings().qualityLimits, revision, generation, {}};
        const std::vector<QualitySpan> over = qualityOverLimits(result, run.limits);
        const std::set<FrameTime> worst(result.worstFrames.begin(), result.worstFrames.end());
        size_t o = 0;
        for (const FrameQuality& q : result.frames) {
            while (o < over.size() && over[o].end <= q.frame) ++o;
            const int st = o < over.size() && q.frame >= over[o].first ? 2 : worst.count(q.frame) ? 1 : 0;
            if (!run.lane.empty() && run.lane.back().status == st && run.lane.back().end == q.frame) run.lane.back().end = q.frame + 1;
            else run.lane.push_back({q.frame, q.frame + 1, st});
        }
        qualityRuns_[sequence] = std::move(run);
        showQualityLane();
    });
}

void MainWindow::showQualityLane() {
    std::erase_if(qualityRuns_, [this](const auto& run) { return run.second.generation != state_->projectGeneration(); });
    const Sequence* s = state_->sequence();
    const auto it = s ? qualityRuns_.find(s->id) : qualityRuns_.end();
    if (it == qualityRuns_.end()) {
        timeline_->setQualityLane({}, false);
        return;
    }
    const QualityRun& run = it->second;
    timeline_->setQualityLane(run.lane, run.revision != state_->history().revision());
}

void MainWindow::showIntelligibility() {
    std::erase_if(intelligibility_, [this](const auto& run) { return run.second.generation != state_->projectGeneration(); });
    const Sequence* s = state_->sequence();
    const auto it = s ? intelligibility_.find(s->id) : intelligibility_.end();
    if (it == intelligibility_.end()) {
        timeline_->setIntelligibilityLane({}, false);
        if (loudness_) loudness_->setIntelligibility(-1, 0);
        return;
    }
    const IntelligibilityRun& run = it->second;
    auto status = [&](double v) { return v < run.limits.poor ? 2 : v < run.limits.fair ? 1 : 0; };
    const double fps = s->fpsValue();
    std::vector<TimelineWidget::IntelligibilitySpan> spans;
    for (const IntelligibilityBlock& b : run.result.blocks) {
        if (!b.speech) continue;
        const FrameTime a = FrameTime(std::floor(b.start * fps + 1e-6)), e = std::max(a + 1, FrameTime(std::ceil(b.end * fps - 1e-6)));
        const int st = status(b.index);
        if (!spans.empty() && spans.back().status == st && spans.back().end >= a) spans.back().end = e;
        else spans.push_back({a, e, st});
    }
    timeline_->setIntelligibilityLane(std::move(spans), run.revision != state_->history().revision());
    const double v = run.result.at(double(state_->playhead()) / fps);
    if (loudness_) loudness_->setIntelligibility(v, v >= 0 ? status(v) : 0);
}

int MainWindow::repairDamagedFrames() {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    // The selected video clips, else the one under the playhead on the target video track.
    std::vector<Id> clips;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Video) clips.push_back(id);
    if (clips.empty())
        if (const Track* t = trackAt(*s, {TrackKind::Video, state_->targetVideoTrack()}))
            for (const Clip& c : t->clips)
                if (c.start <= state_->playhead() && state_->playhead() < c.end()) clips.push_back(c.id);
    std::erase_if(clips, [&](Id id) {
        const MediaItem* m = state_->project().findMedia(edit::clipById(*s, id)->mediaId);
        return !m || m->kind != MediaKind::Video;
    });
    if (clips.empty()) {
        state_->message(tr("Select the video clips whose damaged frames to repair"));
        return 0;
    }
    // Found off the interface thread, then listed on each clip's Frame Repair effect in one undo step.
    const Project project = state_->project();
    const Sequence seq = *s;
    std::vector<std::pair<Id, std::vector<DamagedFrame>>> found;
    if (!runWithProgress(this, state_, tr("Finding damaged frames…"), [&](const auto& progress, const auto* cancel, std::string* e) {
            for (size_t i = 0; i < clips.size(); ++i) {
                std::vector<DamagedFrame> frames;
                const auto part = [&](double f) { progress((double(i) + f) / double(clips.size())); };
                if (!damagedFramesInClip(project, seq, *edit::clipById(seq, clips[i]), frames, part, cancel, e)) return false;
                found.push_back({clips[i], std::move(frames)});
            }
            return true;
        }))
        return 0;
    size_t total = 0;
    for (const auto& [id, frames] : found) total += frames.size();
    if (total)
        state_->edit(tr("Repair Damaged Frames"), [&](Project& p, Sequence& sq) {
            for (const auto& [id, frames] : found)
                if (Clip* c = edit::clipById(sq, id)) listDamagedFrames(p, sq, *c, frames);
            return true;
        });
    state_->message(total ? tr("%n damaged frame(s) found and repaired (marked on the timeline)", "", int(total))
                          : tr("No damaged frames found"),
                    6000);
    return int(total);
}

int MainWindow::importEmbeddedCaptions() {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    // The selected video clip, else the one under the playhead on the target video track.
    const Clip* clip = nullptr;
    for (Id id : state_->selectedClips())
        for (const Track& t : s->videoTracks)
            for (const Clip& c : t.clips)
                if (c.id == id && c.mediaId) clip = &c;
    if (!clip)
        if (const Track* t = trackAt(*s, {TrackKind::Video, state_->targetVideoTrack()}))
            for (const Clip& c : t->clips)
                if (c.mediaId && c.start <= state_->playhead() && state_->playhead() < c.end()) clip = &c;
    const MediaItem* m = clip ? state_->project().findMedia(clip->mediaId) : nullptr;
    if (!m || m->kind != MediaKind::Video) {
        state_->message(tr("Select a video clip whose file carries closed captions or subtitles"));
        return 0;
    }
    const std::string path = m->path;
    const Rational fps = s->fps;
    const Clip target = *clip;
    // Closed captions first (exact); else subtitle pictures (a disc's or a broadcast's PGS, DVB or DVD subtitles),
    // read off them by OCR.
    const bool pictures = !imageSubtitleStreams(path).empty();
    std::vector<Caption> found;
    if (!runWithProgress(this, state_, tr("Reading closed captions..."), [&](const auto& progress, const auto* cancel, std::string* e) {
            return readEmbeddedCaptions(path, fps, found, progress, cancel, e) || (pictures && !(cancel && *cancel));
        }))
        return 0;
    if (found.empty() && pictures) {
        if (!ensureModelPack(this, ocrModel(), tr("Import Embedded Captions"),
                             tr("Subtitles that are pictures are read with PP-OCR (PaddlePaddle, Apache-2.0), which runs on this computer.")))
            return 0;
        ImageSubtitleImport in;
        if (!runWithProgress(this, state_, tr("Reading the subtitles..."), [&](const auto& progress, const auto* cancel, std::string* e) {
                return readImageSubtitles(path, fps, in, -1, {}, [&](double f) { progress(f); }, cancel, e);
            }))
            return 0;
        const std::vector<Caption> placed = captionsThroughClip(target, in.track.captions);
        if (placed.empty()) {
            state_->message(tr("None of the clip's subtitles fall within it"));
            return 0;
        }
        state_->edit(tr("Import Embedded Captions"), [&](Project& p, Sequence& sq) {
            CaptionTrack t = in.track;
            t.id = p.newId();
            t.name = "Subtitles - " + target.name;
            t.captions = placed;
            sq.captionTracks.push_back(std::move(t));
            return true;
        });
        state_->message(in.review.empty() ? tr("%n subtitle(s) read from their pictures", "", int(placed.size()))
                                          : tr("%n subtitle(s) read from their pictures; %1 word(s) to check (underlined)", "", int(placed.size()))
                                                .arg(in.review.size()),
                        6000);
        return int(placed.size());
    }
    const std::vector<Caption> placed = captionsThroughClip(target, found);
    if (placed.empty()) {
        state_->message(tr("None of the clip's closed captions fall within it"));
        return 0;
    }
    state_->edit(tr("Import Embedded Captions"), [&](Project& p, Sequence& sq) {
        CaptionTrack t;
        t.id = p.newId();
        t.name = "CC1 - " + target.name;
        t.captions = placed;
        sq.captionTracks.push_back(std::move(t));
        return true;
    });
    state_->message(tr("%n closed caption(s) imported as a caption track", "", int(placed.size())), 5000);
    return int(placed.size());
}

int MainWindow::readBurnedInSubtitles(int where, const QString& language, bool ask) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    // The selected video clip, else the one under the playhead on the target video track.
    const Clip* clip = nullptr;
    for (Id id : state_->selectedClips())
        for (const Track& t : s->videoTracks)
            for (const Clip& c : t.clips)
                if (c.id == id && c.mediaId) clip = &c;
    if (!clip)
        if (const Track* t = trackAt(*s, {TrackKind::Video, state_->targetVideoTrack()}))
            for (const Clip& c : t->clips)
                if (c.mediaId && c.start <= state_->playhead() && state_->playhead() < c.end()) clip = &c;
    const MediaItem* m = clip ? state_->project().findMedia(clip->mediaId) : nullptr;
    if (!m || m->kind != MediaKind::Video) {
        state_->message(tr("Select a video clip with subtitles in its picture"));
        return 0;
    }
    QString lang = language;
    if (ask) {
        QDialog dlg(this);
        dlg.setObjectName(QStringLiteral("burnedInDialog"));
        dlg.setWindowTitle(tr("Read Burned-In Subtitles"));
        auto* form = new QFormLayout(&dlg);
        auto* place = new QComboBox(&dlg);
        place->addItems({tr("Bottom of the picture"), tr("Top of the picture"), tr("Whole picture")});
        place->setCurrentIndex(std::clamp(where, 0, 2));
        auto* script = new QComboBox(&dlg);
        script->addItem(tr("English"), QStringLiteral("en"));
        script->addItem(tr("Other languages in Latin script (French, German, Spanish...)"), QStringLiteral("und"));
        form->addRow(new QLabel(tr("The subtitles in the picture of %1 are read off it and become a caption track.").arg(QString::fromStdString(clip->name)), &dlg));
        form->addRow(tr("Where they are:"), place);
        form->addRow(tr("Language:"), script);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        buttons->button(QDialogButtonBox::Ok)->setText(tr("Read"));
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        form->addRow(buttons);
        if (dlg.exec() != QDialog::Accepted) return 0;
        where = place->currentIndex();
        lang = script->currentData().toString();
    }
    if (!ensureModelPack(this, ocrModel(), tr("Read Burned-In Subtitles"),
                         tr("Reading text in the picture uses PP-OCR (PaddlePaddle, Apache-2.0), which runs on this computer.")))
        return 0;
    const TextRegion region = where == 1 ? TextRegion{0, 0, 1, 0.4} : where == 2 ? TextRegion{} : TextRegion{0, 0.6, 1, 1};
    const std::string path = m->path;
    const Rational fps = s->fps;
    const Clip target = *clip;
    // Only the part of the media the clip plays.
    const double a = std::min(target.sourceAt(0), target.sourceAt(double(target.duration))) / fps.toDouble();
    const double b = std::max(target.sourceAt(0), target.sourceAt(double(target.duration))) / fps.toDouble();
    std::vector<Caption> found;
    if (!runWithProgress(this, state_, tr("Reading the subtitles..."), [&](const auto& progress, const auto* cancel, std::string* e) {
            return montage::readBurnedInSubtitles(path, a, b + 1.0 / fps.toDouble(), region, fps, found, lang.toStdString(), 4,
                                                  [&](double f) { progress(f); }, cancel, e);
        }))
        return 0;
    const std::vector<Caption> placed = captionsThroughClip(target, found);
    if (placed.empty()) {
        state_->message(tr("No subtitles were read in the clip's picture"), 5000);
        return 0;
    }
    state_->edit(tr("Read Burned-In Subtitles"), [&](Project& p, Sequence& sq) {
        CaptionTrack t;
        t.id = p.newId();
        t.name = "Burned-In - " + target.name;
        t.language = lang == "und" ? "und" : "en";
        t.captions = placed;
        sq.captionTracks.push_back(std::move(t));
        return true;
    });
    state_->message(tr("%n subtitle(s) read into a caption track", "", int(placed.size())), 5000);
    return int(placed.size());
}

int MainWindow::removeMicBleed(std::vector<int> tracks, double reductionDb) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    if (tracks.empty())
        for (size_t i = 0; i < s->audioTracks.size(); ++i)
            if (!s->audioTracks[i].muted && !s->audioTracks[i].clips.empty()) tracks.push_back(int(i));
    if (tracks.size() < 2) {
        state_->message(tr("Remove Mic Bleed works across two audio tracks or more, a mic on each speaker"), 6000);
        return 0;
    }
    BleedOptions o;
    o.reductionDb = std::clamp(reductionDb, -60.0, -3.0);
    auto project = std::make_shared<const Project>(state_->project());
    const Id seqId = s->id;
    std::vector<Spans> dips;
    if (!runWithProgress(this, state_, tr("Listening to each mic..."), [&, project](const auto&, const auto* cancel, std::string* e) {
            const Sequence* sq = project->findSequence(seqId);
            dips = sq ? bleedSpans(*project, *sq, tracks, o, e, cancel) : std::vector<Spans>{};
            return !dips.empty();
        }))
        return 0;
    int changed = 0;
    state_->edit(tr("Remove Mic Bleed"), [&](Project&, Sequence& sq) {
        changed = montage::removeMicBleed(sq, tracks, dips, o);
        return changed > 0;
    });
    size_t stretches = 0;
    for (const Spans& d : dips) stretches += d.size();
    state_->message(changed ? tr("Each mic dips while it is not its speaker's turn: %n clip(s), %1 stretch(es)", "", changed).arg(stretches)
                            : tr("No mic bleed to remove: every mic is its speaker's throughout"),
                    6000);
    return changed;
}

RedactFacesDialog* MainWindow::redactFacesDialog() {
    const Clip* c = state_->primaryClip();
    const MediaItem* m = c ? state_->project().findMedia(c->mediaId) : nullptr;
    if (!m || (m->kind != MediaKind::Video && m->kind != MediaKind::Image)) {
        state_->message(tr("Select the video clip whose faces to cover"));
        return nullptr;
    }
    auto* dlg = new RedactFacesDialog(state_, c->id, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    return dlg;
}

LearnEffectDialog* MainWindow::learnEffectDialog() {
    const Clip* c = state_->primaryClip();
    const auto loc = c && state_->sequence() ? edit::locate(*state_->sequence(), c->id) : std::nullopt;
    if (!c || !loc || loc->track.kind != TrackKind::Video) {
        state_->message(tr("Select the video clip you worked on by hand: its effects are what is learned"));
        return nullptr;
    }
    // (One a clip: two would train into the same file.)
    for (LearnEffectDialog* open : findChildren<LearnEffectDialog*>())
        if (open->clip() == c->id && open->isVisible()) {
            open->raise();
            open->activateWindow();
            return open;
        }
    auto* dlg = new LearnEffectDialog(state_, c->id, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    return dlg;
}

PanFollowDialog* MainWindow::panFollowDialog() {
    const Clip* c = musicClip();
    if (!c || !c->mediaId) {
        state_->message(tr("Select the audio clip whose panning should follow the picture"));
        return nullptr;
    }
    auto* dlg = new PanFollowDialog(state_, c->id, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    return dlg;
}

bool MainWindow::enableElasticAudio(int mode) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    std::vector<Id> clips;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio) clips.push_back(id);
    if (clips.empty())
        if (const Clip* c = musicClip()) clips.push_back(c->id);
    if (clips.empty()) {
        state_->message(tr("Select the audio clips to warp"));
        return false;
    }
    const ElasticMode m = mode == 1 ? ElasticMode::General : mode == 2 ? ElasticMode::Varispeed : ElasticMode::Speech;
    const bool done = state_->apply(tr("Warp Clips"), [clips, m](Project& p, Sequence& sq) { return edit::enableElasticAudio(p, sq, clips, m); });
    if (done) state_->message(tr("Alt-drag in the clip to move its sound; Alt-Shift-click a marker to take it off"));
    return done;
}

int MainWindow::addWarpMarkersAtOnsets(double sensitivity) {
    const Clip* c = musicClip();
    if (!c) {
        state_->message(tr("Select the audio clip to mark"));
        return 0;
    }
    const Id id = c->id;
    int added = 0;
    // Found off the UI thread on a copy (the group's sound decoded whole), then its clips' effects taken from it.
    Project work = state_->project();
    const Sequence original = *state_->sequence();
    const Id seqId = original.id, startId = work.nextId;
    if (!runWithProgress(this, state_, tr("Finding onsets…"), [&](const std::function<void(double)>&, const std::atomic<bool>*, std::string* error) {
            Sequence* s = work.findSequence(seqId);
            const edit::Result r = s ? edit::addWarpMarkersAtOnsets(work, *s, id, sensitivity, &added) : edit::Result::fail("No sequence");
            if (!r.ok && error) *error = r.error;
            return r.ok;
        }))
        return 0;
    const Sequence* found = work.findSequence(seqId);
    const std::vector<Id> group = edit::elasticGroup(*found, id);
    // (taken only if nothing was edited meanwhile, an MCP request say: else those edits and the ids made here would clash)
    if (!state_->apply(tr("Add Warp Markers"), [&](Project& p, Sequence& sq) {
            if (p.nextId != startId) return edit::Result::fail("The project changed while the onsets were found");
            for (Id g : group) {
                Clip* to = edit::clipById(sq, g);
                const Clip* from = edit::clipById(*found, g);
                const Clip* was = edit::clipById(original, g);
                if (!to || !from || (was && to->effects != was->effects))
                    return edit::Result::fail("The project changed while the onsets were found");
                to->effects = from->effects;
            }
            p.nextId = work.nextId;
            return edit::Result{};
        }))
        return 0;
    state_->message(added ? tr("%n warp marker(s) added", "", added) : tr("No onsets found in the clip"));
    return added;
}

int MainWindow::stripSilence(double thresholdDb, double minSilence, double padBefore, double padAfter, bool linked) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    std::vector<Id> ids;
    for (Id id : state_->selectedClips())
        if (const auto where = edit::locate(*s, id); where && where->track.kind == TrackKind::Audio) ids.push_back(id);
    if (ids.empty()) {
        state_->message(tr("Select the audio clips to strip silence from"));
        return 0;
    }
    // Each clip's sound read off the UI thread, where it is loud found, then one edit.
    const Project snapshot = state_->project();
    const Sequence seq = *s;
    std::map<Id, std::vector<std::pair<FrameTime, FrameTime>>> keep;
    int skipped = 0;
    if (!runWithProgress(this, state_, tr("Finding silence…"), [&](const std::function<void(double)>& progress, const std::atomic<bool>* cancel, std::string*) {
            for (size_t i = 0; i < ids.size(); ++i) {
                if (cancel && cancel->load()) return false;
                const Clip* c = edit::clipById(seq, ids[i]);
                const MediaItem* m = c ? snapshot.findMedia(c->mediaId) : nullptr;
                AudioBufferPtr sound = m && m->hasAudio && c->speed == 1 && !c->reverse && !c->ramped()
                                           ? MediaPool::instance().audio(audioKey(m->path, c->channels), 48000)
                                           : nullptr;
                if (!sound) {
                    ++skipped;
                    continue;
                }
                keep[ids[i]] = clipSoundFrames(seq, *c, soundRegions(*sound, thresholdDb, minSilence, padBefore, padAfter), sound->sampleRate);
                progress(double(i + 1) / double(ids.size()));
            }
            return true;
        }))
        return 0;
    if (keep.empty()) {
        state_->message(tr("Strip Silence works on clips of sound files at their own speed"));
        return 0;
    }
    int removed = 0;
    std::string why;
    state_->apply(tr("Strip Silence"), [&](Project& p, Sequence& sq) {
        // (the ranges are where the clips were: not applied to clips edited meanwhile, nor in another sequence)
        if (sq.id != seq.id) return edit::Result::fail("The sequence changed while the silence was found");
        for (const auto& [id, ranges] : keep) {
            const Clip* now = edit::clipById(sq, id);
            const Clip* then = edit::clipById(seq, id);
            if (!now || !then || !(*now == *then)) return edit::Result::fail("The clips changed while the silence was found");
        }
        const edit::Result r = edit::stripSilence(p, sq, keep, linked);
        removed = r.ok ? int(r.applied) : 0;
        why = r.error;
        return r;
    });
    QString text = removed ? tr("%n silent piece(s) removed", "", removed) : QString::fromStdString(why);
    if (skipped) text += tr(" (%n clip(s) left: not a sound file at its own speed)", "", skipped);
    state_->message(text, 6000);
    return removed;
}

void MainWindow::stripSilenceDialog() {
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("stripSilenceDialog"));
    dlg.setWindowTitle(tr("Strip Silence"));
    auto* form = new QFormLayout(&dlg);
    QSettings st = appSettings();
    auto spin = [&](const char* name, double min, double max, double def, double step, int decimals, const QString& suffix) {
        auto* b = new QDoubleSpinBox(&dlg);
        b->setObjectName(QString::fromLatin1(name));
        b->setRange(min, max);
        b->setSingleStep(step);
        b->setDecimals(decimals);
        b->setSuffix(suffix);
        b->setValue(st.value(QStringLiteral("stripSilence/") + name, def).toDouble());
        return b;
    };
    QDoubleSpinBox* threshold = spin("threshold", -96, 0, -48, 1, 1, tr(" dBFS"));
    QDoubleSpinBox* shortest = spin("minSilence", 0, 10, 0.25, 0.05, 3, tr(" s"));
    QDoubleSpinBox* before = spin("padBefore", 0, 2, 0.01, 0.005, 3, tr(" s"));
    QDoubleSpinBox* after = spin("padAfter", 0, 5, 0.05, 0.01, 3, tr(" s"));
    auto* linked = new QCheckBox(tr("Linked video too"), &dlg);
    linked->setObjectName(QStringLiteral("linked"));
    linked->setChecked(st.value(QStringLiteral("stripSilence/linked"), true).toBool());
    form->addRow(tr("Threshold:"), threshold);
    form->addRow(tr("Shortest silence:"), shortest);
    form->addRow(tr("Pad before:"), before);
    form->addRow(tr("Pad after:"), after);
    form->addRow(QString(), linked);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;
    st.setValue(QStringLiteral("stripSilence/threshold"), threshold->value());
    st.setValue(QStringLiteral("stripSilence/minSilence"), shortest->value());
    st.setValue(QStringLiteral("stripSilence/padBefore"), before->value());
    st.setValue(QStringLiteral("stripSilence/padAfter"), after->value());
    st.setValue(QStringLiteral("stripSilence/linked"), linked->isChecked());
    stripSilence(threshold->value(), shortest->value(), before->value(), after->value(), linked->isChecked());
}

bool MainWindow::setElasticMode(int mode) {
    const Clip* c = musicClip();
    if (!c || !elasticEffectOf(*c)) {
        state_->message(tr("Select a clip with elastic audio"));
        return false;
    }
    const Id id = c->id;
    const ElasticMode m = mode == 1 ? ElasticMode::General : mode == 2 ? ElasticMode::Varispeed : ElasticMode::Speech;
    return state_->apply(tr("Elastic Audio Mode"), [id, m](Project& p, Sequence& sq) { return edit::setElasticMode(p, sq, id, m); });
}

bool MainWindow::removeElasticAudio() {
    const Clip* c = musicClip();
    if (!c) {
        state_->message(tr("Select the audio clip"));
        return false;
    }
    const Id id = c->id;
    return state_->apply(tr("Remove Elastic Audio"), [id](Project& p, Sequence& sq) { return edit::removeElasticAudio(p, sq, id); });
}

bool MainWindow::addPitchEdit(const QString& label, const std::function<void(PitchEdit&)>& set) {
    const Clip* c = musicClip();
    const Sequence* s = state_->sequence();
    if (!c || !s) {
        state_->message(tr("Select the audio clip whose pitch to edit"));
        return false;
    }
    // The In/Out range where it meets the clip, else the clip; in the clip's source seconds as it plays.
    FrameTime a = c->start, b = c->end();
    if (s->inPoint >= 0 && s->outPoint >= s->inPoint && s->inPoint < c->end() && s->outPoint + 1 > c->start)
        a = std::max(a, s->inPoint), b = std::min(b, s->outPoint + 1);
    const double fps = s->fpsValue();
    PitchEdit e;
    e.start = clipSourceSeconds(*s, *c, double(a) / fps);
    e.end = clipSourceSeconds(*s, *c, double(b) / fps);
    set(e);
    std::vector<PitchEdit> edits;
    if (const Effect* fx = pitchContourOf(*c)) edits = pitchEditsFromString(fx->s("edits"));
    edits.push_back(e);
    const Id id = c->id;
    return state_->apply(label, [id, edits](Project& p, Sequence& sq) { return edit::setPitchEdits(p, sq, id, edits); });
}

bool MainWindow::clearPitchEdits() {
    const Clip* c = musicClip();
    if (!c) {
        state_->message(tr("Select the audio clip"));
        return false;
    }
    const Id id = c->id;
    return state_->apply(tr("Clear Pitch Edits"), [id](Project& p, Sequence& sq) { return edit::setPitchEdits(p, sq, id, {}); });
}

SpectralRepairDialog* MainWindow::spectralRepairDialog() {
    const Clip* c = musicClip();
    if (!c || !c->mediaId) {
        state_->message(tr("Select the audio clip to repair"));
        return nullptr;
    }
    auto* dlg = new SpectralRepairDialog(state_, c->id, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    return dlg;
}

void MainWindow::micBleedDialog() {
    const Sequence* s = state_->sequence();
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Remove Mic Bleed"));
    dlg.setObjectName(QStringLiteral("removeMicBleedDialog"));
    auto* form = new QFormLayout(&dlg);
    form->addRow(new QLabel(tr("For talk recorded with a mic on each speaker: each track dips while it is not its speaker's turn, "
                               "so the others' voices it picked up go quiet. Two people talking at once both stay up."),
                            &dlg));
    std::vector<QCheckBox*> boxes;
    for (size_t i = 0; i < s->audioTracks.size(); ++i) {
        const Track& t = s->audioTracks[i];
        auto* box = new QCheckBox(QStringLiteral("A%1 %2").arg(i + 1).arg(QString::fromStdString(t.name)), &dlg);
        box->setChecked(!t.muted && !t.clips.empty());
        box->setEnabled(!t.clips.empty());
        form->addRow(boxes.empty() ? tr("Mics:") : QString(), box);
        boxes.push_back(box);
    }
    auto* amount = new QDoubleSpinBox(&dlg);
    amount->setRange(-60, -3);
    amount->setValue(-24);
    amount->setSuffix(tr(" dB"));
    form->addRow(tr("Dip by:"), amount);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    std::vector<int> tracks;
    for (size_t i = 0; i < boxes.size(); ++i)
        if (boxes[i]->isChecked()) tracks.push_back(int(i));
    if (tracks.size() < 2) {
        state_->message(tr("Choose two mics or more"), 5000);
        return;
    }
    removeMicBleed(tracks, amount->value());
}

int MainWindow::removeLetterbox() {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    struct Job {
        Id clip;
        std::string path;
        double from, to;
    };
    std::vector<Job> jobs;
    const double fps = s->fpsValue();
    for (Id id : state_->selectedClips())
        for (const Track& t : s->videoTracks)
            for (const Clip& c : t.clips)
                if (c.id == id && c.mediaId)
                    if (const MediaItem* m = state_->project().findMedia(c.mediaId); m && m->kind == MediaKind::Video)
                        jobs.push_back({c.id, m->path, std::min(c.sourceAt(0), c.sourceAt(double(c.duration))) / fps,
                                        std::max(c.sourceAt(0), c.sourceAt(double(c.duration))) / fps});
    if (jobs.empty()) {
        state_->message(tr("Select the video clips with black bars to remove"));
        return 0;
    }
    std::vector<Bars> bars(jobs.size());
    if (!runWithProgress(this, state_, tr("Looking for black bars..."), [&](const auto& progress, const auto* cancel, std::string* e) {
            for (size_t i = 0; i < jobs.size(); ++i) {
                if (!detectBars(jobs[i].path, jobs[i].from, jobs[i].to, bars[i], e, 9, cancel)) return false;
                progress(double(i + 1) / double(jobs.size()));
            }
            return true;
        }))
        return 0;
    int changed = 0;
    state_->apply(tr("Remove Letterbox"), [&](Project& p, Sequence& sq) {
        edit::Result all = edit::Result::fail("");
        for (size_t i = 0; i < jobs.size(); ++i)
            if (bars[i].any() && edit::removeLetterbox(p, sq, jobs[i].clip, bars[i]).ok) ++changed, all = {};
        return all;
    });
    state_->message(changed ? tr("Cropped the black bars off %n clip(s)", "", changed) : tr("No black bars found round the pictures"), 5000);
    return changed;
}

Id MainWindow::newColorGroup(const QString& name) {
    const std::vector<Id> sel = state_->selectedClips();
    Id created = 0;
    std::string why;
    state_->apply(tr("New Colour Group"), [&](Project& p, Sequence& s) {
        const edit::Result r = edit::makeColorGroup(p, s, sel, name.toStdString(), &created);
        why = r.error;
        return r;
    });
    if (!created) state_->message(QString::fromStdString(why.empty() ? std::string("Select the video clips to group") : why), 4000);
    else if (const ColorGroup* g = state_->sequence() ? findColorGroup(*state_->sequence(), created) : nullptr)
        state_->message(tr("Made the colour group %1: its grades are in the Inspector").arg(QString::fromStdString(g->name)), 5000);
    return created;
}

bool MainWindow::addToColorGroup(Id group) {
    const std::vector<Id> sel = state_->selectedClips();
    return state_->edit(tr("Add to Colour Group"), [&](Project&, Sequence& s) { return edit::addToColorGroup(s, sel, group).ok; });
}

bool MainWindow::removeFromColorGroup() {
    const std::vector<Id> sel = state_->selectedClips();
    return state_->edit(tr("Remove from Colour Group"), [&](Project&, Sequence& s) { return edit::removeFromColorGroup(s, sel).ok; });
}

int MainWindow::groupShots(double sensitivity, bool scenes) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    // Describing and comparing the shots reads frames: done on a copy, then the grouping applied in one undo step.
    const auto project = std::make_shared<const Project>(state_->project());
    const Id seqId = s->id;
    GroupShotsOptions o;
    o.sensitivity = std::clamp(sensitivity, 0.0, 1.0);
    o.scenes = scenes;
    ShotGrouping plan;
    if (!runWithProgress(this, state_, tr("Describing each shot..."), [&, project](const auto& progress, const auto* cancel, std::string*) {
            const Sequence* sq = project->findSequence(seqId);
            if (!sq) return false;
            plan = planShotGroups(shotTraits(*project, *sq, {}, false, progress, cancel), o, keptShots(*sq), sq);
            return true;
        }))
        return 0;
    const int angles = int(plan.angles.size()), sceneCount = int(plan.scenes.size());
    if (!angles) {
        state_->message(tr("No shots to group: every picture clip is in a group made by hand or a locked one"), 5000);
        return 0;
    }
    if (!state_->apply(tr("Group Shots"), [&](Project& p, Sequence& sq) { return edit::applyShotGrouping(p, sq, plan); }))
        return 0;  // (the reason shown)
    state_->message(tr("Grouped the shots into %n angle group(s)", "", angles) + (sceneCount ? tr(" in %n scene(s)", "", sceneCount) : QString()), 5000);
    if (clipStrip_ && angles) clipStrip_->setGroupsShown(true);
    return angles;
}

int MainWindow::queueTrimPasses(const QString& folder) {
    const Sequence* s = state_->sequence();
    if (!s || s->trimTargets.empty()) {
        state_->message(tr("Add a trim target first (the Trims panel)"), 5000);
        return 0;
    }
    if (!goOnWithNewer()) return 0;
    QDir().mkpath(folder);
    int queued = 0;
    for (const TrimTarget& t : s->trimTargets) {
        // HDR as 10-bit HEVC with HDR10+ (PQ) and adaptive HDR metadata, SDR as H.264 (render/Versions.h).
        const bool hdr = trimTargetSpace(*s, t.id).hdr();
        const ExportPreset* preset = findExportPreset(hdr ? "H.265 / HEVC 10-bit" : "H.264 - High Quality");
        if (!preset) continue;
        ExportSettings st = preset->settings;
        deliverTrimTarget(st, *s, t);
        QString name = QString::fromStdString(s->name + " - " + trimPassLabel(*s, t));
        name.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
        st.path = QDir(folder).filePath(name + "." + QString::fromStdString(preset->extension)).toStdString();
        queue_->add(name, QString::fromStdString(preset->name), state_->project(), s->id, st);
        ++queued;
    }
    if (queueDock_) queueDock_->show();
    state_->message(tr("%n trim pass(es) queued to render into %1", "", queued).arg(QDir::toNativeSeparators(folder)), 6000);
    return queued;
}

std::vector<Id> MainWindow::exportVersions(const std::vector<VersionShape>& shapes, const QString& folder, bool captions, double lufs,
                                           const QString& presetName, bool master, bool trims) {
    const Sequence* s = state_->sequence();
    if (!s || shapes.empty()) return {};
    trims = trims && !s->trimTargets.empty();
    if (!master && !trims) return {};
    const ExportPreset* preset = findExportPreset(presetName.toStdString());
    if (!preset) preset = findExportPreset("H.264 - High Quality");
    // Reframing reads every shot: done on a copy, then the versions added in one undo step.
    auto work = std::make_shared<Project>(state_->project());
    const Id source = s->id;
    std::vector<Id> ids;
    if (!runWithProgress(this, state_, tr("Finding the subject of each shot..."), [&, work](const auto& progress, const auto* cancel, std::string* e) {
            return makeVersionSequences(*work, source, shapes, ids, 1, [&](double f) { progress(f); }, cancel, e);
        }))
        return {};
    if (std::any_of(ids.begin(), ids.end(), [&](Id id) { return id != source; }))
        state_->edit(tr("Export Versions"), [&](Project& p, Sequence&) {
            p.sequences = work->sequences;
            p.media = work->media;
            p.nextId = std::max(p.nextId, work->nextId);
            return true;
        });
    QDir().mkpath(folder);
    for (Id id : ids) {
        const Sequence* v = state_->project().findSequence(id);
        if (!v) continue;
        if (master) {
            const ExportSettings st = versionSettings(*v, versionBase(preset), folder.toStdString(), captions, lufs);
            queue_->add(QString::fromStdString(v->name), preset ? QString::fromStdString(preset->name) : QString(), state_->project(), id, st);
        }
        // (each trim pass of it: the reframed copy keeps the cut's targets and trims)
        for (const TrimTarget& t : trims ? v->trimTargets : std::vector<TrimTarget>{}) {
            const ExportPreset* use = trimTargetSpace(*v, t.id).hdr() ? hdrPassPreset(preset) : preset;
            const ExportSettings st = versionSettings(*v, versionBase(use), folder.toStdString(), captions, lufs, &t);
            queue_->add(QString::fromStdString(v->name + " - " + trimPassLabel(*v, t)), use ? QString::fromStdString(use->name) : QString(),
                        state_->project(), id, st);
        }
    }
    if (queueDock_) queueDock_->show();
    state_->setActiveSequence(source);
    state_->message(tr("%n version(s) queued to render into %1", "", int(ids.size())).arg(QDir::toNativeSeparators(folder)), 6000);
    return ids;
}

void MainWindow::exportVersionsDialog() {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return;
    }
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("exportVersionsDialog"));
    dlg.setWindowTitle(tr("Export Versions"));
    auto* form = new QFormLayout(&dlg);
    form->addRow(new QLabel(tr("%1 in several shapes at once: each a copy reframed to follow its shots' subjects, then rendered.")
                                .arg(QString::fromStdString(s->name)),
                            &dlg));
    std::vector<std::pair<QCheckBox*, VersionShape>> boxes;
    const QStringList names = {tr("16:9 Landscape (YouTube)"), tr("9:16 Vertical (Shorts, Reels, TikTok)"), tr("4:5 Portrait (feeds)"), tr("1:1 Square")};
    const std::vector<VersionShape> shapes = standardVersionShapes();
    for (size_t i = 0; i < shapes.size(); ++i) {
        auto* box = new QCheckBox(names[int(i)], &dlg);
        box->setObjectName(QStringLiteral("version%1").arg(QString::fromStdString(shapes[i].label)));
        box->setChecked(i < 2);
        form->addRow(i == 0 ? tr("Shapes:") : QString(), box);
        boxes.push_back({box, shapes[i]});
    }
    auto* folder = new QLineEdit(&dlg);
    folder->setObjectName(QStringLiteral("versionsFolder"));
    QString start = appSettings().value(QStringLiteral("export/lastDirectory")).toString();
    if (start.isEmpty()) start = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    folder->setText(start);
    auto* browse = new QPushButton(tr("Choose…"), &dlg);
    connect(browse, &QPushButton::clicked, &dlg, [&] {
        const QString d = exportFolder(state_, &dlg, tr("Export Versions To"), folder->text());
        if (!d.isEmpty()) folder->setText(d);
    });
    auto* row = new QHBoxLayout;
    row->addWidget(folder, 1);
    row->addWidget(browse);
    form->addRow(tr("Folder:"), row);
    auto* captions = new QCheckBox(tr("Burn in captions"), &dlg);
    captions->setChecked(!s->captionTracks.empty());
    captions->setEnabled(!s->captionTracks.empty());
    form->addRow(QString(), captions);
    auto* loud = new QComboBox(&dlg);
    loud->addItem(tr("Streaming: -14 LUFS"), -14.0);
    loud->addItem(tr("Podcast: -16 LUFS"), -16.0);
    loud->addItem(tr("As mixed"), 0.0);
    form->addRow(tr("Loudness:"), loud);
    auto* format = new QComboBox(&dlg);
    for (const char* name : {"H.264 - High Quality", "H.265 / HEVC", "ProRes 422 HQ"})
        if (findExportPreset(name)) format->addItem(language::engine(name), QString::fromLatin1(name));
    form->addRow(tr("Format:"), format);
    // The grade: the master, and each trim pass (the Trims panel's targets) of every shape.
    auto* master = new QCheckBox(tr("Master"), &dlg);
    master->setObjectName(QStringLiteral("versionMaster"));
    master->setChecked(true);
    auto* passes = new QCheckBox(tr("Each trim target (%n pass(es); HDR as 10-bit HEVC when H.264 is chosen)", "", int(s->trimTargets.size())), &dlg);
    passes->setObjectName(QStringLiteral("versionTrims"));
    passes->setEnabled(!s->trimTargets.empty());
    passes->setChecked(false);
    form->addRow(tr("Grade:"), master);
    form->addRow(QString(), passes);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Queue Versions"));
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    std::vector<VersionShape> chosen;
    for (const auto& [box, shape] : boxes)
        if (box->isChecked()) chosen.push_back(shape);
    if (chosen.empty()) return;
    appSettings().setValue(QStringLiteral("export/lastDirectory"), folder->text());
    if (!master->isChecked() && !(passes->isEnabled() && passes->isChecked())) return;
    exportVersions(chosen, folder->text(), captions->isChecked(), loud->currentData().toDouble(), format->currentData().toString(),
                   master->isChecked(), passes->isEnabled() && passes->isChecked());
}

QString MainWindow::newRoomTonePath(const std::string& sequenceName) const {
    const QString project = state_->filePath();
    const QString folder = (project.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::MusicLocation) + QStringLiteral("/Montage")
                                              : QFileInfo(project).absolutePath()) +
                           QStringLiteral("/Room Tone");
    QDir().mkpath(folder);
    QString path;
    int n = 1;
    do path = folder + '/' + QString::fromStdString(sequenceName) + QStringLiteral(" Room Tone %1.wav").arg(n++);
    while (QFileInfo::exists(path));
    return path;
}

Id MainWindow::addLtcTrack() {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    const bool marked = s->inPoint >= 0 && s->outPoint >= s->inPoint;
    Rational rate;
    int per = 1;
    if (!ltcRateFor(s->fps, rate, per)) {
        state_->message(tr("LTC runs at 23.976, 24, 25, 29.97 or 30 frames a second (or twice that)"), 6000);
        return 0;
    }
    const FrameTime at = (marked ? s->inPoint : 0) / per * per, to = marked ? s->outPoint + 1 : s->duration();
    if (to <= at) {
        state_->message(tr("The sequence is empty"));
        return 0;
    }
    const Rational fps = s->fps;
    const std::string name = s->name;
    const QString project = state_->filePath();
    const QString folder = (project.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::MusicLocation) + QStringLiteral("/Montage")
                                              : QFileInfo(project).absolutePath()) +
                           QStringLiteral("/Timecode");
    QDir().mkpath(folder);
    QString path;
    int n = 1;
    QString base = QString::fromStdString(name);
    for (const QChar bad : QStringLiteral("/\\:*?\"<>|")) base.replace(bad, '_');
    do path = folder + '/' + base + QStringLiteral(" LTC %1.wav").arg(n++);
    while (QFileInfo::exists(path));
    std::string err;
    if (!writeSequenceLtc(path.toStdString(), fps, at, to, 48000, &err)) {
        state_->message(QString::fromStdString(err), 6000);
        return 0;
    }
    const std::vector<Id> media = state_->importFiles({path}, nullptr, QStringLiteral("Timecode"));
    if (media.empty()) return 0;
    Id made = 0;
    state_->edit(tr("Add LTC Track"), [&](Project& pr, Sequence& sq) {
        if (MediaItem* m = pr.findMedia(media[0])) {
            m->timecode = double(at) / sq.fpsValue();
            m->metadata["comment"] = "LTC of " + sq.name;
        }
        made = placeLtcTrack(pr, sq, media[0], at);
        return made != 0;
    });
    if (made) state_->message(tr("LTC from %1 on a new track, LTC, muted: unmute it to send the timecode out").arg(QString::fromStdString(formatTimecode(at, fps))), 6000);
    return made;
}

Id MainWindow::fillRoomTone(TrackRef track, FrameTime at, FrameTime to, Id source) {
    const Sequence* s = state_->sequence();
    const Track* t = s ? trackAt(*s, track) : nullptr;
    if (!t || track.kind != TrackKind::Audio) return 0;
    // The gap around `at`, and the clips either side of it.
    TrackGap gap;
    if (!gapAt(*s, track, at, gap)) {
        state_->message(tr("Room tone fills a gap: there is a clip here"));
        return 0;
    }
    const FrameTime from = to > 0 ? at : gap.start;  // a range as given, else the whole gap
    const FrameTime end = to > 0 ? std::min(to, gap.end) : gap.end;
    if (end <= from) {
        state_->message(tr("There is no gap to fill here"));
        return 0;
    }
    const Clip* before = gap.before ? edit::clipById(*s, gap.before) : nullptr;
    const Clip* after = gap.after ? edit::clipById(*s, gap.after) : nullptr;
    const Clip* learnFrom = source ? edit::clipById(*s, source) : (before ? before : after);
    if (!learnFrom) {
        state_->message(tr("Room tone is learned from a clip on the track: there is none"));
        return 0;
    }
    const Project p = state_->project();
    const Sequence seq = *s;
    const Clip clip = *learnFrom;
    RoomToneProfile prof;
    if (!runWithProgress(this, state_, tr("Learning the room tone..."), [&](const auto&, const auto*, std::string* e) {
            return clipRoomTone(p, seq, clip, prof, e);
        }))
        return 0;
    const int64_t samples = int64_t(std::llround(double(end - from) / seq.fpsValue() * prof.sampleRate));
    const std::vector<float> tone = synthesizeRoomTone(prof, samples, uint32_t(from + 1));
    const QString path = newRoomTonePath(seq.name);
    std::string err;
    if (!writeStereoWav(path.toStdString(), tone, prof.sampleRate, &err)) {
        state_->message(QString::fromStdString(err), 6000);
        return 0;
    }
    const std::vector<Id> media = state_->importFiles({path}, nullptr, QStringLiteral("Room Tone"));
    if (media.empty()) return 0;
    Id made = 0;
    state_->edit(tr("Fill with Room Tone"), [&](Project& pr, Sequence& sq) {
        if (!edit::placeMedia(pr, sq, media[0], from, 0, -1, {TrackKind::Video, 0}, track, false).ok) return false;
        if (const Track* tr = trackAt(sq, track))
            for (const Clip& c : tr->clips)
                if (c.start == from && c.mediaId == media[0]) made = c.id;
        return made != 0;
    });
    if (made) state_->message(tr("Filled %1 with room tone learned from %2").arg(QString::fromStdString(formatTimecode(end - from, seq.fps)),
                                                                                  QString::fromStdString(clip.name)),
                              5000);
    return made;
}

int MainWindow::deleteGaps(bool leading) {
    int closed = 0;
    FrameTime frames = 0;
    if (!state_->apply(tr("Delete Gaps"), [&](Project& p, Sequence& s) { return edit::deleteGaps(p, s, leading, &closed, &frames); }))
        return 0;
    const Sequence* s = state_->sequence();
    state_->message(tr("Closed %n gap(s), %1 in all", "", closed).arg(QString::fromStdString(formatTimecode(frames, s->fps))), 5000);
    return closed;
}

QString MainWindow::exportForReview(const QString& folder, const ReviewExportOptions& options) {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return {};
    }
    QDir().mkpath(folder);
    const ReviewPackage pkg = reviewPackage(*s, folder.toStdString(), options);
    std::string err;
    if (!writeReviewPage(pkg, &err)) {
        state_->message(QString::fromStdString(err), 6000);
        return {};
    }
    queue_->add(QString::fromStdString(s->name) + tr(" - Review"), tr("Review copy"), state_->project(), s->id, pkg.settings);
    if (queueDock_) queueDock_->show();
    const QString page = QString::fromStdString(pkg.pagePath);
    const QString compare = pkg.page.previous ? tr(" (it compares with version %1)").arg(pkg.page.previous->version) : QString();
    state_->message(tr("Review copy queued; send it with %1%2. The notes saved from the page come back with File › Import Review Notes.")
                        .arg(QFileInfo(page).fileName(), compare),
                    8000);
    return page;
}

void MainWindow::exportForReviewDialog() {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return;
    }
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("exportForReviewDialog"));
    dlg.setWindowTitle(tr("Export for Review"));
    auto* form = new QFormLayout(&dlg);
    auto* intro = new QLabel(tr("A review copy of %1 and a page that plays it in any browser, offline. Reviewers pause on a frame or "
                                "mark a range, type notes and save them as a file; import that file and each note becomes a marker.")
                                 .arg(QString::fromStdString(s->name)),
                             &dlg);
    intro->setWordWrap(true);
    form->addRow(intro);
    auto* folder = new QLineEdit(&dlg);
    folder->setObjectName(QStringLiteral("reviewFolder"));
    QString start = appSettings().value(QStringLiteral("export/lastDirectory")).toString();
    if (start.isEmpty()) start = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    folder->setText(start);
    auto* browse = new QPushButton(tr("Choose…"), &dlg);
    connect(browse, &QPushButton::clicked, &dlg, [&] {
        const QString d = exportFolder(state_, &dlg, tr("Export for Review To"), folder->text());
        if (!d.isEmpty()) folder->setText(d);
    });
    auto* row = new QHBoxLayout;
    row->addWidget(folder, 1);
    row->addWidget(browse);
    form->addRow(tr("Folder:"), row);
    auto* size = new QComboBox(&dlg);
    size->setObjectName(QStringLiteral("reviewSize"));
    size->addItem(tr("1080p"), 1080);
    size->addItem(tr("720p (smaller file)"), 720);
    size->addItem(tr("Sequence size (%1 x %2)").arg(s->width).arg(s->height), 0);
    form->addRow(tr("Size:"), size);
    auto* timecode = new QCheckBox(tr("Burn in timecode"), &dlg);
    timecode->setObjectName(QStringLiteral("reviewTimecode"));
    timecode->setChecked(true);
    form->addRow(QString(), timecode);
    auto* watermark = new QLineEdit(&dlg);
    watermark->setObjectName(QStringLiteral("reviewWatermark"));
    watermark->setPlaceholderText(tr("e.g. Review copy - not for broadcast"));
    form->addRow(tr("Watermark:"), watermark);
    auto* markers = new QCheckBox(tr("Show my markers on the page"), &dlg);
    markers->setObjectName(QStringLiteral("reviewMarkers"));
    markers->setChecked(!s->markers.empty());
    markers->setEnabled(!s->markers.empty());
    form->addRow(QString(), markers);
    const bool marked = s->inPoint >= 0 && s->outPoint > s->inPoint;
    auto* range = new QCheckBox(tr("Only In to Out"), &dlg);
    range->setObjectName(QStringLiteral("reviewRange"));
    range->setEnabled(marked);
    form->addRow(QString(), range);
    // Version: the next after the copies already in the folder, compared with the one before.
    auto* version = new QSpinBox(&dlg);
    version->setObjectName(QStringLiteral("reviewVersion"));
    version->setRange(1, 999);
    auto* compare = new QCheckBox(tr("The page compares it with the version before"), &dlg);
    compare->setObjectName(QStringLiteral("reviewCompare"));
    compare->setChecked(true);
    auto versionsHere = [s, folder] { return reviewVersions(*s, folder->text().toStdString()); };
    auto nextVersion = [version, versionsHere] {
        const std::vector<int> v = versionsHere();
        version->setValue(v.empty() ? 1 : v.back() + 1);
    };
    auto updateCompare = [compare, version, versionsHere] {
        const std::vector<int> v = versionsHere();
        compare->setEnabled(std::any_of(v.begin(), v.end(), [&](int x) { return x < version->value(); }));
    };
    nextVersion();
    updateCompare();
    connect(folder, &QLineEdit::textChanged, &dlg, [=] { nextVersion(); updateCompare(); });
    connect(version, &QSpinBox::valueChanged, &dlg, [=] { updateCompare(); });
    version->setToolTip(tr("A copy of this cut sent again is the next version (\"%1 - Review v2\"); the same number replaces that copy")
                            .arg(QString::fromStdString(s->name)));
    form->addRow(tr("Version:"), version);
    form->addRow(QString(), compare);
    auto* note = new QPlainTextEdit(&dlg);
    note->setObjectName(QStringLiteral("reviewNote"));
    note->setPlaceholderText(tr("A message for the reviewers (optional)"));
    note->setFixedHeight(note->fontMetrics().lineSpacing() * 4 + 12);
    form->addRow(tr("Message:"), note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Export"));
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    ReviewExportOptions o;
    o.maxHeight = size->currentData().toInt();
    o.timecode = timecode->isChecked();
    o.watermark = watermark->text().trimmed().toStdString();
    o.markers = markers->isChecked();
    o.note = note->toPlainText().trimmed().toStdString();
    o.version = version->value();
    o.compare = compare->isChecked();
    if (range->isChecked() && marked) {
        o.in = s->inPoint;
        o.out = s->outPoint + 1;
    }
    appSettings().setValue(QStringLiteral("export/lastDirectory"), folder->text());
    exportForReview(folder->text(), o);
}

QString MainWindow::exportDcpTo(const QString& parent, const DcpSettings& settings, QStringList* problems) {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return {};
    }
    // A background job, made from a copy off the UI thread (a feature takes a while: every frame is compressed to
    // JPEG 2000) and then checked as a server would. Its dialog can be closed: it goes on in the jobs list.
    const QJsonObject input{{"sequence", QString::number(qulonglong(s->id))}, {"parent", parent}, {"settings", dcpSettingsToJson(settings)}};
    const TaskOutcome made = dialogJobs_->run(state_, QStringLiteral("dcp"), tr("Making the DCP of %1...").arg(QString::fromStdString(s->name)), input, this);
    if (made.how == TaskOutcome::Background) return {};
    if (made.how != TaskOutcome::Done) {
        state_->message(made.how == TaskOutcome::Cancelled ? tr("DCP cancelled") : tr("No DCP: %1").arg(made.error), 8000);
        return {};
    }
    return dcpMade(made.result, problems);
}

QString MainWindow::dcpMade(const QJsonObject& made, QStringList* problems) {
    const DcpResult result = dcpResultFromJson(made);
    const QString folder = QString::fromStdString(result.folder);
    if (made.value("stopped").toBool()) {
        state_->message(tr("DCP %1 made; its check was stopped").arg(QString::fromStdString(result.name)), 8000);
        return folder;
    }
    QStringList found, advice;
    for (const QJsonValue& i : made.value("issues").toArray()) found << i.toString();
    for (const QJsonValue& i : made.value("advice").toArray()) advice << i.toString();
    if (const QString left = made.value("leftOut").toString(); !left.isEmpty()) found << left;
    if (result.overLoudnessLimit())
        found << tr("its sound is %1 Leq(M), over the %2 its kind is held to").arg(result.leqm, 0, 'f', 1).arg(result.leqmLimit, 0, 'f', 0);
    if (problems) *problems = found;
    if (!found.isEmpty())
        state_->message(tr("DCP %1 made, but the check found: %2").arg(QString::fromStdString(result.name), found.join("; ")), 12000);
    else if (!result.cinemaProfile && result.stereo && result.width > 2048)
        state_->message(tr("DCP %1 made in 4K 3D, outside DCI (which defines 3D at 2K): many cinema servers refuse it")
                            .arg(QString::fromStdString(result.name)),
                        12000);
    else if (!result.cinemaProfile)
        state_->message(tr("DCP %1 made, but this FFmpeg has no OpenJPEG, so the pictures are not in the DCI profile most cinema servers need")
                            .arg(QString::fromStdString(result.name)),
                        12000);
    else {
        // What else to know: the keys an encrypted one needs, and what Bv2.1 advises about its subtitles.
        QString more;
        if (result.encrypted) more += tr(" It is encrypted: make KDMs for the cinemas' servers with File › Make KDMs (its keys are kept in %1).")
                                          .arg(QDir::toNativeSeparators(QString::fromStdString(result.dkdm)));
        if (!advice.isEmpty())
            more += tr(" Advice: %1").arg(advice.front()) + (advice.size() > 1 ? tr(" (and %n more)", nullptr, int(advice.size() - 1)) : QString());
        state_->message(tr("DCP %1 made and checked (%2 fps, %3 x %4, %5 channels): copy the folder to a drive for the cinema.")
                                .arg(QString::fromStdString(result.name))
                                .arg(result.fps)
                                .arg(result.width)
                                .arg(result.height)
                                .arg(result.channels) +
                            more,
                        15000);
    }
    lastDcp_ = result;
    return folder;
}

QString MainWindow::exportImfTo(const QString& parent, const ImfSettings& settings, QStringList* problems) {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return {};
    }
    // A background job, made from a copy off the UI thread, then checked there too (every frame is compressed, every
    // file read back). Its dialog can be closed: it goes on in the jobs list.
    const QJsonObject input{{"sequence", QString::number(qulonglong(s->id))}, {"parent", parent}, {"settings", imfSettingsToJson(settings)}};
    const TaskOutcome made =
        dialogJobs_->run(state_, QStringLiteral("imf"), tr("Making the IMF master of %1...").arg(QString::fromStdString(s->name)), input, this);
    if (made.how == TaskOutcome::Background) return {};
    if (made.how != TaskOutcome::Done) {
        state_->message(made.how == TaskOutcome::Cancelled ? tr("IMF master cancelled") : tr("No IMF master: %1").arg(made.error), 8000);
        return {};
    }
    return imfMade(made.result, problems);
}

QString MainWindow::imfMade(const QJsonObject& made, QStringList* problems) {
    const ImfResult result = imfResultFromJson(made);
    const QString folder = QString::fromStdString(result.folder);
    const QString name = QFileInfo(folder).fileName();
    if (made.value("stopped").toBool()) {
        state_->message(tr("IMF master %1 made; its check was stopped").arg(name), 8000);
        return folder;
    }
    QStringList found;
    for (const QJsonValue& i : made.value("issues").toArray()) found << i.toString();
    if (const QString left = made.value("leftOut").toString(); !left.isEmpty()) found << left;
    if (problems) *problems = found;
    if (!found.isEmpty())
        state_->message(tr("IMF master %1 made, but the check found: %2").arg(name, found.join("; ")), 12000);
    else {
        // What else to know: what the check advises (for a DPP master, what the DPP's own checks may still ask for).
        QString more;
        const QJsonArray advice = made.value("advice").toArray();
        if (!advice.isEmpty())
            more = tr(" Advice: %1").arg(advice.first().toString()) + (advice.size() > 1 ? tr(" (and %n more)", nullptr, int(advice.size() - 1)) : QString());
        if (result.leftEventTracks > 0)
            more += tr(" %n events track(s) of the earlier package end before this one does and were left out.", nullptr, result.leftEventTracks);
        state_->message(tr("IMF master %1 made and checked (%2 x %3, %4-bit %5, %6 channels)")
                                .arg(name)
                                .arg(result.width)
                                .arg(result.height)
                                .arg(result.bits)
                                .arg(QString::fromStdString(result.colour))
                                .arg(result.channels) +
                            more,
                        15000);
    }
    return folder;
}

bool MainWindow::exportAdmTo(const QString& path, const AdmSettings& settings, AdmResult* resultOut) {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return false;
    }
    // Mixed from a copy, off the UI thread.
    const Project project = state_->project();
    const Sequence seq = *s;
    QProgressDialog progress(tr("Making the immersive master of %1...").arg(QString::fromStdString(seq.name)), tr("Cancel"), 0, 1000, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(400);
    std::atomic<int> done{0};
    std::atomic<bool> cancel{false};
    connect(&progress, &QProgressDialog::canceled, this, [&cancel] { cancel = true; });
    AdmResult result;
    std::string err;
    QString note;  // (soundLeftOutNote)
    QFutureWatcher<bool> watcher;
    QEventLoop loop;
    connect(&watcher, &QFutureWatcher<bool>::finished, &loop, &QEventLoop::quit);
    QTimer tick;
    connect(&tick, &QTimer::timeout, this, [&] { progress.setValue(done.load()); });
    tick.start(100);
    watcher.setFuture(QtConcurrent::run(longWork(), [&] {
        const UnreadFootage watch;
        const bool made = exportAdmBwf(project, seq, settings, path.toStdString(), &result, [&](double f) {
            done = int(f * 1000);
            return !cancel.load();
        }, &err);
        note = soundLeftOutNote(watch);
        return made;
    }));
    if (!watcher.isFinished()) loop.exec();
    tick.stop();
    progress.close();
    if (!watcher.result()) {
        state_->message(cancel ? tr("Immersive master cancelled") : tr("No immersive master: %1").arg(QString::fromStdString(err)), 8000);
        return false;
    }
    if (resultOut) *resultOut = result;
    state_->message(tr("Immersive master %1 written: a %2 bed and %n object(s)", "", result.objects)
                            .arg(QFileInfo(path).fileName(), QString::fromStdString(seq.audioLayout)) +
                        (note.isEmpty() ? QString() : QStringLiteral("  ·  ") + note),
                    note.isEmpty() ? 10000 : 20000);
    return true;
}

void MainWindow::exportAdmDialog() {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return;
    }
    if (!immersiveLayout(s->audioLayout) && layoutChannels(s->audioLayout) <= 2 && admObjectTracks(*s).empty() &&
        QMessageBox::question(this, tr("Export Immersive Master"),
                              tr("%1 is mixed in stereo. Set an immersive layout (Sequence Settings) and mark tracks as audio "
                                 "objects (right-click their panners) to make an immersive master.\n\nExport the stereo bed anyway?")
                                  .arg(QString::fromStdString(s->name))) != QMessageBox::Yes)
        return;
    const QString path = exportFileName(state_, this, tr("Export Immersive Master (ADM BWF)"),
                                        QString::fromStdString(s->name) + QStringLiteral(".wav"), tr("ADM BWF (*.wav)"));
    if (path.isEmpty()) return;
    AdmSettings st;
    st.title = s->name;
    st.inOut = s->inPoint >= 0 && s->outPoint >= s->inPoint;
    exportAdmTo(QFileInfo(path).suffix().isEmpty() ? path + QStringLiteral(".wav") : path, st);
}

bool MainWindow::exportIamfTo(const QString& path, const IamfSettings& settings, IamfResult* resultOut) {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return false;
    }
    // Mixed from a copy, off the UI thread.
    const Project project = state_->project();
    const Sequence seq = *s;
    QProgressDialog progress(tr("Writing the immersive audio of %1...").arg(QString::fromStdString(seq.name)), tr("Cancel"), 0, 1000, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(400);
    std::atomic<int> done{0};
    std::atomic<bool> cancel{false};
    connect(&progress, &QProgressDialog::canceled, this, [&cancel] { cancel = true; });
    IamfResult result;
    std::string err;
    QString note;  // (soundLeftOutNote)
    QFutureWatcher<bool> watcher;
    QEventLoop loop;
    connect(&watcher, &QFutureWatcher<bool>::finished, &loop, &QEventLoop::quit);
    QTimer tick;
    connect(&tick, &QTimer::timeout, this, [&] { progress.setValue(done.load()); });
    tick.start(100);
    watcher.setFuture(QtConcurrent::run(longWork(), [&] {
        const UnreadFootage watch;
        const bool made = exportIamf(project, seq, settings, path.toStdString(), &result, [&](double f) {
            done = int(f * 1000);
            return !cancel.load();
        }, &err);
        note = soundLeftOutNote(watch);
        return made;
    }));
    if (!watcher.isFinished()) loop.exec();
    tick.stop();
    progress.close();
    if (!watcher.result()) {
        state_->message(cancel ? tr("IAMF export cancelled") : tr("No IAMF file: %1").arg(QString::fromStdString(err)), 8000);
        return false;
    }
    if (resultOut) *resultOut = result;
    const QString loud = result.loudness.empty() ? QString()
                                                 : tr(", %1 LUFS").arg(result.loudness.front().integrated, 0, 'f', 1);
    state_->message(tr("IAMF %1 written: %2 in %n substream(s)%3", "", result.substreams)
                            .arg(QFileInfo(path).fileName(), QString::fromStdString(result.layout), loud) +
                        (note.isEmpty() ? QString() : QStringLiteral("  ·  ") + note),
                    note.isEmpty() ? 10000 : 20000);
    state_->noteMediaFileWritten(path);
    return true;
}

void MainWindow::exportIamfDialog() {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return;
    }
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Export Immersive Audio (IAMF)"));
    dlg.setObjectName(QStringLiteral("exportIamfDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* about = new QLabel(tr("%1 is mixed in %2: its sound is written in that layout (objects rendered into it), with its "
                                "loudness measured, for YouTube and players that take IAMF.")
                                 .arg(QString::fromStdString(s->name), QString::fromStdString(s->audioLayout)));
    about->setWordWrap(true);
    form->addRow(about);
    auto* codec = new QComboBox;
    codec->addItem(tr("FLAC (lossless)"), QStringLiteral("flac"));
    codec->addItem(tr("PCM, 24-bit"), QStringLiteral("lpcm"));
    if (avcodec_find_encoder_by_name("libopus") || avcodec_find_encoder(AV_CODEC_ID_OPUS)) codec->addItem(tr("Opus"), QStringLiteral("opus"));
    if (avcodec_find_encoder(AV_CODEC_ID_AAC)) codec->addItem(tr("AAC"), QStringLiteral("aac"));
    codec->setObjectName(QStringLiteral("iamfCodec"));
    form->addRow(tr("Codec:"), codec);
    auto* bitrate = new QSpinBox;
    bitrate->setObjectName(QStringLiteral("iamfBitrate"));
    bitrate->setRange(16, 320);
    bitrate->setSuffix(tr(" kb/s a channel"));
    auto syncBitrate = [codec, bitrate] {
        const QString c = codec->currentData().toString();
        bitrate->setEnabled(c == QLatin1String("opus") || c == QLatin1String("aac"));
        bitrate->setValue(c == QLatin1String("aac") ? 96 : 64);
    };
    syncBitrate();
    connect(codec, &QComboBox::currentIndexChanged, &dlg, syncBitrate);
    form->addRow(tr("Bitrate:"), bitrate);
    // A bed's lower layers, each a layout a player with fewer speakers plays.
    std::vector<QCheckBox*> layerBoxes;
    auto* layerRow = new QHBoxLayout;
    for (const char* name : {"stereo", "3.1.2", "5.1", "5.1.2", "5.1.4", "7.1", "7.1.2"}) {
        if (ambisonicOrder(s->audioLayout) > 0 || !iamfLayersValid({name}, s->audioLayout)) continue;
        auto* box = new QCheckBox(QString::fromLatin1(name));
        box->setObjectName(QStringLiteral("iamfLayer_") + QString::fromLatin1(name));
        layerBoxes.push_back(box);
        layerRow->addWidget(box);
    }
    auto* demix = new QComboBox;
    demix->setObjectName(QStringLiteral("iamfDemixMode"));
    demix->addItem(tr("Surrounds at full level"), 0);
    demix->addItem(tr("Surrounds at -3 dB"), 1);
    demix->addItem(tr("Surrounds at -1.25 dB"), 2);
    demix->addItem(tr("Surrounds at full level, overhead weighted"), 4);
    demix->addItem(tr("Surrounds at -3 dB, overhead weighted"), 5);
    demix->addItem(tr("Surrounds at -1.25 dB, overhead weighted"), 6);
    if (!layerBoxes.empty()) {
        layerRow->addStretch();
        form->addRow(tr("Layers below:"), layerRow);
        form->addRow(tr("Downmix:"), demix);
    } else {
        delete layerRow;
        demix->hide();
    }
    auto* picture = new QCheckBox(tr("The picture in the same MP4"));
    picture->setObjectName(QStringLiteral("iamfPicture"));
    auto* videoCodec = new QComboBox;
    videoCodec->setObjectName(QStringLiteral("iamfVideoCodec"));
    videoCodec->addItem(tr("H.264"), QStringLiteral("libx264"));
    if (avcodec_find_encoder_by_name("libx265")) videoCodec->addItem(tr("HEVC"), QStringLiteral("libx265"));
    if (avcodec_find_encoder_by_name("libsvtav1")) videoCodec->addItem(tr("AV1"), QStringLiteral("libsvtav1"));
    if (avcodec_find_encoder_by_name("libvpx-vp9")) videoCodec->addItem(tr("VP9"), QStringLiteral("libvpx-vp9"));
    videoCodec->setEnabled(false);
    connect(picture, &QCheckBox::toggled, videoCodec, &QWidget::setEnabled);
    form->addRow(picture);
    form->addRow(tr("Picture codec:"), videoCodec);
    auto* binaural = new QCheckBox(tr("Binaural on headphones"));
    binaural->setChecked(true);
    form->addRow(binaural);
    auto* inOut = new QCheckBox(tr("In to Out only"));
    inOut->setChecked(s->inPoint >= 0 && s->outPoint >= s->inPoint);
    inOut->setEnabled(inOut->isChecked());
    form->addRow(inOut);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    IamfSettings st;
    for (QCheckBox* box : layerBoxes)
        if (box->isChecked()) st.layers.push_back(box->text().toStdString());
    if (std::string why; !st.layers.empty() && !iamfLayersValid(st.layers, s->audioLayout, &why)) {
        state_->message(tr("No IAMF file: %1").arg(QString::fromStdString(why)), 8000);
        return;
    }
    st.demixMode = demix->currentData().toInt();
    st.picture = picture->isChecked();
    if (st.picture) {
        const ExportPreset* pr = findExportPreset("H.264 - High Quality");
        if (pr) st.video = pr->settings;
        st.video.videoCodec = videoCodec->currentData().toString().toStdString();
    }
    const QString path = exportFileName(state_, this, tr("Export Immersive Audio (IAMF)"), QString::fromStdString(s->name) + QStringLiteral(".mp4"),
                                        st.picture ? tr("IAMF in MP4 (*.mp4)") : tr("IAMF in MP4 (*.mp4 *.m4a);;IAMF stream (*.iamf)"));
    if (path.isEmpty()) return;
    st.codec = codec->currentData().toString().toStdString();
    st.bitrate = bitrate->value() * 1000;
    st.binaural = binaural->isChecked();
    st.inOut = inOut->isChecked();
    st.title = s->name;
    exportIamfTo(QFileInfo(path).suffix().isEmpty() ? path + QStringLiteral(".mp4") : path, st);
}

void MainWindow::exportStreamingDialog() {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return;
    }
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Export Streaming Package"));
    dlg.setObjectName(QStringLiteral("exportStreamingDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* about = new QLabel(tr("The sequence rendered once and encoded as a ladder of renditions, packaged as CMAF (or MPEG-TS) for "
                                "HLS and DASH: the mix and the other audio streams, each caption track, chapters, and ad-break markers "
                                "as SCTE 35 cues. Live packages are made from a recording: File › Capture."));
    about->setWordWrap(true);
    form->addRow(about);
    const ColorSpace* cs = findColorSpace(s->colorSpace);
    const bool hdr = cs && cs->hdr();
    auto* codec = new QComboBox;
    codec->setObjectName(QStringLiteral("streamingCodec"));
    codec->addItem(tr("H.264"), QStringLiteral("libx264"));
    if (avcodec_find_encoder_by_name("libx265")) codec->addItem(tr("HEVC"), QStringLiteral("libx265"));
    if (avcodec_find_encoder_by_name("libsvtav1")) codec->addItem(tr("AV1"), QStringLiteral("libsvtav1"));
    if (hdr && codec->count() > 1) codec->setCurrentIndex(1);
    form->addRow(tr("Codec:"), codec);
    auto* ladder = new QListWidget;
    ladder->setObjectName(QStringLiteral("streamingLadder"));
    auto fillLadder = [ladder, codec, s, hdr] {
        ladder->clear();
        for (const StreamingRung& r : defaultLadder(s->width, s->height, codec->currentData().toString().toStdString(), hdr)) {
            auto* item = new QListWidgetItem(tr("%1 × %2, %3 Mb/s").arg(r.width).arg(r.height).arg(double(r.bitrate) / 1e6, 0, 'f', 1));
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(Qt::Checked);
            item->setData(Qt::UserRole, QVariantList{r.width, r.height, qlonglong(r.bitrate)});
            ladder->addItem(item);
        }
    };
    fillLadder();
    connect(codec, &QComboBox::currentIndexChanged, &dlg, fillLadder);
    form->addRow(tr("Ladder:"), ladder);
    auto* seconds = new QDoubleSpinBox;
    seconds->setObjectName(QStringLiteral("streamingSegment"));
    seconds->setRange(2, 6);
    seconds->setValue(4);
    seconds->setSuffix(tr(" s"));
    form->addRow(tr("Segments:"), seconds);
    auto* cutAligned = new QCheckBox(tr("End segments at cuts"));
    form->addRow(cutAligned);
    // Each rung's rate set per shot from a trial at several qualities, scored by VMAF: to a score, or filling the rate.
    auto* perShot = new QCheckBox(tr("Set each rung's rate per shot"));
    perShot->setObjectName(QStringLiteral("streamingPerShot"));
    auto* target = new QDoubleSpinBox;
    target->setObjectName(QStringLiteral("streamingVmafTarget"));
    target->setRange(0, 100);
    target->setDecimals(1);
    target->setValue(93);
    target->setSpecialValueText(tr("Fill the rung's rate"));
    target->setPrefix(tr("VMAF "));
    target->setToolTip(tr("Each shot gets the quality that reaches this VMAF for the fewest bits, the rung's rate its cap; at 0, the "
                          "rung's rate spread over the shots for the most VMAF. The package gets ladder.csv, each shot's rate and score."));
    perShot->setToolTip(tr("Each shot (between cuts and marked shot changes, or scene changes where there are none; a second at the "
                           "least) starts a segment and is first encoded at several qualities on each rung, then scored by VMAF at "
                           "the size it is shown at: longer to make"));
    // The size every rung is scored at, and the best quality a shot may be given.
    auto* displaySize = new QComboBox;
    displaySize->setObjectName(QStringLiteral("streamingDisplaySize"));
    displaySize->addItem(tr("Scored at the largest rung's size"), QSize());
    for (const QSize& z : {QSize(1280, 720), QSize(1920, 1080), QSize(3840, 2160)})
        displaySize->addItem(tr("Scored at %1 × %2").arg(z.width()).arg(z.height()), z);
    displaySize->setToolTip(tr("Every rung's pictures are scaled to this size and scored against the render at it, so one VMAF target is "
                           "one quality on every rung"));
    auto* lowestCrf = new QDoubleSpinBox;
    lowestCrf->setObjectName(QStringLiteral("streamingCrfFloor"));
    lowestCrf->setRange(1, 40);
    lowestCrf->setDecimals(0);
    lowestCrf->setValue(18);
    lowestCrf->setPrefix(tr("Lowest CRF "));
    lowestCrf->setToolTip(tr("The best quality a shot may be given (H.264 and HEVC; AV1's is two more): a shot that would need more "
                         "stops there, and ladder.csv says so"));
    const bool vmaf = vmafAvailable() && !(hdr && vmafModelFor([&] {
                                                     QualityPicture q;
                                                     q.width = s->width, q.height = s->height, q.transfer = cs->transfer == Transfer::Pq ? "pq" : "hlg";
                                                     return q;
                                                 }(), CompareOptions{}).empty());
    perShot->setEnabled(vmaf);
    if (!vmaf) perShot->setToolTip(tr("Needs VMAF (libvmaf %1), and for HDR an HDR VMAF model").arg(QString::fromStdString(vmafVersion())));
    target->setEnabled(false), displaySize->setEnabled(false), lowestCrf->setEnabled(false);
    connect(perShot, &QCheckBox::toggled, target, &QWidget::setEnabled);
    connect(perShot, &QCheckBox::toggled, displaySize, &QWidget::setEnabled);
    connect(perShot, &QCheckBox::toggled, lowestCrf, &QWidget::setEnabled);
    auto* rates = new QHBoxLayout;
    rates->addWidget(perShot), rates->addWidget(target), rates->addStretch();
    form->addRow(tr("Rates:"), rates);
    auto* scoring = new QHBoxLayout;
    scoring->addWidget(displaySize), scoring->addWidget(lowestCrf), scoring->addStretch();
    form->addRow(QString(), scoring);
    auto* hls = new QCheckBox(tr("HLS"));
    auto* dash = new QCheckBox(tr("DASH"));
    hls->setChecked(true), dash->setChecked(true);
    auto* formats = new QHBoxLayout;
    formats->addWidget(hls), formats->addWidget(dash), formats->addStretch();
    form->addRow(tr("Formats:"), formats);
    auto* segmentFormat = new QComboBox;
    segmentFormat->setObjectName(QStringLiteral("streamingSegmentFormat"));
    segmentFormat->addItem(tr("CMAF"), QStringLiteral("cmaf"));
    segmentFormat->addItem(tr("MPEG-TS for HLS (CMAF for DASH)"), QStringLiteral("ts"));
    segmentFormat->setToolTip(tr("Transport stream segments for HLS players and CDNs that ask for them: H.264, with AAC, AC-3 or E-AC-3"));
    form->addRow(tr("Segment format:"), segmentFormat);
    auto* audio = new QComboBox;
    audio->setObjectName(QStringLiteral("streamingSound"));
    audio->addItem(tr("AAC"), QStringLiteral("aac"));
    audio->addItem(tr("Opus"), QStringLiteral("libopus"));
    if (avcodec_find_encoder_by_name("ac3")) audio->addItem(tr("AC-3 (to 5.1)"), QStringLiteral("ac3"));
    if (avcodec_find_encoder_by_name("eac3")) audio->addItem(tr("E-AC-3 (to 7.1)"), QStringLiteral("eac3"));
    audio->addItem(tr("No sound"), QStringLiteral("none"));
    audio->setToolTip(tr("AC-3 and E-AC-3 state the mix's loudness (dialnorm) and the sequence's downmix levels"));
    form->addRow(tr("Sound:"), audio);
    auto* cue = new QComboBox;
    cue->addItem(tr("splice_insert"), QStringLiteral("splice_insert"));
    cue->addItem(tr("time_signal with segmentation descriptors"), QStringLiteral("time_signal"));
    form->addRow(tr("Ad-break cues:"), cue);
    auto* inOut = new QCheckBox(tr("In to Out only"));
    inOut->setChecked(s->inPoint >= 0 && s->outPoint >= s->inPoint);
    inOut->setEnabled(inOut->isChecked());
    form->addRow(inOut);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    StreamingSettings st;
    for (int i = 0; i < ladder->count(); ++i) {
        const QListWidgetItem* item = ladder->item(i);
        if (item->checkState() != Qt::Checked) continue;
        const QVariantList v = item->data(Qt::UserRole).toList();
        st.rungs.push_back({v[0].toInt(), v[1].toInt(), v[2].toLongLong(), codec->currentData().toString().toStdString()});
    }
    if (st.rungs.empty() || (!hls->isChecked() && !dash->isChecked())) {
        state_->message(tr("Choose at least one rung and HLS or DASH"));
        return;
    }
    const QString folder = exportFolder(state_, this, tr("Folder for the streaming package"));
    if (folder.isEmpty()) return;
    QString sub = QString::fromStdString(s->name).trimmed();
    sub.replace(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|]")), QStringLiteral("_"));
    if (sub.isEmpty() || sub == "." || sub == "..") sub = QStringLiteral("Package");
    st.folder = QDir(folder).filePath(sub).toStdString();
    st.segmentSeconds = seconds->value();
    st.cutAligned = cutAligned->isChecked();
    st.hls = hls->isChecked(), st.dash = dash->isChecked();
    st.perShot = perShot->isChecked();
    st.vmafTarget = st.perShot ? target->value() : 0;
    if (st.perShot) {
        const QSize z = displaySize->currentData().toSize();
        st.displayWidth = z.isValid() ? z.width() : 0, st.displayHeight = z.isValid() ? z.height() : 0;
        st.crfFloor = lowestCrf->value();
    }
    st.audioCodec = audio->currentData().toString().toStdString();
    st.segmentFormat = segmentFormat->currentData().toString().toStdString();
    if (st.segmentFormat == "ts" && (st.audioCodec == "libopus" || codec->currentData().toString() != "libx264")) {
        state_->message(tr("MPEG-TS segments carry H.264, with AAC, AC-3 or E-AC-3"));
        return;
    }
    st.cueCommand = cue->currentData().toString().toStdString();
    if (inOut->isChecked()) st.in = s->inPoint, st.out = s->outPoint + 1;
    // From a copy, off the UI thread.
    const Project project = state_->project();
    const Sequence seq = *s;
    StreamingResult result;
    QString note;  // (soundLeftOutNote)
    const bool ok = runWithProgress(this, state_, tr("Packaging %1 for streaming…").arg(QString::fromStdString(seq.name)),
                                    [&](const auto& progress, const std::atomic<bool>* cancel, std::string* err) {
                                        const UnreadFootage watch;
                                        const bool made = exportStreamingPackage(project, seq, st, [&](double f, FrameTime) { progress(f); }, cancel, err, &result);
                                        note = soundLeftOutNote(watch);
                                        return made;
                                    });
    if (!ok) return;
    QString shots;
    if (!result.perShot.empty()) {
        // (each rung's mean rate and VMAF, set per shot)
        QStringList r;
        for (const StreamingRungShots& rs : result.perShot)
            r << tr("%1 %2 kb/s, VMAF %3").arg(QString::fromStdString(rs.rendition)).arg(double(rs.bitrate) / 1000, 0, 'f', 0).arg(rs.vmaf, 0, 'f', 1);
        shots = tr("; set per shot (ladder.csv): %1").arg(r.join(QStringLiteral(", ")));
    }
    state_->message(tr("Streaming package written in %1: %2 renditions, %3 segments%4")
                        .arg(QString::fromStdString(st.folder))
                        .arg(result.renditions.size())
                            .arg(result.segments.size())
                            .arg(shots) +
                        (note.isEmpty() ? QString() : QStringLiteral("  ·  ") + note),
                    note.isEmpty() ? 10000 : 20000);
}

void MainWindow::exportImfDialog() {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return;
    }
    if (!openJpegAvailable() && !exrAvailable()) {
        state_->message(tr("This build of Montage cannot make IMF masters: it was built without OpenJPEG 2.5 and OpenEXR"), 8000);
        return;
    }
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("exportImfDialog"));
    dlg.setWindowTitle(tr("Export IMF Master"));
    auto* form = new QFormLayout(&dlg);
    auto* intro = new QLabel(tr("An IMF (Interoperable Master Format) package of %1: a delivery master (Application #2E) as streaming services "
                                "and broadcasters ask for, JPEG 2000 pictures (lossless by default), or an archival master (Application #5), "
                                "the pictures in ACES; 24-bit sound with channel labels, checked when it is done.")
                                 .arg(QString::fromStdString(s->name)),
                             &dlg);
    intro->setWordWrap(true);
    form->addRow(intro);
    auto* title = new QLineEdit(&dlg);
    title->setObjectName(QStringLiteral("imfTitle"));
    const QString file = state_->filePath();
    title->setText(file.isEmpty() ? QString::fromStdString(s->name) : QFileInfo(file).completeBaseName());
    form->addRow(tr("Title:"), title);
    auto* kind = new QComboBox(&dlg);
    kind->setObjectName(QStringLiteral("imfKind"));
    // (ST 2067-3's kinds; Application DPP's own, RDD 59-1 Table 5, when that is the master)
    const std::vector<std::pair<QString, QString>> kinds{{tr("Feature"), "feature"},     {tr("Episode"), "episode"},
                                                         {tr("Short"), "short"},         {tr("Trailer"), "trailer"},
                                                         {tr("Teaser"), "teaser"},       {tr("Advertisement"), "advertisement"},
                                                         {tr("Promotion"), "promotion"}, {tr("Test"), "test"}};
    const std::vector<std::pair<QString, QString>> dppKinds{{tr("Programme"), "programme"},
                                                            {tr("Commercial"), "commercial"},
                                                            {tr("Sponsorship"), "sponsorship"},
                                                            {tr("Infomercial"), "infomercial"},
                                                            {tr("Presentation (continuity, announcements)"), "presentation_event"},
                                                            {tr("Promotion"), "promotion"},
                                                            {tr("Music video"), "music_video"}};
    for (const auto& [label, value] : kinds) kind->addItem(label, value);
    form->addRow(tr("Kind:"), kind);
    // Application #2E for delivery, or #5 for the archive: the pictures in ACES, with the output transform named.
    auto* application = new QComboBox(&dlg);
    application->setObjectName(QStringLiteral("imfApplication"));
    if (openJpegAvailable()) application->addItem(tr("Delivery master (Application #2E, JPEG 2000)"), 2);
    if (exrAvailable()) application->addItem(tr("Archival master (Application #5, ACES OpenEXR)"), 5);
    if (prores::encoderAvailable()) application->addItem(tr("ProRes master (Application ProRes, RDD 45)"), 45);
    if (prores::encoderAvailable()) {
        application->addItem(tr("Broadcast master (Application DPP (ProRes), RDD 59-1)"), 59);
        application->setItemData(application->count() - 1,
                                 tr("ProRes 422 HQ at 1920 x 1080 or 3840 x 2160, progressive, in Rec.709, Rec.2020 PQ or HLG (4444 in "
                                    "Rec.2020 PQ or HLG), as UK and North American broadcasters' IMF delivery specifications ask"),
                                 Qt::ToolTipRole);
    }
    form->addRow(tr("Master:"), application);
    // Application #2E's edition: ST 2067-21:2026 (8K, the markers as timed events), or the 2021 identification as before.
    auto* edition = new QComboBox(&dlg);
    edition->setObjectName(QStringLiteral("imfEdition"));
    edition->addItem(tr("ST 2067-21:2026"), 2026);
    edition->addItem(tr("ST 2067-21:2021 (as packages were before the 2026 edition)"), 2021);
    edition->setToolTip(tr("The 2026 edition takes 8K pictures and carries the markers; a supplemental keeps the earlier package's edition"));
    form->addRow(tr("Edition:"), edition);
    auto* events = new QCheckBox(tr("Markers as timed events (their names, comments and colours)"), &dlg);
    events->setObjectName(QStringLiteral("imfEvents"));
    events->setChecked(true);
    events->setToolTip(tr("Event-based metadata (SMPTE ST 2067-206) on a track of its own, read back as markers when the package is imported"));
    form->addRow(QString(), events);
    auto* eventsJson = new QCheckBox(tr("Markers document as JSON"), &dlg);
    eventsJson->setObjectName(QStringLiteral("imfEventsJson"));
    eventsJson->setToolTip(tr("The events document as JSON instead of XML; a supplemental keeps the earlier package's form"));
    form->addRow(QString(), eventsJson);
    connect(events, &QCheckBox::toggled, eventsJson, [events, eventsJson] { eventsJson->setEnabled(events->isEnabled() && events->isChecked()); });
    // Application ProRes: the profile (4:2:2 Y'CbCr, or 4:4:4 R'G'B').
    auto* proresProfile = new QComboBox(&dlg);
    proresProfile->setObjectName(QStringLiteral("imfProResProfile"));
    proresProfile->addItem(tr("422 HQ (4:2:2)"), "hq");
    proresProfile->addItem(tr("422 (4:2:2)"), "422");
    proresProfile->addItem(tr("422 LT (4:2:2)"), "lt");
    proresProfile->addItem(tr("4444 (4:4:4 RGB)"), "4444");
    proresProfile->addItem(tr("4444 XQ (4:4:4 RGB)"), "4444xq");
    proresProfile->setToolTip(tr("4:2:2 goes to 3840 x 2160 and 60 fps, in Rec.709, Rec.2020 PQ or HLG; 4:4:4 to 4096 x 3112 in any of the colours"));
    form->addRow(tr("ProRes:"), proresProfile);
    // Application ProRes: fields, 4:4:4's components and range.
    auto* fields = new QComboBox(&dlg);
    fields->setObjectName(QStringLiteral("imfFields"));
    fields->addItem(tr("Progressive"), QString());
    fields->addItem(tr("Interlaced, top field first"), "tff");
    fields->addItem(tr("Interlaced, bottom field first"), "bff");
    fields->setToolTip(tr("Each picture coded as two fields (4:2:2, to 1920 x 1080 at 25, 29.97 or 30 fps, Rec.709), as 1080i deliveries ask"));
    form->addRow(tr("Fields:"), fields);
    auto* ycbcr444 = new QCheckBox(tr("4:4:4 as Y'CbCr (to 1920 x 1080, Rec.709), not RGB"), &dlg);
    ycbcr444->setObjectName(QStringLiteral("imfYcbcr444"));
    form->addRow(QString(), ycbcr444);
    auto* fullRange = new QCheckBox(tr("Full range (QE.2: 0 to 1023, 4:4:4 RGB)"), &dlg);
    fullRange->setObjectName(QStringLiteral("imfFullRange"));
    form->addRow(QString(), fullRange);
    auto* graded = new QComboBox(&dlg);
    graded->setObjectName(QStringLiteral("imfGraded"));
    graded->addItem(tr("Graded"), true);
    graded->addItem(tr("Ungraded (the shots before the grade)"), false);
    form->addRow(tr("Grade:"), graded);
    auto* target = new QCheckBox(tr("Add the frame at the playhead as it is delivered, as a reference still"), &dlg);
    target->setObjectName(QStringLiteral("imfTargetFrame"));
    form->addRow(tr("Target frame:"), target);
    auto* size = new QComboBox(&dlg);
    size->setObjectName(QStringLiteral("imfSize"));
    size->addItem(tr("As the sequence (%1 x %2)").arg(s->width).arg(s->height), "sequence");
    size->addItem(tr("HD (1920 x 1080)"), "hd");
    size->addItem(tr("UHD (3840 x 2160)"), "uhd");
    size->addItem(tr("4K (4096 x 2160)"), "4k");
    size->addItem(tr("8K (7680 x 4320)"), "8k");
    form->addRow(tr("Picture:"), size);
    auto* colour = new QComboBox(&dlg);
    colour->setObjectName(QStringLiteral("imfColour"));
    colour->addItem(tr("Rec.709 (SDR)"), "rec709");
    colour->addItem(tr("P3-D65 PQ (HDR)"), "p3d65-pq");
    colour->addItem(tr("Rec.2020 PQ (HDR10)"), "rec2020-pq");
    colour->addItem(tr("Rec.2020 HLG"), "rec2020-hlg");
    colour->setCurrentIndex(colour->findData(QString::fromStdString(defaultImfColour(*s))));
    form->addRow(tr("Colour:"), colour);
    auto* bits = new QComboBox(&dlg);
    bits->setObjectName(QStringLiteral("imfBits"));
    bits->addItem(tr("Automatic (10-bit SDR, 12-bit HDR)"), 0);
    bits->addItem(tr("10-bit"), 10);
    bits->addItem(tr("12-bit"), 12);
    form->addRow(tr("Depth:"), bits);
    auto* coding = new QComboBox(&dlg);
    coding->setObjectName(QStringLiteral("imfCoding"));
    coding->addItem(tr("Lossless"), 0);
    if (htj2kAvailable()) coding->addItem(tr("Lossless, High-Throughput (HTJ2K)"), -1);
    for (int mbps : {800, 400, 200}) coding->addItem(tr("Lossy, %1 Mbit/s").arg(mbps), mbps);
    // (lossy HTJ2K: each frame's quantisation found so it fills its share of the rate)
    if (htj2kAvailable())
        for (int mbps : {800, 400, 200}) coding->addItem(tr("Lossy, High-Throughput (HTJ2K), %1 Mbit/s").arg(mbps), -mbps);
    form->addRow(tr("JPEG 2000:"), coding);
    // Sound versions: a row each, its language, what it is and the roles it hears.
    auto* sounds = new QTableWidget(0, 3, &dlg);
    sounds->setObjectName(QStringLiteral("imfSounds"));
    sounds->setHorizontalHeaderLabels({tr("Language"), tr("Version"), tr("Roles heard (empty: as it plays)")});
    sounds->horizontalHeader()->setStretchLastSection(true);
    sounds->verticalHeader()->hide();
    sounds->setMinimumHeight(110);
    auto addSound = [this, sounds](const QString& language, const QString& kind, const QString& roles) {
        const int row = sounds->rowCount();
        sounds->insertRow(row);
        sounds->setItem(row, 0, new QTableWidgetItem(language));
        auto* k = new QComboBox;
        k->addItem(tr("Programme (main or dubbed)"), "PRM");
        k->addItem(tr("Music and effects"), "ME");
        k->addItem(tr("Described (with the descriptions)"), "DV");
        k->setCurrentIndex(std::max(0, k->findData(kind)));
        sounds->setCellWidget(row, 1, k);
        sounds->setItem(row, 2, new QTableWidgetItem(roles));
    };
    addSound(QStringLiteral("en"), QStringLiteral("PRM"), QString());
    auto* addRow = new QPushButton(tr("Add Version"), &dlg);
    auto* removeRow = new QPushButton(tr("Remove"), &dlg);
    connect(addRow, &QPushButton::clicked, &dlg, [=] { addSound(QString(), QStringLiteral("PRM"), QString()); });
    connect(removeRow, &QPushButton::clicked, &dlg, [sounds] {
        if (sounds->rowCount() > 1) sounds->removeRow(sounds->currentRow() >= 0 ? sounds->currentRow() : sounds->rowCount() - 1);
    });
    auto* soundButtons = new QHBoxLayout;
    soundButtons->addWidget(addRow);
    soundButtons->addWidget(removeRow);
    soundButtons->addStretch(1);
    auto* soundBox = new QVBoxLayout;
    soundBox->addWidget(sounds);
    soundBox->addLayout(soundButtons);
    form->addRow(tr("Sound:"), soundBox);
    auto* immersive = new QCheckBox(tr("Immersive sound (IAB): the programme's beds and objects"), &dlg);
    immersive->setObjectName(QStringLiteral("imfImmersive"));
    immersive->setEnabled(!ambisonicLayout(s->audioLayout));
    immersive->setToolTip(ambisonicLayout(s->audioLayout) ? tr("An ambisonic mix has no beds or objects")
                                                          : tr("An IAB sequence (SMPTE ST 2067-201) beside the main sound, in the package's language"));
    form->addRow(QString(), immersive);
    // The same beds and objects as ADM: S-ADM in Metadata-Guided Audio (ST 2067-203), an ADM audio track file (ST 2067-204).
    auto* sadm = new QCheckBox(tr("Immersive sound as S-ADM (Metadata-Guided Audio)"), &dlg);
    sadm->setObjectName(QStringLiteral("imfSadm"));
    sadm->setEnabled(immersive->isEnabled());
    sadm->setToolTip(tr("An MGASADMSignalSequence (SMPTE ST 2067-203): the sound with an S-ADM frame (ITU-R BS.2125) each frame"));
    form->addRow(QString(), sadm);
    auto* adm = new QCheckBox(tr("Immersive sound as ADM audio"), &dlg);
    adm->setObjectName(QStringLiteral("imfAdm"));
    adm->setEnabled(immersive->isEnabled());
    adm->setToolTip(tr("An ADMAudioSequence (SMPTE ST 2067-204): the sound with its ADM description (ITU-R BS.2076), as a BW64 master holds it"));
    form->addRow(QString(), adm);
    // Each caption track as timed text: subtitles, captions for the deaf and hard of hearing, forced narrative, or left out.
    auto* texts = new QTableWidget(0, 3, &dlg);
    texts->setObjectName(QStringLiteral("imfTexts"));
    texts->setHorizontalHeaderLabels({tr("Caption track"), tr("As"), tr("Pictures")});
    texts->horizontalHeaderItem(2)->setToolTip(tr("As pictures drawn in the track's style (IMSC 1.1 Image profile), not text"));
    texts->horizontalHeader()->setStretchLastSection(true);
    texts->verticalHeader()->hide();
    for (const CaptionTrack& t : s->captionTracks) {
        if (t.name == kDescriptionTrackName) continue;
        const int row = texts->rowCount();
        texts->insertRow(row);
        auto* item = new QTableWidgetItem(QStringLiteral("%1 (%2)").arg(QString::fromStdString(t.name), QString::fromStdString(t.language)));
        item->setData(Qt::UserRole, qulonglong(t.id));
        item->setFlags(item->flags() & ~Qt::ItemIsEditable);
        texts->setItem(row, 0, item);
        auto* k = new QComboBox;
        k->addItem(tr("Subtitles"), "subtitles");
        k->addItem(tr("Captions (deaf and hard of hearing)"), "captions");
        k->addItem(tr("Forced narrative"), "forced");
        k->addItem(tr("Left out"), QString());
        if (t.captions.empty()) k->setCurrentIndex(k->count() - 1);  // (nothing to send)
        texts->setCellWidget(row, 1, k);
        auto* pictures = new QTableWidgetItem;
        pictures->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        pictures->setCheckState(Qt::Unchecked);
        texts->setItem(row, 2, pictures);
    }
    if (texts->rowCount()) {
        texts->setMinimumHeight(std::min(160, 40 + 28 * texts->rowCount()));
        form->addRow(tr("Text:"), texts);
    }
    // Segments: one, or reels or acts starting at the chapter markers.
    auto* segments = new QComboBox(&dlg);
    segments->setObjectName(QStringLiteral("imfSegments"));
    segments->addItem(tr("One"), false);
    segments->addItem(tr("At the chapter markers (reels or acts)"), true);
    segments->setToolTip(tr("Each chapter marker starts a segment named after it; a supplemental keeps the earlier package's segments"));
    form->addRow(tr("Segments:"), segments);
    // A supplemental package: only what changed since an earlier package, which it plays the rest of.
    auto* supplemental = new QCheckBox(tr("Supplemental package (only what changed since an earlier one)"), &dlg);
    supplemental->setObjectName(QStringLiteral("imfSupplemental"));
    form->addRow(QString(), supplemental);
    auto* earlier = new QLineEdit(&dlg);
    earlier->setObjectName(QStringLiteral("imfEarlier"));
    earlier->setPlaceholderText(tr("The earlier package's folder (the latest of the chain)"));
    auto* browseEarlier = new QPushButton(tr("Choose…"), &dlg);
    connect(browseEarlier, &QPushButton::clicked, &dlg, [&] {
        const QString d = QFileDialog::getExistingDirectory(&dlg, tr("The Earlier IMF Package"), earlier->text());
        if (!d.isEmpty()) earlier->setText(d);
    });
    auto* earlierRow = new QHBoxLayout;
    earlierRow->addWidget(earlier, 1);
    earlierRow->addWidget(browseEarlier);
    form->addRow(tr("Earlier package:"), earlierRow);
    auto* original = new QComboBox(&dlg);
    original->setObjectName(QStringLiteral("imfOriginal"));
    original->addItem(tr("None: the picture has not changed"), qulonglong(0));
    for (const Sequence& q : state_->project().sequences)
        if (q.id != s->id) original->addItem(QString::fromStdString(q.name), qulonglong(q.id));
    original->setToolTip(tr("The sequence the earlier package was mastered from, kept as it was: its cut is compared with this one "
                            "to find the pictures that changed"));
    form->addRow(tr("Mastered from:"), original);
    // ... or one of its segments replaced by its new version, the sequence holding the whole programme.
    auto* replace = new QSpinBox(&dlg);
    replace->setObjectName(QStringLiteral("imfReplaceSegment"));
    replace->setRange(0, 999);
    replace->setSpecialValueText(tr("None"));
    replace->setToolTip(tr("The segment of the earlier package this one replaces (1 the first): the sequence holds the whole programme "
                           "with the new version in its place; the other segments play the earlier package's files"));
    form->addRow(tr("Replace segment:"), replace);
    // (the ProRes choices made before Application DPP was chosen, given back when another master is)
    struct BeforeDpp {
        bool kept = false;
        int profile = 0, fields = 0;
        bool ycbcr444 = false, fullRange = false;
    };
    auto beforeDpp = std::make_shared<BeforeDpp>();
    auto syncSupplemental = [=] {
        for (QWidget* w : {static_cast<QWidget*>(earlier), static_cast<QWidget*>(browseEarlier), static_cast<QWidget*>(original),
                           static_cast<QWidget*>(replace)})
            w->setEnabled(supplemental->isChecked());
        // (a replaced segment is found by its place, and keeps the earlier package's segments)
        const bool replacing = supplemental->isChecked() && replace->value() > 0;
        original->setEnabled(supplemental->isChecked() && !replacing);
        segments->setEnabled(!replacing);
        // (a supplemental keeps the earlier picture's size, colour, depth and coding; an archival master's pictures are
        // ACES, uncoded)
        const bool aces = application->currentData().toInt() == 5;
        const bool dpp = application->currentData().toInt() == 59;
        const bool proresApp = application->currentData().toInt() == 45 || dpp;
        size->setEnabled(!supplemental->isChecked());
        colour->setEnabled(!supplemental->isChecked() && !aces);
        coding->setEnabled(!supplemental->isChecked() && !aces && !proresApp);
        // (Application DPP: 422 HQ at 10 bits or 4444 and 4444 XQ R'G'B' at 12, progressive, narrow range)
        // Application DPP takes HD or UHD and no P3-D65 PQ: the others greyed out while it is chosen.
        auto offer = [](QComboBox* box, const char* value, bool on) {
            if (auto* m = qobject_cast<QStandardItemModel*>(box->model()))
                if (QStandardItem* i = m->item(box->findData(QString::fromLatin1(value)))) i->setEnabled(on);
        };
        for (const char* v : {"sequence", "4k"}) offer(size, v, !dpp);
        // (8K: Application #2E to the 2026 edition only)
        const bool app2 = application->currentData().toInt() == 2;
        edition->setEnabled(app2 && !supplemental->isChecked());
        const bool eightK = app2 && (supplemental->isChecked() || edition->currentData().toInt() == 2026);
        offer(size, "8k", eightK);
        if (!eightK && size->currentData().toString() == "8k") size->setCurrentIndex(size->findData("uhd"));
        // (markers travel in every application; in #2E from the 2026 edition)
        events->setEnabled(!app2 || supplemental->isChecked() || edition->currentData().toInt() == 2026);
        eventsJson->setEnabled(events->isEnabled() && events->isChecked());
        offer(colour, "p3d65-pq", !dpp);
        offer(proresProfile, "422", !dpp);
        offer(proresProfile, "lt", !dpp);
        const bool enteringDpp = dpp && !beforeDpp->kept;
        if (enteringDpp) *beforeDpp = {true, proresProfile->currentIndex(), fields->currentIndex(), ycbcr444->isChecked(), fullRange->isChecked()};
        if (!dpp && beforeDpp->kept) {
            const BeforeDpp was = *beforeDpp;
            beforeDpp->kept = false;
            proresProfile->setCurrentIndex(was.profile);
            fields->setCurrentIndex(was.fields);
            ycbcr444->setChecked(was.ycbcr444);
            fullRange->setChecked(was.fullRange);
        }
        if (dpp) {
            if (colour->currentData().toString() == "p3d65-pq") colour->setCurrentIndex(colour->findData("rec2020-pq"));
            const QString chosen = proresProfile->currentData().toString();
            if (enteringDpp || (chosen != "hq" && chosen != "4444" && chosen != "4444xq")) proresProfile->setCurrentIndex(proresProfile->findData("hq"));
            fields->setCurrentIndex(0);
            ycbcr444->setChecked(false);
            fullRange->setChecked(false);
            if (size->currentData().toString() != "hd" && size->currentData().toString() != "uhd")
                size->setCurrentIndex(size->findData(s->width > 1920 || s->height > 1080 ? "uhd" : "hd"));
        }
        proresProfile->setEnabled(!supplemental->isChecked() && proresApp);
        const bool fourFourFour = prores::fourFourFour(prores::profileOf(proresProfile->currentData().toString().toStdString()));
        // (Application DPP's 4:4:4 has no Rec.709, RDD 59-1:2022 Table 1)
        offer(colour, "rec709", !(dpp && fourFourFour));
        if (dpp && fourFourFour && colour->currentData().toString() == "rec709") colour->setCurrentIndex(colour->findData("rec2020-pq"));
        // (the depth: JPEG 2000's choice; Application ProRes's 4:4:4 at 10 or 12 bits, its 4:2:2 at 10; DPP's by profile)
        bits->setEnabled(!supplemental->isChecked() && !aces && (!proresApp || (!dpp && fourFourFour)));
        fields->setEnabled(!supplemental->isChecked() && proresApp && !dpp && !fourFourFour);
        ycbcr444->setEnabled(!supplemental->isChecked() && proresApp && !dpp && fourFourFour);
        fullRange->setEnabled(!supplemental->isChecked() && proresApp && !dpp && fourFourFour && !ycbcr444->isChecked());
        // The kinds the master takes, the one chosen kept where it is one of them.
        const QString was = kind->currentData().toString();
        const bool showingDpp = kind->findData("programme") >= 0;
        if (dpp != showingDpp) {
            kind->clear();
            for (const auto& [label, value] : dpp ? dppKinds : kinds) kind->addItem(label, value);
            kind->setCurrentIndex(std::max(0, kind->findData(was)));
        }
        graded->setEnabled(aces);
        target->setEnabled(aces);
    };
    connect(supplemental, &QCheckBox::toggled, &dlg, syncSupplemental);
    connect(application, &QComboBox::currentIndexChanged, &dlg, syncSupplemental);
    connect(proresProfile, &QComboBox::currentIndexChanged, &dlg, syncSupplemental);
    connect(ycbcr444, &QCheckBox::toggled, &dlg, syncSupplemental);
    connect(edition, &QComboBox::currentIndexChanged, &dlg, syncSupplemental);
    connect(replace, &QSpinBox::valueChanged, &dlg, syncSupplemental);
    syncSupplemental();
    auto* issuer = new QLineEdit(appSettings().value(QStringLiteral("imf/issuer"), QStringLiteral("Montage")).toString(), &dlg);
    issuer->setObjectName(QStringLiteral("imfIssuer"));
    form->addRow(tr("Issuer:"), issuer);
    const bool marked = s->inPoint >= 0 && s->outPoint >= s->inPoint;
    auto* range = new QCheckBox(tr("Only In to Out"), &dlg);
    range->setObjectName(QStringLiteral("imfRange"));
    range->setEnabled(marked);
    form->addRow(QString(), range);
    auto* folder = new QLineEdit(&dlg);
    folder->setObjectName(QStringLiteral("imfFolder"));
    QString start = appSettings().value(QStringLiteral("export/lastDirectory")).toString();
    if (start.isEmpty()) start = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    folder->setText(start);
    auto* browse = new QPushButton(tr("Choose…"), &dlg);
    connect(browse, &QPushButton::clicked, &dlg, [&] {
        const QString d = exportFolder(state_, &dlg, tr("Make the IMF Master In"), folder->text());
        if (!d.isEmpty()) folder->setText(d);
    });
    auto* row = new QHBoxLayout;
    row->addWidget(folder, 1);
    row->addWidget(browse);
    form->addRow(tr("Make it in:"), row);
    // (a supplemental is made beside the earlier package)
    auto syncFolder = [=] {
        folder->setEnabled(!supplemental->isChecked());
        browse->setEnabled(!supplemental->isChecked());
    };
    connect(supplemental, &QCheckBox::toggled, &dlg, syncFolder);
    syncFolder();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Make IMF Master"));
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    ImfSettings st;
    st.title = title->text().trimmed().toStdString();
    st.kind = kind->currentData().toString().toStdString();
    st.application = application->currentData().toInt();
    st.edition = edition->currentData().toInt();
    st.events = events->isEnabled() && events->isChecked();
    st.eventsJson = eventsJson->isEnabled() && eventsJson->isChecked();
    if (st.application == 45 || st.application == 59) {
        st.prores = proresProfile->currentData().toString().toStdString();
        if (fields->isEnabled()) st.fields = fields->currentData().toString().toStdString();
        st.ycbcr444 = ycbcr444->isEnabled() && ycbcr444->isChecked();
        st.fullRange = fullRange->isEnabled() && fullRange->isChecked();
    }
    if (st.application == 5) {
        st.graded = graded->currentData().toBool();
        if (target->isChecked()) st.targetFrames = {state_->playhead()};
    }
    st.size = size->currentData().toString().toStdString();
    st.colour = colour->currentData().toString().toStdString();
    // (Application ProRes: 10 bits unless 12 are chosen for 4:4:4; Application DPP: 10 for 422 HQ, 12 for 4:4:4)
    if (st.application == 59) st.bits = 0;
    else if (st.application == 45) st.bits = bits->isEnabled() && bits->currentData().toInt() == 12 ? 12 : 10;
    else st.bits = bits->currentData().toInt();
    // (0 lossless, -1 lossless HTJ2K, a rate lossy, minus a rate lossy HTJ2K)
    const int codingChoice = coding->currentData().toInt();
    st.lossless = codingChoice == 0 || codingChoice == -1;
    st.htj2k = codingChoice < 0;
    if (!st.lossless) st.megabitsPerSecond = std::abs(codingChoice);
    st.segmentsAtChapters = segments->isEnabled() && segments->currentData().toBool();
    st.immersive = immersive->isEnabled() && immersive->isChecked();
    st.sadm = sadm->isEnabled() && sadm->isChecked();
    st.adm = adm->isEnabled() && adm->isChecked();
    for (int row = 0; row < sounds->rowCount(); ++row) {
        ImfSound v;
        v.language = sounds->item(row, 0) ? sounds->item(row, 0)->text().trimmed().toStdString() : std::string();
        v.kind = static_cast<QComboBox*>(sounds->cellWidget(row, 1))->currentData().toString().toStdString();
        for (const QString& r : (sounds->item(row, 2) ? sounds->item(row, 2)->text() : QString()).split(',', Qt::SkipEmptyParts))
            if (!r.trimmed().isEmpty()) v.roles.push_back(r.trimmed().toStdString());
        st.sounds.push_back(v);
    }
    if (!st.sounds.empty()) st.language = st.sounds.front().language;
    for (int row = 0; row < texts->rowCount(); ++row) {
        const QString kind = static_cast<QComboBox*>(texts->cellWidget(row, 1))->currentData().toString();
        if (!kind.isEmpty())
            st.texts.push_back({Id(texts->item(row, 0)->data(Qt::UserRole).toULongLong()), kind.toStdString(),
                                texts->item(row, 2) && texts->item(row, 2)->checkState() == Qt::Checked});
    }
    st.captions = !st.texts.empty();
    if (supplemental->isChecked()) {
        st.supplementOf = earlier->text().trimmed().toStdString();
        st.replaceSegment = replace->value();
        if (!st.replaceSegment) st.originalSequence = Id(original->currentData().toULongLong());
        if (st.supplementOf.empty()) {
            state_->message(tr("Choose the earlier package the supplemental adds to"), 8000);
            return;
        }
    }
    st.issuer = issuer->text().trimmed().toStdString();
    st.inOut = range->isChecked() && marked;
    appSettings().setValue(QStringLiteral("imf/issuer"), issuer->text().trimmed());
    // A supplemental goes beside the earlier package, whose files it plays.
    if (supplemental->isChecked()) {
        exportImfTo(QFileInfo(QDir(earlier->text().trimmed()).absolutePath()).absolutePath(), st);
        return;
    }
    appSettings().setValue(QStringLiteral("export/lastDirectory"), folder->text());
    exportImfTo(folder->text(), st);
}

void MainWindow::exportDcpDialog() {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to export"));
        return;
    }
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("exportDcpDialog"));
    dlg.setWindowTitle(tr("Export DCP"));
    auto* form = new QFormLayout(&dlg);
    auto* intro = new QLabel(tr("A Digital Cinema Package of %1 for cinema servers and festivals (SMPTE, JPEG 2000, 24-bit sound), "
                                "checked when it is done. Copy the folder it makes to a drive (ext2/3 or NTFS) for the cinema.")
                                 .arg(QString::fromStdString(s->name)),
                             &dlg);
    intro->setWordWrap(true);
    form->addRow(intro);
    auto* title = new QLineEdit(&dlg);
    title->setObjectName(QStringLiteral("dcpTitle"));
    const QString file = state_->filePath();
    title->setText(file.isEmpty() ? QString::fromStdString(s->name) : QFileInfo(file).completeBaseName());
    form->addRow(tr("Title:"), title);
    auto* kind = new QComboBox(&dlg);
    kind->setObjectName(QStringLiteral("dcpKind"));
    for (const auto& [label, value] : std::vector<std::pair<QString, QString>>{{tr("Feature"), "feature"}, {tr("Short"), "short"},
                                                                             {tr("Trailer"), "trailer"}, {tr("Teaser"), "teaser"},
                                                                             {tr("Advertisement"), "advertisement"}, {tr("Test"), "test"},
                                                                             {tr("Rating card"), "rating"}, {tr("Public service announcement"), "psa"}})
        kind->addItem(label, value);
    form->addRow(tr("Kind:"), kind);
    auto* container = new QComboBox(&dlg);
    container->setObjectName(QStringLiteral("dcpContainer"));
    container->addItem(tr("Flat (1.85:1, 1998 x 1080)"), "flat");
    container->addItem(tr("Scope (2.39:1, 2048 x 858)"), "scope");
    container->addItem(tr("Full container (1.90:1, 2048 x 1080)"), "full");
    container->setCurrentIndex(container->findData(QString::fromStdString(defaultDcpContainer(*s))));
    form->addRow(tr("Picture:"), container);
    auto* resolution = new QComboBox(&dlg);
    resolution->setObjectName(QStringLiteral("dcpResolution"));
    resolution->addItem(tr("2K"), "2k");
    resolution->addItem(tr("4K (twice the size each way; Flat 3996 x 2160)"), "4k");
    form->addRow(tr("Resolution:"), resolution);
    auto* stereo = new QCheckBox(tr("Stereoscopic 3D (both eyes)"), &dlg);
    stereo->setObjectName(QStringLiteral("dcpStereo"));
    stereo->setEnabled(s->stereo3d);
    stereo->setChecked(s->stereo3d);
    if (!s->stereo3d) stereo->setToolTip(tr("The sequence is not stereoscopic (Sequence Settings)"));
    form->addRow(QString(), stereo);
    // (DCI defines 3D at 2K: 4K 3D only when asked for plainly, never by default)
    auto* stereo4k = new QCheckBox(tr("4K stereoscopic, outside DCI (many cinema servers refuse it)"), &dlg);
    stereo4k->setObjectName(QStringLiteral("dcpStereo4k"));
    stereo4k->setToolTip(tr("DCI defines stereoscopic DCPs at 2K. Ticked, a 4K 3D package is made anyway, each eye held to half the DCI rate."));
    form->addRow(QString(), stereo4k);
    auto updateStereo4k = [=] {
        stereo4k->setEnabled(stereo->isEnabled() && stereo->isChecked() && resolution->currentData().toString() == QLatin1String("4k"));
        if (!stereo4k->isEnabled()) stereo4k->setChecked(false);
    };
    connect(stereo, &QCheckBox::toggled, &dlg, updateStereo4k);
    connect(resolution, &QComboBox::currentIndexChanged, &dlg, updateStereo4k);
    updateStereo4k();
    // SMPTE, or the older Interop packaging some servers and festivals still ask for (24, 25 or 48 fps, unencrypted).
    auto* standard = new QComboBox(&dlg);
    standard->setObjectName(QStringLiteral("dcpStandard"));
    standard->addItem(tr("SMPTE"), "smpte");
    standard->addItem(tr("Interop (for older servers)"), "interop");
    standard->setToolTip(tr("Interop is the packaging cinemas used before SMPTE: some older servers and festivals still ask for it. "
                            "It plays at 24, 25 or 48 frames a second and is not encrypted here."));
    standard->setCurrentIndex(std::max(0, standard->findData(appSettings().value(QStringLiteral("dcp/standard"), QStringLiteral("smpte")).toString())));
    form->addRow(tr("Standard:"), standard);
    auto* subtitles = new QComboBox(&dlg);
    subtitles->setObjectName(QStringLiteral("dcpSubtitles"));
    subtitles->addItem(tr("None"), QVariant::fromValue<qulonglong>(0));
    for (const CaptionTrack& t : s->captionTracks)
        subtitles->addItem(tr("%1 (%2, %3 captions)").arg(QString::fromStdString(t.name), QString::fromStdString(t.language)).arg(t.captions.size()),
                           QVariant::fromValue<qulonglong>(t.id));
    form->addRow(tr("Subtitles:"), subtitles);
    auto* subtitleKind = new QComboBox(&dlg);
    subtitleKind->setObjectName(QStringLiteral("dcpSubtitleKind"));
    subtitleKind->addItem(tr("On screen, drawn by the server"), "subtitles");
    subtitleKind->addItem(tr("Closed captions, for viewers' own devices"), "closed");
    subtitleKind->addItem(tr("Burned into the picture"), "burn");
    form->addRow(tr("Shown as:"), subtitleKind);
    auto updateSubtitles = [=] { subtitleKind->setEnabled(subtitles->currentIndex() > 0); };
    connect(subtitles, &QComboBox::currentIndexChanged, &dlg, updateSubtitles);
    updateSubtitles();
    auto* encrypt = new QCheckBox(tr("Encrypt (cinemas need a KDM to play it: File › Make KDMs…)"), &dlg);
    encrypt->setObjectName(QStringLiteral("dcpEncrypt"));
    encrypt->setEnabled(dcp::securityAvailable());
    if (!dcp::securityAvailable()) encrypt->setToolTip(tr("This build has no OpenSSL"));
    form->addRow(QString(), encrypt);
    auto* immersive = new QCheckBox(tr("Immersive sound (IAB) beside the 5.1 or 7.1: the mix's beds and objects"), &dlg);
    immersive->setObjectName(QStringLiteral("dcpImmersive"));
    immersive->setEnabled(!ambisonicLayout(s->audioLayout));
    immersive->setToolTip(ambisonicLayout(s->audioLayout) ? tr("An ambisonic mix has no beds or objects")
                                                          : tr("An IAB track for immersive cinemas (SMPTE ST 429-18); the 5.1 or 7.1 then carries the sync signal it plays to"));
    form->addRow(QString(), immersive);
    auto* rate = new QComboBox(&dlg);
    rate->setObjectName(QStringLiteral("dcpRate"));
    rate->addItem(tr("As the sequence (%1 fps)").arg(dcpFrameRate(*s, 0)), 0);
    for (int r : {24, 25, 30, 48}) rate->addItem(tr("%1 fps").arg(r), r);
    form->addRow(tr("Frame rate:"), rate);
    auto updateStandard = [=] {
        // (an Interop package is unencrypted, its sound 5.1 or 7.1, at 24, 25 or 48)
        const bool interop = standard->currentData().toString() == QLatin1String("interop");
        encrypt->setEnabled(dcp::securityAvailable() && !interop);
        immersive->setEnabled(!ambisonicLayout(s->audioLayout) && !interop);
        if (auto* m = qobject_cast<QStandardItemModel*>(rate->model()))
            if (QStandardItem* thirty = m->item(rate->findData(30))) thirty->setEnabled(!interop);
        if (interop && rate->currentData().toInt() == 30) rate->setCurrentIndex(rate->findData(24));
    };
    connect(standard, &QComboBox::currentIndexChanged, &dlg, updateStandard);
    updateStandard();
    auto* language = new QLineEdit(QStringLiteral("en"), &dlg);
    language->setObjectName(QStringLiteral("dcpLanguage"));
    form->addRow(tr("Sound language:"), language);
    auto* territory = new QLineEdit(QStringLiteral("XX"), &dlg);
    territory->setObjectName(QStringLiteral("dcpTerritory"));
    territory->setToolTip(tr("Where it will be shown (a two-letter country code; XX for anywhere)"));
    form->addRow(tr("Territory:"), territory);
    auto* issuer = new QLineEdit(appSettings().value(QStringLiteral("dcp/issuer"), QStringLiteral("Montage")).toString(), &dlg);
    issuer->setObjectName(QStringLiteral("dcpIssuer"));
    form->addRow(tr("Issuer:"), issuer);
    auto* studio = new QLineEdit(appSettings().value(QStringLiteral("dcp/studio")).toString(), &dlg);
    studio->setObjectName(QStringLiteral("dcpStudio"));
    studio->setPlaceholderText(tr("optional short code, for the name"));
    form->addRow(tr("Studio:"), studio);
    auto* facility = new QLineEdit(appSettings().value(QStringLiteral("dcp/facility")).toString(), &dlg);
    facility->setObjectName(QStringLiteral("dcpFacility"));
    facility->setPlaceholderText(tr("optional short code, for the name"));
    form->addRow(tr("Facility:"), facility);
    const bool marked = s->inPoint >= 0 && s->outPoint > s->inPoint;
    auto* range = new QCheckBox(tr("Only In to Out"), &dlg);
    range->setObjectName(QStringLiteral("dcpRange"));
    range->setEnabled(marked);
    form->addRow(QString(), range);
    auto* folder = new QLineEdit(&dlg);
    folder->setObjectName(QStringLiteral("dcpFolder"));
    QString start = appSettings().value(QStringLiteral("export/lastDirectory")).toString();
    if (start.isEmpty()) start = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    folder->setText(start);
    auto* browse = new QPushButton(tr("Choose…"), &dlg);
    connect(browse, &QPushButton::clicked, &dlg, [&] {
        const QString d = exportFolder(state_, &dlg, tr("Make the DCP In"), folder->text());
        if (!d.isEmpty()) folder->setText(d);
    });
    auto* row = new QHBoxLayout;
    row->addWidget(folder, 1);
    row->addWidget(browse);
    form->addRow(tr("Make it in:"), row);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Make DCP"));
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    DcpSettings st;
    st.title = title->text().trimmed().toStdString();
    st.kind = kind->currentData().toString().toStdString();
    st.container = container->currentData().toString().toStdString();
    st.fps = rate->currentData().toInt();
    st.language = language->text().trimmed().toStdString();
    st.territory = territory->text().trimmed().toStdString();
    st.issuer = issuer->text().trimmed().toStdString();
    st.studio = studio->text().trimmed().toStdString();
    st.facility = facility->text().trimmed().toStdString();
    st.inOut = range->isChecked() && marked;
    st.resolution = resolution->currentData().toString().toStdString();
    st.stereo = stereo->isEnabled() && stereo->isChecked();
    st.stereo4kOutsideDci = st.stereo && stereo4k->isEnabled() && stereo4k->isChecked();
    st.subtitles = Id(subtitles->currentData().toULongLong());
    st.closedCaptions = st.subtitles && subtitleKind->currentData().toString() == QLatin1String("closed");
    st.burnIn = st.subtitles && subtitleKind->currentData().toString() == QLatin1String("burn");
    st.encrypt = encrypt->isEnabled() && encrypt->isChecked();
    st.immersive = immersive->isEnabled() && immersive->isChecked();
    st.standard = standard->currentData().toString().toStdString();
    appSettings().setValue(QStringLiteral("dcp/standard"), standard->currentData().toString());
    appSettings().setValue(QStringLiteral("export/lastDirectory"), folder->text());
    appSettings().setValue(QStringLiteral("dcp/issuer"), issuer->text().trimmed());
    appSettings().setValue(QStringLiteral("dcp/studio"), studio->text().trimmed());
    appSettings().setValue(QStringLiteral("dcp/facility"), facility->text().trimmed());
    exportDcpTo(folder->text(), st);
}

void MainWindow::makeKdmsDialog() {
    if (!dcp::securityAvailable()) {
        state_->message(tr("This build has no OpenSSL, so it cannot make KDMs"));
        return;
    }
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("makeKdmsDialog"));
    dlg.setWindowTitle(tr("Make KDMs"));
    auto* form = new QFormLayout(&dlg);
    auto* intro = new QLabel(tr("Keys for cinema servers to play an encrypted DCP, valid between the times given: one KDM for each screen "
                                "ticked below and each server certificate given. Cinemas send their screens as Facility List Messages "
                                "(FLMs) or as certificates; the DKDM is the file Montage kept when it made the DCP."),
                             &dlg);
    intro->setWordWrap(true);
    form->addRow(intro);
    auto fileRow = [&](QLineEdit* edit, const QString& caption, const QString& filter, bool many) {
        auto* browse = new QPushButton(tr("Choose…"), &dlg);
        connect(browse, &QPushButton::clicked, &dlg, [=, &dlg] {
            const QString from = edit->text().isEmpty() ? QString::fromStdString(dcp::dkdmFolder()) : QFileInfo(edit->text().split(';').front()).path();
            if (many) {
                const QStringList f = QFileDialog::getOpenFileNames(&dlg, caption, from, filter);
                if (!f.isEmpty()) edit->setText(f.join(';'));
            } else if (const QString f = QFileDialog::getOpenFileName(&dlg, caption, from, filter); !f.isEmpty()) {
                edit->setText(f);
            }
        });
        auto* row = new QHBoxLayout;
        row->addWidget(edit, 1);
        row->addWidget(browse);
        return row;
    };
    auto* dkdm = new QLineEdit(QString::fromStdString(lastDcp_.dkdm), &dlg);
    dkdm->setObjectName(QStringLiteral("kdmDkdm"));
    form->addRow(tr("DKDM:"), fileRow(dkdm, tr("Choose the DCP's DKDM"), tr("KDMs (*.xml)"), false));

    // The facility list: cinemas and their screens, ticked for this booking.
    std::vector<Facility> facilities;
    std::string loadError;
    // (a list that cannot be read is not written over: it is shown empty and left as it is)
    const bool listRead = loadFacilities(facilities, &loadError);
    if (!listRead) state_->message(tr("The facility list cannot be read: %1").arg(QString::fromStdString(loadError)), 10000);
    auto* tree = new QTreeWidget(&dlg);
    tree->setObjectName(QStringLiteral("kdmScreens"));
    tree->setHeaderLabels({tr("Cinema and screen"), tr("Server"), tr("Devices in its KDMs"), tr("Certificate ends")});
    tree->setMinimumHeight(180);
    tree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    // (what its KDMs will list: kdmScreen's choice, named by type)
    auto deviceText = [](const Facility& f, const FacilityScreen& sc) {
        const KdmScreen k = kdmScreen(f, sc);
        QStringList parts;
        for (const std::string& t : k.trustedDevices) {
            if (t == sc.server.thumbprint) parts << tr("its server only");
            for (const FacilityDevice& d : sc.devices)
                if (d.thumbprint == t) {
                    parts << QString::fromStdString(d.type.empty() ? d.name : d.type);
                    break;
                }
        }
        return parts.isEmpty() ? tr("any device") : parts.join(QStringLiteral(", "));
    };
    auto refresh = [&, tree] {
        // (what was ticked stays ticked)
        QSet<QString> ticked;
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            for (int j = 0; j < tree->topLevelItem(i)->childCount(); ++j)
                if (tree->topLevelItem(i)->child(j)->checkState(0) == Qt::Checked) ticked.insert(tree->topLevelItem(i)->child(j)->data(0, Qt::UserRole).toString());
        tree->clear();
        for (size_t i = 0; i < facilities.size(); ++i) {
            const Facility& f = facilities[i];
            auto* cinema = new QTreeWidgetItem(tree, {QString::fromStdString(f.name), QString(), QString(), QString()});
            cinema->setFlags(cinema->flags() | Qt::ItemIsUserCheckable | Qt::ItemIsAutoTristate);
            cinema->setData(0, Qt::UserRole + 1, int(i));
            QStringList tip{QString::fromStdString(f.id), tr("From: %1").arg(QString::fromStdString(f.source))};
            if (!f.timeZone.empty()) tip << tr("Time zone: %1").arg(QString::fromStdString(f.timeZone));
            for (const std::string& n : f.notes) tip << QString::fromStdString(n);
            cinema->setToolTip(0, tip.join('\n'));
            for (size_t j = 0; j < f.screens.size(); ++j) {
                const FacilityScreen& sc = f.screens[j];
                const QString key = QString::fromStdString(f.id + "\n" + sc.name);
                auto* screen = new QTreeWidgetItem(cinema, {tr("Screen %1").arg(QString::fromStdString(sc.name)),
                                                            sc.server.active ? QString::fromStdString(sc.server.commonName)
                                                                             : tr("%1 (inactive)").arg(QString::fromStdString(sc.server.commonName)),
                                                            deviceText(f, sc), QString::fromStdString(sc.server.notAfter).left(10)});
                screen->setFlags(sc.server.active ? screen->flags() | Qt::ItemIsUserCheckable : screen->flags() & ~Qt::ItemIsEnabled);
                screen->setData(0, Qt::UserRole, key);
                screen->setData(0, Qt::UserRole + 1, int(i));
                screen->setData(0, Qt::UserRole + 2, int(j));
                screen->setCheckState(0, ticked.contains(key) ? Qt::Checked : Qt::Unchecked);
                if (!sc.server.chainComplete) screen->setToolTip(1, tr("A certificate sent alone: its chain was not checked"));
            }
            cinema->setExpanded(true);
        }
    };
    refresh();
    auto store = [&] {
        if (!listRead) {
            refresh();
            return;
        }
        std::string err;
        if (!saveFacilities(facilities, &err)) state_->message(tr("The facility list cannot be saved: %1").arg(QString::fromStdString(err)), 10000);
        refresh();
    };
    auto* readFlms = new QPushButton(tr("Read FLMs…"), &dlg);
    readFlms->setObjectName(QStringLiteral("kdmReadFlm"));
    connect(readFlms, &QPushButton::clicked, &dlg, [&] {
        const QStringList files = QFileDialog::getOpenFileNames(&dlg, tr("Read Facility List Messages"), appSettings().value(QStringLiteral("dcp/flmFolder")).toString(),
                                                                tr("FLMs (*.xml);;All files (*)"));
        if (files.isEmpty()) return;
        appSettings().setValue(QStringLiteral("dcp/flmFolder"), QFileInfo(files.front()).path());
        QStringList problems, changed;
        int screens = 0, read = 0;
        std::vector<std::string> trusted;
        std::string trustError;
        if (!loadTrustedRoots(trusted, &trustError)) problems << QString::fromStdString(trustError);
        std::vector<Facility> waiting;     // (read, but from roots not yet trusted)
        std::vector<std::string> roots;  // those roots, each once
        auto take = [&](Facility f) {
            std::string err;
            std::vector<std::string> untrusted, changes;
            const int n = int(f.screens.size());
            if (!takeFlm(facilities, f, trusted, &err, &untrusted, &changes)) {
                if (untrusted.empty()) problems << QString::fromStdString(err);
                for (const std::string& r : untrusted)
                    if (std::find(roots.begin(), roots.end(), r) == roots.end()) roots.push_back(r);
                if (!untrusted.empty()) waiting.push_back(std::move(f));
                return;
            }
            screens += n;
            ++read;
            for (const std::string& c : changes) changed << QString::fromStdString(c);
        };
        for (const QString& file : files) {
            Facility f;
            std::string err;
            if (!readFlmFile(file.toStdString(), f, &err)) {
                problems << QString::fromStdString(err);
                continue;
            }
            take(std::move(f));
        }
        // Roots not trusted yet: the user is asked, showing each root's thumbprint to check with its maker or the cinema
        // (a root is never trusted for coming with the FLM).
        if (!roots.empty()) {
            QStringList names, cinemas;
            for (const std::string& r : roots) names << QString::fromStdString(rootDescription(r));
            for (const Facility& f : waiting) cinemas << QString::fromStdString(f.name);
            QMessageBox ask(QMessageBox::Warning, tr("Read FLMs"),
                            tr("The certificates of %1 come from roots Montage does not trust yet:\n\n%2\n\nTrust a root only once the cinema or "
                               "the device's maker has confirmed its thumbprint. KDMs are made for whoever holds these certificates.")
                                .arg(cinemas.join(QStringLiteral(", ")), names.join('\n')),
                            QMessageBox::Cancel, &dlg);
            ask.setObjectName(QStringLiteral("kdmTrustRoots"));
            QPushButton* yes = ask.addButton(tr("Trust and Read"), QMessageBox::AcceptRole);
            yes->setObjectName(QStringLiteral("kdmTrustRootsYes"));
            ask.setDefaultButton(QMessageBox::Cancel);
            ask.exec();
            std::string err;
            if (ask.clickedButton() == yes) {
                if (!trustRoots(roots, &err) || !loadTrustedRoots(trusted, &err)) problems << QString::fromStdString(err);
                else
                    for (Facility& f : std::exchange(waiting, {})) take(std::move(f));
            }
            for (const Facility& f : waiting) problems << tr("%1: its roots are not trusted").arg(QString::fromStdString(f.name));
        }
        store();
        state_->message(tr("Read %n FLM(s) with %1 screen(s)", nullptr, read).arg(screens), 10000);
        if (!changed.isEmpty()) QMessageBox::information(&dlg, tr("Read FLMs"), tr("Changed since the cinemas' last FLMs:\n%1").arg(changed.join('\n')));
        if (!problems.isEmpty()) QMessageBox::warning(&dlg, tr("Read FLMs"), tr("Not read:\n%1").arg(problems.join('\n')));
    });
    auto* addScreen = new QPushButton(tr("Add Screen…"), &dlg);
    addScreen->setObjectName(QStringLiteral("kdmAddScreen"));
    connect(addScreen, &QPushButton::clicked, &dlg, [&] {
        QDialog add(&dlg);
        add.setObjectName(QStringLiteral("kdmAddScreenDialog"));
        add.setWindowTitle(tr("Add a Screen"));
        auto* f = new QFormLayout(&add);
        auto* cinema = new QComboBox(&add);
        cinema->setObjectName(QStringLiteral("kdmAddCinema"));
        cinema->setEditable(true);
        for (const Facility& c : facilities) cinema->addItem(QString::fromStdString(c.name));
        if (QTreeWidgetItem* at = tree->currentItem()) cinema->setCurrentIndex(at->data(0, Qt::UserRole + 1).toInt());
        f->addRow(tr("Cinema:"), cinema);
        auto* name = new QLineEdit(&add);
        name->setObjectName(QStringLiteral("kdmAddScreenName"));
        f->addRow(tr("Screen:"), name);
        auto* server = new QLineEdit(&add);
        server->setObjectName(QStringLiteral("kdmAddServer"));
        server->setPlaceholderText(tr("the server's certificate or chain (.pem, .crt)"));
        f->addRow(tr("Server:"), fileRow(server, tr("Choose the Server's Certificate"), tr("Certificates (*.pem *.crt *.cer);;All files (*)"), false));
        auto* devices = new QLineEdit(&add);
        devices->setObjectName(QStringLiteral("kdmAddDevices"));
        devices->setPlaceholderText(tr("the projector's and other devices' certificates, separated by ;"));
        f->addRow(tr("Devices:"), fileRow(devices, tr("Choose the Devices' Certificates"), tr("Certificates (*.pem *.crt *.cer);;All files (*)"), true));
        auto* b = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &add);
        connect(b, &QDialogButtonBox::accepted, &add, &QDialog::accept);
        connect(b, &QDialogButtonBox::rejected, &add, &QDialog::reject);
        f->addRow(b);
        if (add.exec() != QDialog::Accepted) return;
        std::vector<std::string> others;
        for (const QString& d : devices->text().split(';', Qt::SkipEmptyParts)) others.push_back(d.trimmed().toStdString());
        std::string err;
        if (!addScreenByHand(facilities, cinema->currentText().toStdString(), name->text().toStdString(), server->text().trimmed().toStdString(), others, &err)) {
            QMessageBox::warning(&dlg, tr("Add a Screen"), tr("The screen was not added: %1").arg(QString::fromStdString(err)));
            return;
        }
        store();
    });
    auto* remove = new QPushButton(tr("Remove"), &dlg);
    remove->setObjectName(QStringLiteral("kdmRemoveFacility"));
    connect(remove, &QPushButton::clicked, &dlg, [&] {
        QTreeWidgetItem* at = tree->currentItem();
        if (!at) return;
        const size_t i = size_t(at->data(0, Qt::UserRole + 1).toInt());
        if (i >= facilities.size()) return;
        if (at->parent()) {
            const size_t j = size_t(at->data(0, Qt::UserRole + 2).toInt());
            if (j < facilities[i].screens.size()) facilities[i].screens.erase(facilities[i].screens.begin() + qsizetype(j));
            if (facilities[i].screens.empty()) facilities.erase(facilities.begin() + qsizetype(i));
        } else {
            facilities.erase(facilities.begin() + qsizetype(i));
        }
        store();
    });
    for (QPushButton* b : {readFlms, addScreen, remove}) b->setEnabled(listRead);
    auto* list = new QVBoxLayout;
    list->addWidget(tree, 1);
    auto* listButtons = new QHBoxLayout;
    listButtons->addWidget(readFlms);
    listButtons->addWidget(addScreen);
    listButtons->addWidget(remove);
    listButtons->addStretch(1);
    list->addLayout(listButtons);
    form->addRow(tr("Screens:"), list);

    auto* servers = new QLineEdit(&dlg);
    servers->setObjectName(QStringLiteral("kdmServers"));
    servers->setPlaceholderText(tr("other servers' certificates (.pem, .crt), separated by ;"));
    form->addRow(tr("Other servers:"), fileRow(servers, tr("Choose the Servers' Certificates"), tr("Certificates (*.pem *.crt *.cer);;All files (*)"), true));
    const QDateTime now = QDateTime::currentDateTime();
    auto* from = new QDateTimeEdit(now, &dlg);
    from->setObjectName(QStringLiteral("kdmFrom"));
    from->setCalendarPopup(true);
    form->addRow(tr("Valid from:"), from);
    auto* until = new QDateTimeEdit(now.addDays(7), &dlg);
    until->setObjectName(QStringLiteral("kdmUntil"));
    until->setCalendarPopup(true);
    form->addRow(tr("Until:"), until);
    auto* zoneNote = new QLabel(tr("A screen's KDM gives the window in its cinema's time zone when its FLM names one."), &dlg);
    zoneNote->setWordWrap(true);
    form->addRow(QString(), zoneNote);
    auto* folder = new QLineEdit(appSettings().value(QStringLiteral("dcp/kdmFolder"), QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString(), &dlg);
    folder->setObjectName(QStringLiteral("kdmFolder"));
    auto* browse = new QPushButton(tr("Choose…"), &dlg);
    connect(browse, &QPushButton::clicked, &dlg, [&] {
        if (const QString d = QFileDialog::getExistingDirectory(&dlg, tr("Put the KDMs In"), folder->text()); !d.isEmpty()) folder->setText(d);
    });
    auto* row = new QHBoxLayout;
    row->addWidget(folder, 1);
    row->addWidget(browse);
    form->addRow(tr("Put them in:"), row);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Make KDMs"));
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    KdmRequest r;
    r.dkdm = dkdm->text().trimmed().toStdString();
    for (const QString& f : servers->text().split(';', Qt::SkipEmptyParts)) r.recipients.push_back(f.trimmed().toStdString());
    for (int i = 0; i < tree->topLevelItemCount(); ++i)
        for (int j = 0; j < tree->topLevelItem(i)->childCount(); ++j) {
            const QTreeWidgetItem* screen = tree->topLevelItem(i)->child(j);
            const size_t c = size_t(screen->data(0, Qt::UserRole + 1).toInt()), k = size_t(screen->data(0, Qt::UserRole + 2).toInt());
            if (screen->checkState(0) == Qt::Checked && c < facilities.size() && k < facilities[c].screens.size() && facilities[c].screens[k].server.active)
                r.screens.push_back(kdmScreen(facilities[c], facilities[c].screens[k]));
        }
    r.notBefore = from->dateTime().toSecsSinceEpoch();
    r.notAfter = until->dateTime().toSecsSinceEpoch();
    r.offsetMinutes = from->dateTime().offsetFromUtc() / 60;
    r.folder = folder->text().toStdString();
    appSettings().setValue(QStringLiteral("dcp/kdmFolder"), folder->text());
    std::vector<std::string> made, zips;
    std::string err;
    if (!makeKdms(r, &made, &err, &zips)) {
        state_->message(tr("No KDMs: %1").arg(QString::fromStdString(err)), 10000);
        return;
    }
    if (zips.empty())
        state_->message(tr("Made %n KDM(s) in %1: send each to its cinema", nullptr, int(made.size())).arg(QDir::toNativeSeparators(folder->text())), 10000);
    else
        state_->message(tr("Made %n KDM(s) in %1, a folder and a zip for each of %2 cinema(s): send each its zip", nullptr, int(made.size()))
                            .arg(QDir::toNativeSeparators(folder->text()))
                            .arg(zips.size()),
                        10000);
}

namespace {

// Tells when a dock is closed by its own button (closing the window closes no docks).
class ScriptPanelCloseFilter : public QObject {
public:
    ScriptPanelCloseFilter(QObject* parent, std::function<void()> closed) : QObject(parent), closed_(std::move(closed)) {}

protected:
    bool eventFilter(QObject*, QEvent* e) override {
        if (e->type() == QEvent::Close && closed_) closed_();
        return false;
    }

private:
    std::function<void()> closed_;
};

}  // namespace

ScriptPanelWidget* MainWindow::scriptPanel(const QString& key) const {
    const auto it = scriptPanels_.find(key);
    return it == scriptPanels_.end() ? nullptr : it->second.widget;
}

void MainWindow::openScriptPanel(const QString& key, const QString& name, const QString& code, const PanelSpec& spec) {
    // A script's panel, docked beside the Script Console; described again, it is built afresh in the same dock.
    ScriptPanelDock& p = scriptPanels_[key];
    if (!p.dock) {
        p.dock = new QDockWidget(this);
        p.dock->setObjectName(QStringLiteral("scriptPanel_%1").arg(qHash(key), 0, 16));
        p.dock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable | QDockWidget::DockWidgetClosable);
        // Where it was left last time, if the saved layout knows it; else beside the Script Console.
        if (!restoreDockWidget(p.dock)) {
            addDockWidget(side(Qt::RightDockWidgetArea), p.dock);
            if (scriptsDock_->isVisible() && !scriptsDock_->isFloating()) tabifyDockWidget(scriptsDock_, p.dock);
        }
        // Closed by its own button: gone, and not opened again at the next start.
        auto* filter = new ScriptPanelCloseFilter(p.dock, [this, key] {
            const auto it = scriptPanels_.find(key);
            if (it == scriptPanels_.end()) return;
            QDockWidget* dock = it->second.dock;
            scriptPanels_.erase(it);
            QStringList open = appSettings().value(QStringLiteral("scripts/panels")).toStringList();
            open.removeAll(key);
            appSettings().setValue(QStringLiteral("scripts/panels"), open);
            dock->deleteLater();
        });
        p.dock->installEventFilter(filter);
    }
    p.name = name;
    p.code = code;
    QWidget* old = p.dock->widget();
    p.widget = new ScriptPanelWidget(spec, p.dock);
    p.dock->setWindowTitle(spec.title);
    p.dock->setWidget(p.widget);
    if (old) old->deleteLater();  // (later: it may be the panel whose button is running the script now)
    connect(p.widget, &ScriptPanelWidget::pressed, this, [this, key](const QString& id) { pressScriptPanel(key, id); });
    p.dock->show();
    p.dock->raise();
    if (key != QLatin1String("console")) {
        QStringList open = appSettings().value(QStringLiteral("scripts/panels")).toStringList();
        if (!open.contains(key)) appSettings().setValue(QStringLiteral("scripts/panels"), open << key);
    }
}

void MainWindow::pressScriptPanel(const QString& key, const QString& button) {
    const auto it = scriptPanels_.find(key);
    if (it == scriptPanels_.end()) return;
    ScriptPanelDock& p = it->second;
    if (scripts_->running()) return state_->message(tr("A script is running"), 4000);
    QString code = p.code;
    if (key != QLatin1String("console")) {
        // The script as it is now on disk (edited since, it runs as edited).
        QFile f(key);
        if (!f.open(QIODevice::ReadOnly)) return p.widget->showMessage(tr("Cannot read %1").arg(QDir::toNativeSeparators(key)), true);
        code = QString::fromUtf8(f.readAll());
    }
    p.widget->setBusy(true);
    p.widget->showMessage(tr("Running…"));
    const QJsonObject values = p.widget->values(button);
    const QString name = p.name;  // (copied: the panel may be closed, and its entry gone, while its script runs)
    scripts_->runPanel(key, code, name, values);
}

void MainWindow::restoreScriptPanels() {
    // (Not inside another window's modal loop, such as crash recovery's question: after it.)
    if (QApplication::activeModalWidget()) {
        QTimer::singleShot(500, this, [this] { restoreScriptPanels(); });
        return;
    }
    QStringList open = appSettings().value(QStringLiteral("scripts/panels")).toStringList(), forgotten;
    for (const QString& path : open) {
        if (scriptPanels_.count(path) || scripts_->running()) continue;
        // (Not forgotten for want of a Python this time: one may be found at the next start.)
        if (!scriptAvailable(path)) continue;
        // A script that is gone, or no longer describes its panel (it errs, runs on, or ends without one), is forgotten
        // rather than run again at every start.
        if (!QFileInfo::exists(path) || !scripts_->setUpPanel(path)) forgotten << path;
    }
    if (forgotten.isEmpty()) return;
    for (const QString& f : forgotten) open.removeAll(f);
    appSettings().setValue(QStringLiteral("scripts/panels"), open);
    QStringList names;
    for (const QString& f : forgotten) names << QFileInfo(f).fileName();
    state_->message(tr("Not opened again (no panel described; see the Script Console): %1").arg(names.join(QStringLiteral(", "))), 8000);
}

QDialog* MainWindow::controlSurfaceDialog() {
    // One dialog: the surface's MIDI ports, connected now and (optionally) at every start.
    if (auto* open = findChild<QDialog*>(QStringLiteral("controlSurfaceDialog"))) {
        open->raise();
        open->activateWindow();
        return open;
    }
    auto* dlg = new QDialog(this);
    dlg->setObjectName(QStringLiteral("controlSurfaceDialog"));
    dlg->setWindowTitle(tr("Control Surface"));
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    auto* form = new QFormLayout(dlg);
    auto* intro = new QLabel(tr("A surface in Mackie Control or HUI mode (Mackie MCU and HUI, Behringer X-Touch, iCON, PreSonus "
                                "FaderPort, SSL UF8...): faders, pans, mutes and solos for eight audio tracks at a time, the master "
                                "fader, the transport and the jog wheel, with names, levels and timecode on its displays."),
                             dlg);
    intro->setWordWrap(true);
    form->addRow(intro);
    auto* protocol = new QComboBox(dlg);
    protocol->setObjectName(QStringLiteral("surfaceProtocol"));
    protocol->addItem(tr("Mackie Control"), QStringLiteral("mackie"));
    protocol->addItem(tr("HUI"), QStringLiteral("hui"));
    protocol->setCurrentIndex(surface_->protocol() == SurfaceProtocol::Hui ? 1 : 0);
    protocol->setToolTip(tr("The protocol the surface is set to (most offer both)"));
    form->addRow(tr("Protocol:"), protocol);
    auto* input = new QComboBox(dlg);
    input->setObjectName(QStringLiteral("surfaceInput"));
    auto* output = new QComboBox(dlg);
    output->setObjectName(QStringLiteral("surfaceOutput"));
    const QString savedIn = appSettings().value(QStringLiteral("controlSurface/input")).toString();
    const QString savedOut = appSettings().value(QStringLiteral("controlSurface/output")).toString();
    auto fill = [&](QComboBox* box, const std::vector<MidiPortInfo>& ports, const QString& saved) {
        box->addItem(tr("None"), QString());
        for (const MidiPortInfo& p : ports) box->addItem(QString::fromStdString(p.name), QString::fromStdString(p.id));
        const int at = box->findData(saved);
        box->setCurrentIndex(at >= 0 ? at : std::min(1, box->count() - 1));
    };
    fill(input, midiInputs(), savedIn);
    fill(output, midiOutputs(), savedOut);
    if (savedOut.isEmpty() && input->currentIndex() > 0) {
        // Nothing chosen before: the output named like the input (a surface's two ports share its name).
        const int at = output->findText(input->currentText());
        if (at >= 0) output->setCurrentIndex(at);
    }
    form->addRow(tr("MIDI input:"), input);
    form->addRow(tr("MIDI output:"), output);
    auto* atStart = new QCheckBox(tr("Connect when Montage starts"), dlg);
    atStart->setObjectName(QStringLiteral("surfaceAtStart"));
    atStart->setChecked(appSettings().value(QStringLiteral("controlSurface/connect"), false).toBool());
    form->addRow(QString(), atStart);
    auto* status = new QLabel(dlg);
    status->setObjectName(QStringLiteral("surfaceStatus"));
    status->setWordWrap(true);
    form->addRow(status);
    auto showStatus = [this, status] {
        status->setText(surface_->isConnected()
                            ? tr("Connected to %1 (%2).")
                                  .arg(surface_->surfaceName(), surface_->protocol() == SurfaceProtocol::Hui ? tr("HUI") : tr("Mackie Control"))
                            : tr("Not connected."));
    };
    showStatus();
    connect(surface_, &ControlSurface::connectionChanged, status, showStatus);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
    QPushButton* connectButton = buttons->addButton(tr("Connect"), QDialogButtonBox::ActionRole);
    connectButton->setObjectName(QStringLiteral("surfaceConnect"));
    QPushButton* disconnectButton = buttons->addButton(tr("Disconnect"), QDialogButtonBox::ActionRole);
    disconnectButton->setObjectName(QStringLiteral("surfaceDisconnect"));
    connect(connectButton, &QPushButton::clicked, dlg, [this, input, output, atStart, status] {
        const QString in = input->currentData().toString(), out = output->currentData().toString();
        appSettings().setValue(QStringLiteral("controlSurface/input"), in);
        appSettings().setValue(QStringLiteral("controlSurface/output"), out);
        appSettings().setValue(QStringLiteral("controlSurface/connect"), atStart->isChecked());
        if (in.isEmpty() && out.isEmpty()) {
            status->setText(tr("Choose the surface's MIDI input and output."));
            return;
        }
        std::string err;
        if (!surface_->connectPorts(in.toStdString(), out.toStdString(), &err)) status->setText(QString::fromStdString(err));
    });
    // Another protocol chosen: kept, and a connected surface taken over in it (it was switched on the surface).
    connect(protocol, &QComboBox::currentIndexChanged, dlg, [this, protocol, showStatus] {
        const bool isHui = protocol->currentData().toString() == QLatin1String("hui");
        appSettings().setValue(QStringLiteral("controlSurface/protocol"), protocol->currentData().toString());
        surface_->setProtocol(isHui ? SurfaceProtocol::Hui : SurfaceProtocol::MackieControl);
        showStatus();
    });
    connect(disconnectButton, &QPushButton::clicked, surface_, &ControlSurface::disconnectSurface);
    connect(atStart, &QCheckBox::toggled, this, [](bool on) { appSettings().setValue(QStringLiteral("controlSurface/connect"), on); });
    connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::close);
    // OSC: Stream Deck, Loupedeck and X-keys through Bitfocus Companion's generic OSC connection, TouchOSC, QLab...
    auto* oscBox = new QGroupBox(tr("OSC (button panels, control-surface apps, show-control software and lighting desks)"), dlg);
    auto* oscForm = new QFormLayout(oscBox);
    auto* oscOn = new QCheckBox(tr("Listen for OSC messages"), oscBox);
    oscOn->setObjectName(QStringLiteral("oscEnabled"));
    oscOn->setChecked(osc_->isRunning());
    auto* oscPort = new QSpinBox(oscBox);
    oscPort->setObjectName(QStringLiteral("oscPort"));
    oscPort->setRange(1024, 65535);
    oscPort->setValue(prefs::whole(QStringLiteral("osc/port")));
    auto* oscFeedback = new QSpinBox(oscBox);
    oscFeedback->setObjectName(QStringLiteral("oscFeedbackPort"));
    oscFeedback->setRange(0, 65535);
    oscFeedback->setSpecialValueText(tr("None"));
    oscFeedback->setValue(osc_->feedbackPort());
    oscFeedback->setToolTip(tr("Playing, timecode, loop and tools' answers are sent to this port on the computer the messages come from"));
    auto* oscNetwork = new QCheckBox(tr("Accept messages from other computers"), oscBox);
    oscNetwork->setObjectName(QStringLiteral("oscNetwork"));
    oscNetwork->setChecked(prefs::toggle(QStringLiteral("osc/network")));
    oscNetwork->setToolTip(tr("Otherwise only this computer can send. Other computers send /montage/key with the key below "
                              "first; then they can play, edit with menu commands and, if allowed, run agent tools"));
    auto* oscKeyText = new QLineEdit(oscBox);
    oscKeyText->setObjectName(QStringLiteral("oscKey"));
    oscKeyText->setReadOnly(true);
    oscKeyText->setToolTip(tr("Senders on other computers send /montage/key with this first; nothing else they send is done until they have"));
    auto showOscKey = [oscKeyText, oscNetwork] {
        oscKeyText->setText(oscNetwork->isChecked() ? oscKey() : QString());
        oscKeyText->setPlaceholderText(oscNetwork->isChecked() ? QString() : tr("Only for messages from other computers"));
    };
    showOscKey();
    auto* oscTools = new QCheckBox(tr("Allow agent tools (/montage/tool/...)"), oscBox);
    oscTools->setObjectName(QStringLiteral("oscTools"));
    oscTools->setChecked(osc_->toolsAllowed());
    oscTools->setToolTip(tr("Any program that can send to the port could then run Montage's agent tools on the open project, "
                            "including ones that write files (renders, exports)"));
    auto* oscStatus = new QLabel(oscBox);
    oscStatus->setObjectName(QStringLiteral("oscStatus"));
    oscStatus->setWordWrap(true);
    auto* oscAddresses = new QPushButton(tr("Addresses…"), oscBox);
    oscAddresses->setObjectName(QStringLiteral("oscAddresses"));
    oscForm->addRow(oscOn);
    oscForm->addRow(tr("Port:"), oscPort);
    oscForm->addRow(tr("Feedback port:"), oscFeedback);
    oscForm->addRow(oscNetwork);
    oscForm->addRow(tr("Key:"), oscKeyText);
    oscForm->addRow(oscTools);
    oscForm->addRow(oscStatus);
    oscForm->addRow(oscAddresses);
    form->addRow(oscBox);
    auto showOsc = [this, oscStatus] {
        oscStatus->setText(osc_->isRunning() ? tr("Listening on port %1.").arg(osc_->port()) : tr("Not listening."));
    };
    showOsc();
    // (a computer not let in is told nothing itself: said here, to whoever is setting it up)
    connect(osc_, &OscControl::refused, dlg, [oscStatus](const QString& from, const QString& why) {
        oscStatus->setText(tr("Refused a message from %1: %2").arg(from, why));
    });
    // A setting here that a facility's file locks, or the environment overrides, cannot be changed: its box is off
    // (saying why), and a change that reaches it anyway is put back to what is in effect.
    for (const auto& [key, box] : {std::pair<const char*, QWidget*>{"osc/enabled", oscOn}, {"osc/port", oscPort}, {"osc/feedbackPort", oscFeedback},
                                   {"osc/network", oscNetwork}, {"osc/tools", oscTools}})
        if (const QString why = prefs::fixedBy(QString::fromLatin1(key)); !why.isEmpty()) {
            box->setEnabled(false);
            box->setToolTip(why);
        }
    auto keepFixed = [this, oscOn, oscPort, oscNetwork] {
        if (oscOn->isChecked() != prefs::toggle(QStringLiteral("osc/enabled")) && !mayChange(this, QStringLiteral("osc/enabled"))) {
            const QSignalBlocker block(oscOn);
            oscOn->setChecked(osc_->isRunning());
        }
        if (oscPort->value() != prefs::whole(QStringLiteral("osc/port")) && !mayChange(this, QStringLiteral("osc/port"))) {
            const QSignalBlocker block(oscPort);
            oscPort->setValue(prefs::whole(QStringLiteral("osc/port")));
        }
        if (oscNetwork->isChecked() != prefs::toggle(QStringLiteral("osc/network")) && !mayChange(this, QStringLiteral("osc/network"))) {
            const QSignalBlocker block(oscNetwork);
            oscNetwork->setChecked(prefs::toggle(QStringLiteral("osc/network")));
        }
    };
    auto applyOsc = [this, oscOn, oscPort, oscNetwork, oscStatus, oscFeedback, showOsc, keepFixed] {
        keepFixed();
        prefs::set(QStringLiteral("osc/port"), oscPort->value());
        prefs::set(QStringLiteral("osc/network"), oscNetwork->isChecked());
        QString err;
        if (oscOn->isChecked() && oscFeedback->value() == oscPort->value()) err = tr("The feedback port must differ from the port listened on.");
        if (oscNetwork->isChecked()) osc_->setKey(oscKey());
        if (!oscOn->isChecked()) osc_->stop();
        else if (err.isEmpty()) osc_->start(quint16(oscPort->value()), oscNetwork->isChecked(), &err);
        if (!err.isEmpty()) {
            // Not listening: said, and not tried again at the next start.
            const QSignalBlocker block(oscOn);
            oscOn->setChecked(false);
            osc_->stop();
        }
        prefs::set(QStringLiteral("osc/enabled"), oscOn->isChecked());
        showOsc();
        if (!err.isEmpty()) oscStatus->setText(err);
    };
    connect(oscOn, &QCheckBox::toggled, dlg, applyOsc);
    connect(oscNetwork, &QCheckBox::toggled, dlg, [oscOn, applyOsc, showOscKey] {
        showOscKey();
        if (oscOn->isChecked()) applyOsc();
    });
    connect(oscPort, &QSpinBox::editingFinished, dlg, [oscOn, applyOsc] {
        if (oscOn->isChecked()) applyOsc();
    });
    connect(oscFeedback, &QSpinBox::valueChanged, dlg, [this, oscPort, oscStatus, oscFeedback, showOsc](int port) {
        if (port != prefs::whole(QStringLiteral("osc/feedbackPort")) && !mayChange(this, QStringLiteral("osc/feedbackPort"))) {
            const QSignalBlocker block(oscFeedback);
            oscFeedback->setValue(osc_->feedbackPort());
            return;
        }
        if (port != 0 && port == oscPort->value()) return oscStatus->setText(tr("The feedback port must differ from the port listened on."));
        osc_->setFeedbackPort(quint16(port));
        prefs::set(QStringLiteral("osc/feedbackPort"), port);
        showOsc();
    });
    connect(oscTools, &QCheckBox::toggled, dlg, [this, oscTools](bool on) {
        if (on != prefs::toggle(QStringLiteral("osc/tools")) && !mayChange(this, QStringLiteral("osc/tools"))) {
            const QSignalBlocker block(oscTools);
            oscTools->setChecked(osc_->toolsAllowed());
            return;
        }
        osc_->setToolsAllowed(on);
        prefs::set(QStringLiteral("osc/tools"), on);
    });
    connect(oscAddresses, &QPushButton::clicked, dlg, [this, dlg] {
        // Every address, to copy into Companion's buttons.
        QStringList lines = {tr("Transport and editing:"),
                             QStringLiteral("  /montage/play  /montage/stop  /montage/playpause  /montage/rewind  /montage/forward"),
                             QStringLiteral("  /montage/shuttle <-1|0|1>  /montage/step <frames>  /montage/goto <timecode|seconds>"),
                             QStringLiteral("  /montage/start  /montage/end  /montage/previous_edit  /montage/next_edit"),
                             QStringLiteral("  /montage/in  /montage/out  /montage/marker [name]  /montage/loop [0|1]"),
                             QStringLiteral("  /montage/undo  /montage/redo  /montage/save  /montage/record"),
                             tr("Mixer (audio track n from 1):"),
                             QStringLiteral("  /montage/track/<n>/volume <dB>  /montage/track/<n>/mute [0|1]  /montage/track/<n>/solo [0|1]"),
                             QStringLiteral("  /montage/track/<n>/pan <-1..1>  /montage/master/volume <dB>"),
                             tr("Agent tools on the open project (one undo step each):"),
                             QStringLiteral("  /montage/tool/<name> '{\"argument\": value}'   e.g. /montage/tool/add_title '{\"text\": \"Hello\"}'"),
                             tr("Feedback: /montage/state/playing, /montage/state/timecode, /montage/state/loop, /montage/reply/<tool>, /montage/error"),
                             QString(), tr("Menu commands:")};
        for (const auto& [address, id] : osc_->commandAddresses()) lines << QStringLiteral("  %1   (%2)").arg(address, id);
        auto* list = new QDialog(dlg);
        list->setObjectName(QStringLiteral("oscAddressList"));
        list->setWindowTitle(tr("OSC Addresses"));
        list->setAttribute(Qt::WA_DeleteOnClose);
        auto* v = new QVBoxLayout(list);
        auto* text = new QPlainTextEdit(list);
        text->setReadOnly(true);
        text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        text->setPlainText(lines.join(QLatin1Char('\n')));
        v->addWidget(text);
        list->resize(760, 520);
        list->show();
    });
    // Blackmagic's Speed Editor and Editor Keyboard (HID, USB or Bluetooth).
    auto* speedBox = new QGroupBox(tr("DaVinci Resolve Speed Editor and Editor Keyboard"), dlg);
    auto* speedForm = new QFormLayout(speedBox);
    auto* speedOn = new QCheckBox(tr("Use a Speed Editor or Editor Keyboard when one is plugged in or paired"), speedBox);
    speedOn->setObjectName(QStringLiteral("speedEditorEnabled"));
    speedOn->setChecked(speedEditor_->isEnabled());
    speedOn->setToolTip(tr("DaVinci Resolve holds the device while it runs: quit it first"));
    auto* speedStatus = new QLabel(speedBox);
    speedStatus->setObjectName(QStringLiteral("speedEditorStatus"));
    speedStatus->setWordWrap(true);
    auto* speedKeys = new QPushButton(tr("Keys…"), speedBox);
    speedKeys->setObjectName(QStringLiteral("speedEditorKeys"));
    speedKeys->setToolTip(tr("What each key does (any key can do any menu command)"));
    speedForm->addRow(speedOn);
    speedForm->addRow(speedStatus);
    speedForm->addRow(speedKeys);
    form->addRow(speedBox);
    auto showSpeed = [this, speedStatus] {
        QString text;
        if (speedEditor_->isConnected()) {
            text = tr("Connected to %1").arg(speedEditor_->deviceName());
            if (speedEditor_->batteryLevel() >= 0)
                text += speedEditor_->charging() ? tr(" (battery %1 %, charging)").arg(speedEditor_->batteryLevel())
                                                 : tr(" (battery %1 %)").arg(speedEditor_->batteryLevel());
            text += QLatin1Char('.');
        } else if (!speedEditor_->isEnabled()) {
            text = tr("Off.");
        } else {
            text = speedEditor_->lastError().isEmpty() ? tr("Looking for one…") : speedEditor_->lastError();
        }
        speedStatus->setText(text);
    };
    showSpeed();
    connect(speedEditor_, &SpeedEditorControl::connectionChanged, speedStatus, showSpeed);
    connect(speedEditor_, &SpeedEditorControl::batteryChanged, speedStatus, showSpeed);
    connect(speedOn, &QCheckBox::toggled, dlg, [this, showSpeed](bool on) {
        appSettings().setValue(QStringLiteral("speedEditor/enabled"), on);
        speedEditor_->setEnabled(on);
        showSpeed();
    });
    connect(speedKeys, &QPushButton::clicked, dlg, [this, dlg] { speedEditorKeysDialog(dlg); });
    // Tangent panels.
    auto* tangentBox = new QGroupBox(tr("Tangent panels (Elements, Ripple, Wave 2, Arc)"), dlg);
    auto* tangentForm = new QFormLayout(tangentBox);
    auto* tangentOn = new QCheckBox(tr("Use Tangent panels through Tangent Hub"), tangentBox);
    tangentOn->setObjectName(QStringLiteral("tangentOn"));
    tangentOn->setChecked(tangent_->isEnabled());
    auto* tangentStatus = new QLabel(tangentBox);
    tangentStatus->setObjectName(QStringLiteral("tangentStatus"));
    tangentStatus->setWordWrap(true);
    tangentForm->addRow(tangentOn);
    tangentForm->addRow(tangentStatus);
    form->addRow(tangentBox);
    auto showTangent = [this, tangentStatus] {
        QString text;
        if (tangent_->isConnected())
            text = tr("Connected to Tangent Hub. Montage's controls are in %1 for Tangent Mapper.")
                       .arg(QDir::toNativeSeparators(tangent_->folder()));
        else if (!tangent_->isEnabled())
            text = tr("Off.");
        else
            text = tr("Waiting for Tangent Hub (installed with Tangent's Hub software).");
        tangentStatus->setText(text);
    };
    showTangent();
    connect(tangent_, &TangentControl::connectionChanged, tangentStatus, showTangent);
    connect(tangentOn, &QCheckBox::toggled, dlg, [this, showTangent](bool on) {
        appSettings().setValue(QStringLiteral("tangent/enabled"), on);
        tangent_->setEnabled(on);
        showTangent();
    });
    form->addRow(buttons);
    dlg->show();
    return dlg;
}

QDialog* MainWindow::speedEditorKeysDialog(QWidget* parent) {
    auto* dlg = new QDialog(parent ? parent : this);
    dlg->setObjectName(QStringLiteral("speedEditorKeysDialog"));
    dlg->setWindowTitle(tr("Speed Editor Keys"));
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    auto* v = new QVBoxLayout(dlg);
    auto* intro = new QLabel(tr("What each key does. Keys with a second function in brackets do it when pressed twice, "
                                "while they do their own thing."),
                             dlg);
    intro->setWordWrap(true);
    v->addWidget(intro);
    auto* table = new QTableWidget(int(speed::allKeys().size()), 3, dlg);
    table->setObjectName(QStringLiteral("speedEditorKeyTable"));
    table->setHorizontalHeaderLabels({tr("Key"), tr("Pressed twice"), tr("Does")});
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    // Every built-in function and menu command, by what it is called.
    QList<std::pair<QString, QString>> choices = {{QString(), tr("Nothing")}};
    for (const QString& id : SpeedEditorControl::builtIns()) choices.push_back({id, SpeedEditorControl::builtInLabel(id)});
    for (QAction* a : keymap::actions(this))
        if (const QString id = keymap::idOf(a); !id.isEmpty()) choices.push_back({id, keymap::shownMenu(a) + '/' + keymap::shownName(a)});
    int row = 0;
    for (speed::Key k : speed::allKeys()) {
        QString label = QString::fromStdString(speed::keyLabel(k));
        if (!speed::onSpeedEditor(k)) label += tr(" (Editor Keyboard)");
        table->setItem(row, 0, new QTableWidgetItem(label));
        table->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(speed::keySecondLabel(k))));
        auto* box = new QComboBox(table);
        box->setObjectName(QStringLiteral("speedKey_") + QString::fromStdString(speed::keyName(k)));
        for (const auto& [id, text] : choices) box->addItem(id == SpeedEditorControl::defaultBinding(k) ? tr("%1 (default)").arg(text) : text, id);
        const int at = box->findData(speedEditor_->binding(k));
        if (at < 0) box->addItem(speedEditor_->binding(k), speedEditor_->binding(k));  // (a command no longer there)
        box->setCurrentIndex(at >= 0 ? at : box->count() - 1);
        connect(box, &QComboBox::currentIndexChanged, dlg, [this, k, box] {
            speedEditor_->setBinding(k, box->currentData().toString());
            appSettings().setValue(QStringLiteral("speedEditor/bindings"),
                                   QString::fromUtf8(QJsonDocument(speedEditor_->bindingChanges()).toJson(QJsonDocument::Compact)));
            speedEditor_->refreshLeds();
        });
        table->setCellWidget(row, 2, box);
        ++row;
    }
    table->resizeColumnsToContents();
    v->addWidget(table);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
    QPushButton* reset = buttons->addButton(tr("Reset All"), QDialogButtonBox::ResetRole);
    reset->setObjectName(QStringLiteral("speedEditorReset"));
    connect(reset, &QPushButton::clicked, dlg, [this, table] {
        int r = 0;
        for (speed::Key k : speed::allKeys()) {
            if (auto* box = qobject_cast<QComboBox*>(table->cellWidget(r++, 2))) box->setCurrentIndex(box->findData(SpeedEditorControl::defaultBinding(k)));
        }
    });
    connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::close);
    v->addWidget(buttons);
    dlg->resize(720, 640);
    dlg->show();
    return dlg;
}

bool MainWindow::analyseTrims() {
    const Sequence* cur = state_->sequence();
    if (!cur) return false;
    if (!sequenceColorSpace(*cur).hdr()) {
        state_->message(tr("Trims are worked out from an HDR master (PQ or HLG); see Sequence Settings"), 6000);
        return false;
    }
    if (cur->trimTargets.empty()) {
        state_->message(tr("Add a trim target first (the Trims panel's +)"), 5000);
        return false;
    }
    // A copy to measure while the dialog runs.
    const Project p = state_->project();
    const Sequence s = *cur;
    const bool marked = s.inPoint >= 0 && s.outPoint >= s.inPoint;
    std::vector<ShotLight> lights;
    if (!runWithProgress(this, state_, tr("Measuring each shot's light..."), [&](const auto& progress, const auto* cancel, std::string* e) {
            return measureShotLight(p, s, marked ? s.inPoint : 0, marked ? s.outPoint + 1 : 0, lights, e, [&](double f) { progress(f); }, cancel);
        }))
        return false;
    std::vector<AutoTrim> trims;
    for (const TrimTarget& t : s.trimTargets) {
        const std::vector<AutoTrim> some = solveAutoTrims(s, t.id, lights);
        trims.insert(trims.end(), some.begin(), some.end());
    }
    FrameTime filled = 0;
    QString why;
    if (!state_->edit(tr("Analyse Trims"), [&](Project& p, Sequence& sq) {
            const edit::Result r = edit::fillAutoTrims(sq, trims, &p);
            filled = r.applied;
            why = QString::fromStdString(r.error);
            return r.ok;
        })) {
        if (!why.isEmpty()) state_->message(why, 6000);
        return false;
    }
    state_->message(tr("%n starting trim(s) from %1 shot(s) measured", "", int(filled)).arg(lights.size()), 6000);
    return true;
}

void MainWindow::setMasterBeside(bool on) {
    if (on && (!trims_ || trims_->shown().isEmpty())) {
        state_->message(tr("Pick a trim target to see beside the master"), 4000);
        on = false;
    }
    masterBeside_ = on;
    if (trims_) trims_->setMasterBeside(on);
    if (!programPanel_) return;
    if (on) {
        if (compareRef_ && compareRef_->isChecked()) {
            const QSignalBlocker b(compareRef_);
            compareRef_->setChecked(false);
        }
        if (gallery_) gallery_->wipeEnded();
        if (conformView().on()) setConformView({});
        followMasterBeside();  // (made in the background, shown when it is done)
    } else {
        programPanel_->viewer()->clearCompare();
        if (masterTwoUpShown_) programPanel_->viewer()->clearTwoUp();
        masterTwoUpShown_ = false;
    }
}

void MainWindow::setMasterSideBySide(bool on) {
    masterSideBySide_ = on;
    if (!masterBeside_ || !programPanel_) return;
    if (masterTwoUpShown_ && !on) programPanel_->viewer()->clearTwoUp();
    masterTwoUpShown_ = false;
    programPanel_->viewer()->clearCompare();
    followMasterBeside();
}

void MainWindow::followMasterBeside() {
    if (!masterBeside_ || !programPanel_) return;
    if (masterBusy_) {
        masterPending_ = true;
        return;
    }
    // (the project as it is now: an edit not yet passed to the Program monitor is passed first)
    if (syncTimer_.isActive()) {
        syncTimer_.stop();
        syncProgram();
    }
    const std::shared_ptr<const Project> project = program_->snapshot();
    const Sequence* s = state_->sequence();
    if (!project || !s) return;
    const Id seq = s->id;
    const FrameTime t = std::clamp<FrameTime>(state_->playhead(), 0, std::max<FrameTime>(0, s->duration() - 1));
    const TrimTarget* shownTarget = masterSideBySide_ && trims_ ? findTrimTarget(*s, trims_->shown().toStdString()) : nullptr;
    const std::string target = shownTarget ? shownTarget->id : std::string();
    const QString targetLabel = shownTarget ? QString::fromStdString(trimPassLabel(*s, *shownTarget)) : QString();
    const bool sideBySide = masterSideBySide_;
    masterBusy_ = true;
    masterPending_ = false;
    auto* watcher = new QFutureWatcher<std::pair<QImage, QImage>>(this);
    connect(watcher, &QFutureWatcher<std::pair<QImage, QImage>>::finished, this, [this, watcher, sideBySide, targetLabel] {
        const auto images = watcher->result();
        watcher->deleteLater();
        masterBusy_ = false;
        // (shown only while the master is still beside as it was asked for; a newer frame wanted meanwhile is made next)
        if (masterBeside_ && programPanel_ && sideBySide == masterSideBySide_ && !images.first.isNull()) {
            if (images.second.isNull()) {
                programPanel_->viewer()->setCompare(images.first, tr("Master"));
            } else {
                programPanel_->viewer()->setTwoUp(images.first, images.second, tr("Master"), targetLabel);
                masterTwoUpShown_ = true;
            }
        }
        if (masterPending_ && masterBeside_) followMasterBeside();
    });
    watcher->setFuture(QtConcurrent::run([project, seq, t, target] {
        std::pair<QImage, QImage> out;
        const Sequence* sq = project->findSequence(seq);
        if (!sq) return out;
        RenderOptions o;
        o.scale = std::min(1.0, 1280.0 / std::max(1, sq->width));
        o.displaySpace = "rec709";  // (as the Program monitor shows a target)
        out.first = renderProgramFrameRgba8(*project, *sq, t, o);
        if (!target.empty() && findTrimTarget(*sq, target)) {
            o.trimTarget = target;
            out.second = renderProgramFrameRgba8(*project, *sq, t, o);
        }
        return out;
    }));
}

bool MainWindow::analyseHdrLightLevels(bool ask) {
    const Sequence* cur = state_->sequence();
    if (!cur) return false;
    if (!sequenceColorSpace(*cur).hdr()) {
        state_->message(tr("Light levels are measured on HDR sequences (PQ or HLG); see Sequence Settings"), 6000);
        return false;
    }
    // A copy to measure while the dialog runs.
    const Project p = state_->project();
    const Sequence s = *cur;
    const bool marked = s.inPoint >= 0 && s.outPoint >= s.inPoint;
    LightLevels l;
    // PQ: HDR10+'s scenes measured in the same pass.
    const bool pq = sequenceColorSpace(s).transfer == Transfer::Pq;
    std::vector<Hdr10PlusScene> scenes;
    std::vector<AdaptiveHdrScene> adaptive;  // and adaptive HDR metadata's, over whole scenes, after
    const FrameTime from = marked ? s.inPoint : 0, to = marked ? s.outPoint + 1 : 0;
    const auto fitAdaptive = [&](const auto& progress, const auto* cancel, std::string* e) {
        FrameTime a = std::max<FrameTime>(0, from), b = to > from ? to : s.duration();
        for (const AdaptiveHdrScene& sc : s.adaptiveHdr)
            if (sc.end > a && sc.start < b) a = std::min(a, sc.start), b = std::max(b, sc.end);
        return analyseAdaptiveHdr(p, s, a, b, sequenceColorSpace(s), std::clamp(s.hdrPeakNits, 100.0, 10000.0), adaptive, e,
                                  [&](double f) { progress(0.8 + 0.2 * f); }, cancel);
    };
    if (!runWithProgress(this, state_, tr("Measuring light levels..."), [&](const auto& progress, const auto* cancel, std::string* e) {
            if (!pq)
                return measureLightLevels(p, s, from, to, l, e, 1.0, [&](double f) { progress(0.8 * f); }, cancel) && fitAdaptive(progress, cancel, e);
            // HDR10+ over whole scenes (a stretch analysed again grows to the stored scenes it cuts into), the light
            // levels over what was asked.
            const FrameTime lo = from, hi = to > from ? to : s.duration();
            FrameTime a = lo, b = hi;
            widenHdr10PlusRange(s.hdr10Plus, a, b);
            const LightMeter meter(sequenceColorSpace(s));
            const auto frame = [&](FrameTime f) {
                RenderOptions o;
                o.scale = 1.0;
                o.highQuality = true;
                Image img = renderProgramFrame(p, s, f, o);
                if (f >= lo && f < hi) meter.add(img, f, l);
                return img;
            };
            return analyseHdr10Plus(p, s, a, b, sequenceColorSpace(s), std::clamp(s.hdrPeakNits, 100.0, 10000.0), scenes, e,
                                    [&](double f) { progress(0.8 * f); }, cancel, nullptr, frame) &&
                   fitAdaptive(progress, cancel, e);
        }))
        return false;
    unsigned cll = 0, fall = 0;
    hdr10LightLevels(l, cll, fall);
    state_->apply(tr("Analyse HDR Light Levels"), [&](Project&, Sequence& sq) {
        sq.hdrMaxCll = cll, sq.hdrMaxFall = fall;
        if (pq) mergeHdr10PlusScenes(sq.hdr10Plus, scenes);  // replacing those they overlap; others stay
        mergeAdaptiveHdrScenes(sq.adaptiveHdr, adaptive);
        return edit::Result{};
    });
    const QLocale loc;
    state_->message(pq ? tr("MaxCLL %1 nits, MaxFALL %2 nits, %3 dynamic HDR metadata scenes").arg(loc.toString(cll), loc.toString(fall)).arg(scenes.size())
                       : tr("MaxCLL %1 nits, MaxFALL %2 nits").arg(loc.toString(cll), loc.toString(fall)),
                    8000);
    if (!ask) return true;
    QMessageBox box(QMessageBox::Information, tr("HDR Light Levels"),
                    tr("MaxCLL %1 nits, the brightest pixel (at %2)\nMaxFALL %3 nits, the brightest frame on average (at %4)")
                        .arg(loc.toString(cll), QString::fromStdString(formatTimecode(l.maxCllFrame, s.fps)), loc.toString(fall),
                             QString::fromStdString(formatTimecode(l.maxFallFrame, s.fps))),
                    QMessageBox::Close, this);
    box.setObjectName(QStringLiteral("hdrLightLevelsDialog"));
    QString more = tr("Saved with the sequence: HDR10 exports state them (MP4 and MOV also measure what they render).");
    if (pq)
        more += tr("\n\nDynamic HDR metadata (ST 2094-40): %n scene(s) measured, used by exports with it while the cut still matches them.", "", int(scenes.size()));
    more += tr("\n\nAdaptive HDR metadata (ST 2094-50): %n scene(s) fitted to their SDR renditions, used by exports with it and by the HDR "
               "viewer at the display's headroom while the cut still matches them.", "", int(adaptive.size()));
    if (sequenceColorSpace(s).transfer == Transfer::Pq && cll > s.hdrPeakNits + 0.5)
        more = tr("Brighter than the %1-nit mastering peak: highlights above it will be clipped or tone mapped by displays.\n\n")
                   .arg(loc.toString(qRound(s.hdrPeakNits))) + more;
    box.setInformativeText(more);
    QPushButton* go = box.addButton(tr("Go to Brightest Frame"), QMessageBox::ActionRole);
    box.exec();
    if (box.clickedButton() == go) state_->setPlayhead(l.maxCllFrame);
    return true;
}

void MainWindow::trackGroupsDialog() {
    if (!state_->sequence()) return;
    if (!trackGroups_) trackGroups_ = new TrackGroupsDialog(state_, this);
    trackGroups_->show();
    trackGroups_->raise();
    trackGroups_->activateWindow();
}

void MainWindow::watchFoldersDialog() {
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("watchFoldersDialog"));
    dlg.setWindowTitle(tr("Watch Folders"));
    auto* lay = new QVBoxLayout(&dlg);
    lay->addWidget(new QLabel(tr("Media files that arrive in these folders (a card being offloaded, renders landing) come into the "
                                 "project by themselves, in a bin named for the folder. What is there now comes in too."),
                              &dlg));
    auto* list = new QListWidget(&dlg);
    list->setObjectName(QStringLiteral("watchFolderList"));
    auto refresh = [&] {
        list->clear();
        for (const std::string& f : state_->project().watchFolders) list->addItem(QString::fromStdString(f));
    };
    refresh();
    lay->addWidget(list, 1);
    auto* row = new QHBoxLayout;
    auto* add = new QPushButton(tr("Add Folder…"), &dlg);
    auto* remove = new QPushButton(tr("Stop Watching"), &dlg);
    row->addWidget(add);
    row->addWidget(remove);
    row->addStretch();
    lay->addLayout(row);
    connect(add, &QPushButton::clicked, &dlg, [&] {
        const QString dir = QFileDialog::getExistingDirectory(&dlg, tr("Watch Folder"), appSettings().value(QStringLiteral("lastImportDir")).toString());
        if (!dir.isEmpty() && state_->addWatchFolder(dir)) refresh();
    });
    connect(remove, &QPushButton::clicked, &dlg, [&] {
        if (QListWidgetItem* it = list->currentItem(); it && state_->removeWatchFolder(it->text())) refresh();
    });
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);
    dlg.exec();
}

std::vector<Id> MainWindow::shortsSource() const {
    std::vector<Id> media;
    auto usable = [](const MediaItem* m) { return m && !m->subclipOf && m->transcript && !m->transcript->empty(); };
    for (Id id : bin_ ? bin_->selectedMedia() : std::vector<Id>{})
        if (usable(state_->project().findMedia(id))) media.push_back(id);
    if (media.empty())
        for (const MediaItem& m : state_->project().media)
            if (usable(&m)) media.push_back(m.id);
    return media;
}

std::vector<Id> MainWindow::makeShorts(const ShortsOptions& o, const ShortBuild& b, bool queue) {
    const std::vector<Id> media = shortsSource();
    if (media.empty()) {
        state_->message(tr("Transcribe a video or recording first: shorts are found from what is said"), 6000);
        return {};
    }
    auto project = std::make_shared<const Project>(state_->project());
    std::vector<ShortMoment> moments;
    if (!runWithProgress(this, state_, tr("Finding shorts..."), [&, project](const auto& progress, const auto* cancel, std::string* e) {
            moments = findShorts(*project, media, o, progress, cancel, e);
            return !moments.empty();
        }))
        return {};
    return buildShorts(moments, b, queue);
}

std::vector<Id> MainWindow::buildShorts(const std::vector<ShortMoment>& moments, const ShortBuild& b, bool queue) {
    if (moments.empty()) return {};
    // Built on a copy while the footage is read (reframing looks at every shot), then added in one undo step.
    auto work = std::make_shared<Project>(state_->project());
    std::vector<Id> made;
    std::map<Id, int> counts;
    if (!runWithProgress(this, state_, tr("Building shorts..."), [&, work](const auto& progress, const auto* cancel, std::string* e) {
            for (size_t i = 0; i < moments.size(); ++i) {
                const MediaItem* m = work->findMedia(moments[i].media);
                const std::string base = m ? QFileInfo(QString::fromStdString(m->name)).completeBaseName().toStdString() : "Short";
                const std::string name = base + " - Short " + std::to_string(++counts[moments[i].media]);
                const Id id = makeShortSequence(*work, moments[i], b, name, cancel, e);
                if (!id) return false;
                made.push_back(id);
                progress(double(i + 1) / double(moments.size()));
            }
            return true;
        }))
        return {};
    const bool ok = state_->edit(tr("Make Shorts"), [&](Project& p, Sequence&) {
        for (Id id : made) {
            p.sequences.push_back(*work->findSequence(id));
            for (const MediaItem& m : work->media)
                if (m.kind == MediaKind::Sequence && m.sequenceId == id) p.media.push_back(m);
        }
        p.nextId = std::max(p.nextId, work->nextId);
        return true;
    });
    if (!ok) return {};
    if (queue) {
        const ExportPreset* preset = findExportPreset("Social - TikTok / Reels / Shorts");
        QString folder = appSettings().value(QStringLiteral("export/lastDirectory")).toString();
        if (folder.isEmpty() || !QDir(folder).exists()) folder = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        if (folder.isEmpty()) folder = QDir::homePath();
        for (Id id : made) {
            const Sequence* s = state_->project().findSequence(id);
            ExportSettings st = preset ? preset->settings : ExportSettings{};
            st.burnInCaptions = !s->captionTracks.empty();
            st.path = QDir(folder).filePath(QString::fromStdString(s->name) + QStringLiteral(".mp4")).toStdString();
            queue_->add(QString::fromStdString(s->name), preset ? QString::fromStdString(preset->name) : QString(), state_->project(), id, st);
        }
        if (queueDock_) queueDock_->show();
    }
    state_->setActiveSequence(made.front());
    state_->message(queue ? tr("%n short(s) made and queued to render", "", int(made.size())) : tr("%n short(s) made", "", int(made.size())), 6000);
    return made;
}

void MainWindow::shortsDialog() {
    if (shortsSource().empty()) {
        state_->message(tr("Transcribe a video or recording first: shorts are found from what is said"), 6000);
        return;
    }
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("shortsDialog"));
    dlg.setWindowTitle(tr("Make Shorts"));
    auto* lay = new QVBoxLayout(&dlg);
    auto* form = new QFormLayout;
    lay->addLayout(form);
    QSettings st = appSettings();
    auto* count = new QSpinBox(&dlg);
    count->setObjectName(QStringLiteral("shortsCount"));
    count->setRange(1, 30);
    count->setValue(st.value(QStringLiteral("shorts/count"), 5).toInt());
    form->addRow(tr("How many:"), count);
    auto* shortest = new QSpinBox(&dlg), *longest = new QSpinBox(&dlg);
    shortest->setObjectName(QStringLiteral("shortsMin"));
    longest->setObjectName(QStringLiteral("shortsMax"));
    shortest->setRange(1, 600);
    longest->setRange(1, 600);
    shortest->setSuffix(tr(" s"));
    longest->setSuffix(tr(" s"));
    shortest->setValue(st.value(QStringLiteral("shorts/min"), 15).toInt());
    longest->setValue(st.value(QStringLiteral("shorts/max"), 60).toInt());
    auto* range = new QHBoxLayout;
    range->addWidget(shortest);
    range->addWidget(new QLabel(tr("to"), &dlg));
    range->addWidget(longest);
    form->addRow(tr("Length:"), range);
    auto* shape = new QComboBox(&dlg);
    shape->setObjectName(QStringLiteral("shortsShape"));
    shape->addItem(tr("Vertical 9:16 (TikTok, Reels, Shorts)"), QSize(9, 16));
    shape->addItem(tr("Square 1:1"), QSize(1, 1));
    shape->addItem(tr("Portrait 4:5"), QSize(4, 5));
    shape->addItem(tr("Widescreen 16:9"), QSize(16, 9));
    shape->setCurrentIndex(std::clamp(st.value(QStringLiteral("shorts/shape"), 0).toInt(), 0, 3));
    form->addRow(tr("Shape:"), shape);
    auto* looks = new QComboBox(&dlg);
    looks->setObjectName(QStringLiteral("shortsLook"));
    looks->addItem(tr("No captions"), QString());
    for (const CaptionLook& l : captionLooks()) looks->addItem(language::engine(l.name), QString::fromStdString(l.id));
    const int look = looks->findData(st.value(QStringLiteral("shorts/look"), QStringLiteral("creator_pop")).toString());
    looks->setCurrentIndex(look < 0 ? 0 : look);
    form->addRow(tr("Captions:"), looks);
    auto* topic = new QLineEdit(&dlg);
    topic->setPlaceholderText(tr("Optional: what they should be about, e.g. \"pricing, customers\""));
    form->addRow(tr("Topic:"), topic);
    auto* fillers = new QCheckBox(tr("Cut filler words"), &dlg), *pauses = new QCheckBox(tr("Shorten pauses"), &dlg);
    auto* hook = new QCheckBox(tr("Show the opening line as a title"), &dlg), *follow = new QCheckBox(tr("Keep the speaker in frame"), &dlg);
    fillers->setChecked(st.value(QStringLiteral("shorts/fillers"), true).toBool());
    pauses->setChecked(st.value(QStringLiteral("shorts/pauses"), true).toBool());
    hook->setChecked(st.value(QStringLiteral("shorts/hook"), false).toBool());
    follow->setChecked(st.value(QStringLiteral("shorts/follow"), true).toBool());
    for (QCheckBox* c : {fillers, pauses, hook, follow}) form->addRow(QString(), c);
    auto* find = new QPushButton(tr("Find Moments"), &dlg);
    find->setObjectName(QStringLiteral("shortsFind"));
    lay->addWidget(find);
    auto* table = new QTableWidget(0, 4, &dlg);
    table->setObjectName(QStringLiteral("shortsTable"));
    table->setHorizontalHeaderLabels({tr("Use"), tr("Length"), tr("Score"), tr("Opening line")});
    table->horizontalHeader()->setStretchLastSection(true);
    table->verticalHeader()->hide();
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setMinimumSize(560, 200);
    lay->addWidget(table, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dlg);
    QPushButton* create = buttons->addButton(tr("Create Sequences"), QDialogButtonBox::AcceptRole);
    QPushButton* createQueue = buttons->addButton(tr("Create and Queue"), QDialogButtonBox::AcceptRole);
    create->setObjectName(QStringLiteral("shortsCreate"));
    createQueue->setObjectName(QStringLiteral("shortsCreateQueue"));
    create->setEnabled(false);
    createQueue->setEnabled(false);
    lay->addWidget(buttons);
    std::vector<ShortMoment> moments;
    bool queue = false;
    connect(find, &QPushButton::clicked, &dlg, [&] {
        ShortsOptions o;
        o.count = count->value();
        o.minSeconds = std::min(shortest->value(), longest->value());
        o.maxSeconds = std::max(shortest->value(), longest->value());
        o.topic = topic->text().toStdString();
        o.fillers.custom = state_->project().fillerWords;
        auto project = std::make_shared<const Project>(state_->project());
        const std::vector<Id> media = shortsSource();
        moments.clear();
        runWithProgress(&dlg, state_, tr("Finding shorts..."), [&, project](const auto& progress, const auto* cancel, std::string* e) {
            moments = findShorts(*project, media, o, progress, cancel, e);
            return !moments.empty();
        });
        table->setRowCount(int(moments.size()));
        for (int r = 0; r < int(moments.size()); ++r) {
            const ShortMoment& m = moments[size_t(r)];
            auto* use = new QTableWidgetItem;
            use->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            use->setCheckState(Qt::Checked);
            table->setItem(r, 0, use);
            table->setItem(r, 1, new QTableWidgetItem(tr("%1 s").arg(m.out - m.in, 0, 'f', 0)));
            table->setItem(r, 2, new QTableWidgetItem(QString::number(m.score, 'f', 2)));
            auto* line = new QTableWidgetItem(QString::fromStdString(m.hookLine));
            line->setToolTip(QString::fromStdString(m.text));
            table->setItem(r, 3, line);
        }
        table->resizeColumnsToContents();
        create->setEnabled(!moments.empty());
        createQueue->setEnabled(!moments.empty());
    });
    connect(create, &QPushButton::clicked, &dlg, [&] { queue = false; });
    connect(createQueue, &QPushButton::clicked, &dlg, [&] { queue = true; });
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;
    st.setValue(QStringLiteral("shorts/count"), count->value());
    st.setValue(QStringLiteral("shorts/min"), shortest->value());
    st.setValue(QStringLiteral("shorts/max"), longest->value());
    st.setValue(QStringLiteral("shorts/shape"), shape->currentIndex());
    st.setValue(QStringLiteral("shorts/look"), looks->currentData().toString());
    st.setValue(QStringLiteral("shorts/fillers"), fillers->isChecked());
    st.setValue(QStringLiteral("shorts/pauses"), pauses->isChecked());
    st.setValue(QStringLiteral("shorts/hook"), hook->isChecked());
    st.setValue(QStringLiteral("shorts/follow"), follow->isChecked());
    std::vector<ShortMoment> chosen;
    for (int r = 0; r < table->rowCount(); ++r)
        if (table->item(r, 0)->checkState() == Qt::Checked) chosen.push_back(moments[size_t(r)]);
    ShortBuild b;
    const QSize aspect = shape->currentData().toSize();
    b.aspectW = aspect.width();
    b.aspectH = aspect.height();
    b.captionLook = looks->currentData().toString().toStdString();
    b.removeFillers = fillers->isChecked();
    b.removePauses = pauses->isChecked();
    b.hookTitle = hook->isChecked();
    b.reframe = follow->isChecked();
    b.fillers.custom = state_->project().fillerWords;
    buildShorts(chosen, b, queue);
}

int MainWindow::addBroll(double coverage) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    if (!visualSearchAvailable()) {
        state_->message(tr("This build of Montage cannot search footage (no ONNX Runtime)"));
        return 0;
    }
    // The footage to choose from: the videos selected in the bin, or every video the sequence does not use.
    std::vector<Id> media;
    for (Id id : bin_ ? bin_->selectedMedia() : std::vector<Id>{})
        if (const MediaItem* m = state_->project().findMedia(id); m && m->kind == MediaKind::Video) media.push_back(id);
    if (media.empty()) {
        std::vector<Id> used;
        for (TrackRef r : allTracks(*s))
            for (const Clip& c : trackAt(*s, r)->clips) used.push_back(c.mediaId);
        for (const MediaItem& m : state_->project().media)
            if (m.kind == MediaKind::Video && std::find(used.begin(), used.end(), m.id) == used.end()) media.push_back(m.id);
    }
    if (media.empty()) {
        state_->message(tr("Import some footage to cut away to"));
        return 0;
    }
    if (!ensureModelPack(this, visualModel(), tr("Add B-Roll"), tr("Matching footage to what is said uses CLIP, which runs on this computer.")))
        return 0;
    if (!indexVideos(state_, media, this)) return 0;
    std::string err;
    auto clip = ClipModel::load(&err);
    if (!clip) {
        state_->message(QString::fromStdString(err), 6000);
        return 0;
    }
    BrollOptions o;
    o.coverage = coverage;
    const std::vector<BrollPick> picks = planBroll(state_->project(), *s, media, [&](const std::string& t) { return clip->text(t); }, o, &err);
    if (picks.empty()) {
        state_->message(QString::fromStdString(err), 6000);
        return 0;
    }
    int n = 0;
    state_->apply(tr("Add B-Roll"), [&](Project& p, Sequence& sq) {
        edit::Result r = placeBroll(p, sq, picks, 1);
        n = int(r.created.size());
        return r;
    });
    if (n) state_->message(tr("%n cutaway(s) added on V2", "", n), 5000);
    return n;
}

void MainWindow::highlightsDialog() {
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Make Highlights"));
    dlg.setObjectName(QStringLiteral("makeHighlightsDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* secs = new QDoubleSpinBox(&dlg);
    secs->setObjectName(QStringLiteral("highlightSeconds"));
    secs->setRange(5, 600);
    secs->setValue(30);
    secs->setSuffix(tr(" s"));
    form->addRow(tr("Length:"), secs);
    auto* look = new QLineEdit(&dlg);
    look->setObjectName(QStringLiteral("highlightLookFor"));
    look->setPlaceholderText(tr("Optional: what to look for, e.g. \"people dancing\""));
    form->addRow(tr("Look for:"), look);
    form->addRow(new QLabel(tr("Uses the videos selected in the Media bin, or every video. The liveliest moments (loud, moving, "
                               "or like your description) go into a new sequence in the order they happened."),
                            &dlg));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() == QDialog::Accepted) makeHighlights(secs->value(), look->text());
}

int MainWindow::cutMediaToBeat(int every, bool bars) {
    const Clip* c = musicClip();
    const std::vector<Id> media = bin_ ? bin_->selectedMedia() : std::vector<Id>{};
    if (!c || media.empty()) {
        state_->message(tr("Select a music clip on the timeline and the clips to cut to it in the bin"));
        return 0;
    }
    const Id clip = c->id, music = c->mediaId;
    auto project = std::make_shared<const Project>(state_->project());
    BeatGrid grid;
    if (!runWithProgress(this, state_, tr("Finding the beat..."), [&, project](const auto&, const auto* cancel, std::string* err) {
            return mediaBeats(*project, music, grid, cancel, err);
        }))
        return 0;
    int n = 0;
    std::string error;
    state_->apply(tr("Cut to the Beat"), [&](Project& p, Sequence& s) {
        const Clip* k = edit::clipById(s, clip);
        if (!k) return edit::Result::fail("The music clip is gone");
        const Clip copy = *k;
        edit::Result r = cutToBeat(p, s, copy, grid, media, every, bars, std::max(0, state_->targetVideoTrack()));
        n = int(r.created.size());
        error = r.error;
        return r;
    });
    if (n) state_->message(tr("%n clip(s) cut to the music at %1 BPM", "", n).arg(grid.tempo, 0, 'f', 1), 5000);
    else if (!error.empty()) state_->message(QString::fromStdString(error), 6000);
    return n;
}

bool MainWindow::fitMusicToLength(FrameTime target) {
    const Clip* c = musicClip();
    const Sequence* s = state_->sequence();
    if (!c || !s) {
        state_->message(tr("Select a music clip"));
        return false;
    }
    const Id clip = c->id, seqId = s->id;
    auto project = std::make_shared<const Project>(state_->project());
    MusicFit fit;
    if (!runWithProgress(this, state_, tr("Listening to the music..."), [&, project](const auto&, const auto* cancel, std::string* err) {
            const Sequence* sq = project->findSequence(seqId);
            const Clip* k = sq ? edit::clipById(*sq, clip) : nullptr;
            return k && analyzeMusicFit(*project, *sq, *k, target, fit, cancel, err);
        }))
        return false;
    QString error;
    const bool ok = state_->apply(tr("Fit Music to Length"), [&](Project& p, Sequence& sq) {
        edit::Result r = applyMusicFit(p, sq, clip, fit);
        if (!r.ok) error = QString::fromStdString(r.error);
        return r;
    });
    if (!ok) {
        if (!error.isEmpty()) state_->message(error, 5000);
        return false;
    }
    state_->message(tr("The music now lasts %1 s (%n join(s))", "", int(fit.segments.size()) - 1).arg(fit.duration, 0, 'f', 1), 6000);
    return true;
}

void MainWindow::fitMusicDialog() {
    const Sequence* s = state_->sequence();
    const Clip* c = musicClip();
    if (!s || !c) {
        state_->message(tr("Select a music clip"));
        return;
    }
    const double fps = s->fpsValue();
    // Suggested lengths: In to Out, the picture, and the clip's own.
    FrameTime picture = 0;
    for (const Track& t : s->videoTracks)
        for (const Clip& k : t.clips) picture = std::max(picture, k.end());
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Fit Music to Length"));
    dlg.setObjectName(QStringLiteral("fitMusicDialog"));
    auto* lay = new QVBoxLayout(&dlg);
    auto* intro = new QLabel(tr("Shortens or lengthens \"%1\" by whole bars where the music repeats itself, keeping its "
                                "start and its ending. Joins are crossfaded on the beat.").arg(QString::fromStdString(c->name)), &dlg);
    intro->setWordWrap(true);
    lay->addWidget(intro);
    auto* form = new QFormLayout;
    auto* length = new QDoubleSpinBox(&dlg);
    length->setObjectName(QStringLiteral("fitMusicLength"));
    length->setRange(5, 3600);
    length->setDecimals(2);
    length->setSuffix(tr(" s"));
    auto* preset = new QComboBox(&dlg);
    if (s->inPoint >= 0 && s->outPoint > s->inPoint) preset->addItem(tr("In to Out"), double(s->outPoint - s->inPoint + 1) / fps);
    if (picture > 0) preset->addItem(tr("The picture"), double(picture - c->start) / fps);
    for (int secs : {15, 30, 60}) preset->addItem(tr("%1 s").arg(secs), double(secs));
    connect(preset, &QComboBox::currentIndexChanged, &dlg, [preset, length](int i) { length->setValue(preset->itemData(i).toDouble()); });
    length->setValue(preset->count() ? preset->itemData(0).toDouble() : double(c->duration) / fps);
    form->addRow(tr("Length:"), length);
    form->addRow(tr("Use:"), preset);
    lay->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    fitMusicToLength(FrameTime(std::llround(length->value() * fps)));
}

bool MainWindow::swapClip(bool withNext) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    // The selected clip (a video one first), else the one under the playhead.
    const Clip* c = nullptr;
    for (Id id : state_->selectedClips()) {
        const auto loc = edit::locate(*s, id);
        if (loc && (!c || loc->track.kind == TrackKind::Video)) c = edit::clipById(*s, id);
        if (c && loc && loc->track.kind == TrackKind::Video) break;
    }
    if (!c) c = clipForCommand();
    if (!c) {
        state_->message(tr("Select a clip to swap"));
        return false;
    }
    const Id id = c->id;
    const std::vector<Id> keep(state_->selectedClips().begin(), state_->selectedClips().end());
    const bool ok = state_->apply(withNext ? tr("Swap with Next Clip") : tr("Swap with Previous Clip"),
                                  [id, withNext](Project& p, Sequence& sq) { return edit::swapClip(p, sq, id, withNext); });
    if (ok) state_->setSelection(keep.empty() ? std::vector<Id>{id} : keep);
    return ok;
}

bool MainWindow::sortClips(edit::SortKey key, bool descending) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    // The selected clips on the track of the first (a video one first), else the target video track's.
    std::optional<TrackRef> track;
    for (Id id : state_->selectedClips())
        if (const auto loc = edit::locate(*s, id); loc && (!track || (track->kind != TrackKind::Video && loc->track.kind == TrackKind::Video)))
            track = loc->track;
    std::vector<Id> clips;
    if (track)
        for (Id id : state_->selectedClips())
            if (const auto loc = edit::locate(*s, id); loc && loc->track == *track) clips.push_back(id);
    if (clips.size() < 2) {
        clips.clear();
        track = TrackRef{TrackKind::Video, state_->targetVideoTrack()};
    }
    const TrackRef on = *track;
    const std::vector<Id> keep(state_->selectedClips().begin(), state_->selectedClips().end());
    const bool ok = state_->apply(tr("Sort Clips"), [&](Project& p, Sequence& sq) { return edit::sortClips(p, sq, on, clips, key, descending); });
    if (ok) state_->setSelection(keep, false);
    return ok;
}

void MainWindow::speedRamp(const std::string& preset, const QString& name) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    // Each selected clip once (its linked sound follows it).
    std::vector<Id> clips;
    for (Id id : state_->selectedClips()) {
        const Clip* c = edit::clipById(*s, id);
        if (!c || c->isGenerator()) continue;
        const std::vector<Id> group = edit::linkedClips(*s, id);
        if (std::none_of(clips.begin(), clips.end(), [&](Id done) { return std::find(group.begin(), group.end(), done) != group.end(); }))
            clips.push_back(id);
    }
    if (clips.empty()) {
        state_->message(tr("Select clips to ramp"));
        return;
    }
    state_->apply(preset == "none" ? name : tr("Speed Ramp: %1").arg(name), [clips, preset](Project& p, Sequence& sq) {
        edit::Result last;
        bool any = false;
        for (Id id : clips) {
            last = edit::applySpeedRamp(p, sq, id, preset);
            any |= last.ok;
        }
        return any ? edit::Result{} : last;
    });
}

std::vector<Id> MainWindow::extendClip(Id clipId, FrameTime frames, bool ripple) {
    const Sequence* s = state_->sequence();
    const Clip* c = s ? edit::clipById(*s, clipId) : nullptr;
    const auto loc = s ? edit::locate(*s, clipId) : std::nullopt;
    if (!c || !loc || loc->track.kind != TrackKind::Video || frames <= 0) {
        state_->message(tr("Select a video clip to extend"));
        return {};
    }
    // How the picture moves at the end, and the room under the linked sound, measured off the UI thread.
    const Project p = state_->project();
    const Sequence seq = *s;
    const Clip clip = *c;
    std::vector<Clip> sounds;
    for (Id id : edit::linkedClips(seq, clipId))
        if (const auto l = edit::locate(seq, id); l && l->track.kind == TrackKind::Audio) sounds.push_back(*edit::clipById(seq, id));
    EndMotion motion;
    std::vector<RoomToneProfile> rooms(sounds.size());
    if (!runWithProgress(this, state_, tr("Measuring the end of the shot..."), [&](const auto& progress, const auto* cancel, std::string* e) {
            if (!measureEndMotion(p, seq, clip, motion, e, [&](double f) { progress(f * 0.7); }, cancel)) return false;
            for (size_t i = 0; i < sounds.size(); ++i) clipRoomTone(p, seq, sounds[i], rooms[i], nullptr);  // silence: no fill
            return true;
        }))
        return {};
    // The room tone files, beside the project.
    const QString project = state_->filePath();
    const QString folder = (project.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::MusicLocation) + QStringLiteral("/Montage")
                                              : QFileInfo(project).absolutePath()) +
                           QStringLiteral("/Room Tone");
    QStringList files;
    std::vector<size_t> filled;
    for (size_t i = 0; i < sounds.size(); ++i) {
        if (!rooms[i].valid()) continue;
        QDir().mkpath(folder);
        QString path;
        int n = 1;
        do path = folder + '/' + QString::fromStdString(seq.name) + QStringLiteral(" Room Tone %1.wav").arg(n++);
        while (QFileInfo::exists(path));
        const int64_t samples = int64_t(std::llround(double(frames) / seq.fpsValue() * rooms[i].sampleRate));
        if (!writeStereoWav(path.toStdString(), synthesizeRoomTone(rooms[i], samples, uint32_t(clipId + i)), rooms[i].sampleRate)) continue;
        files << path;
        filled.push_back(i);
    }
    const std::vector<Id> media = files.isEmpty() ? std::vector<Id>{} : state_->importFiles(files, nullptr, QStringLiteral("Room Tone"));
    std::vector<Id> made;
    std::string err;
    const bool ok = state_->edit(tr("Extend Clip"), [&](Project& pr, Sequence& sq) {
        Id video = 0;
        if (!montage::extendClip(pr, sq, clipId, frames, motion, ripple, &video, &err)) return false;
        made.push_back(video);
        const Id group = pr.newId();
        edit::clipById(sq, video)->linkGroup = group;
        for (size_t k = 0; k < filled.size() && k < media.size(); ++k) {
            const auto l = edit::locate(sq, sounds[filled[k]].id);
            const Clip* a = edit::clipById(sq, sounds[filled[k]].id);
            if (!l || !a) continue;
            const FrameTime at = a->end();
            const Track* tr = trackAt(sq, l->track);
            const bool free = std::none_of(tr->clips.begin(), tr->clips.end(), [&](const Clip& o) { return o.start < at + frames && o.end() > at; });
            if (!free || !edit::placeMedia(pr, sq, media[k], at, 0, frames, {TrackKind::Video, 0}, l->track, false).ok) continue;
            for (Clip& o : trackAt(sq, l->track)->clips)
                if (o.start == at && o.mediaId == media[k]) {
                    o.linkGroup = group;
                    made.push_back(o.id);
                }
        }
        return true;
    });
    if (!ok) {
        state_->message(QString::fromStdString(err), 6000);
        return {};
    }
    state_->message(motion.samples ? tr("Extended %1 by %2, carrying on its motion").arg(QString::fromStdString(clip.name),
                                                                                         QString::fromStdString(formatTimecode(frames, seq.fps)))
                                   : tr("Extended %1 by %2 (held)").arg(QString::fromStdString(clip.name),
                                                                         QString::fromStdString(formatTimecode(frames, seq.fps))),
                    5000);
    return made;
}

bool MainWindow::addFrameHold() {
    const Clip* c = clipForCommand();
    if (!c) {
        state_->message(tr("Put the playhead over a video clip"));
        return false;
    }
    const Id id = c->id;
    const FrameTime t = state_->playhead();
    return state_->apply(tr("Add Frame Hold"), [id, t](Project& p, Sequence& s) { return edit::addFrameHold(p, s, id, t); });
}

bool MainWindow::replaceWithSource() {
    const Sequence* s = state_->sequence();
    const MediaItem* m = state_->project().findMedia(state_->sourceMedia());
    if (!s || !m) {
        state_->message(tr("Load a clip in the Source monitor first"));
        return false;
    }
    const Clip* target = nullptr;
    if (const Clip* sel = state_->primaryClip()) target = sel;
    if (!target) target = clipForCommand();
    if (!target) {
        state_->message(tr("Select the clip to replace"));
        return false;
    }
    // The source In goes to the clip's start; without one, the Source monitor's frame goes to the playhead.
    const bool byIn = state_->sourceIn() >= 0;
    const double align = byIn ? double(state_->sourceIn()) : double(source_->position());
    const FrameTime at = byIn || !target->contains(state_->playhead()) ? target->start : state_->playhead();
    const Id id = target->id, media = m->id;
    return state_->apply(tr("Replace with Source Clip"),
                         [=](Project& p, Sequence& sq) { return edit::replaceClip(p, sq, id, media, align, at); });
}

bool MainWindow::replaceSourceOfSelected(Id media, bool byTimecode) {
    const std::vector<Id> sel = state_->selectedClips();
    if (sel.empty()) {
        state_->message(tr("Select the clips to repoint"));
        return false;
    }
    return state_->apply(tr("Replace Source of Selected"),
                         [=](Project& p, Sequence& sq) { return edit::replaceSources(p, sq, sel, media, byTimecode); });
}

QDialog* MainWindow::replaceSourceDialog() {
    if (state_->selectedClips().empty() || state_->project().media.empty()) {
        state_->message(tr("Select the clips to repoint"));
        return nullptr;
    }
    auto* dlg = new QDialog(this);
    dlg->setObjectName(QStringLiteral("replaceSourceDialog"));
    dlg->setWindowTitle(tr("Replace Source of Selected"));
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    auto* v = new QVBoxLayout(dlg);
    v->addWidget(new QLabel(tr("Point the %n selected clip(s) at:", "", int(state_->selectedClips().size())), dlg));
    auto* item = new QComboBox(dlg);
    item->setObjectName(QStringLiteral("replaceSourceItem"));
    for (const MediaItem& m : state_->project().media) {
        QString label = QString::fromStdString(m.name);
        if (!m.bin.empty()) label += QStringLiteral("  (%1)").arg(QString::fromStdString(m.bin));
        item->addItem(label, QVariant::fromValue(qulonglong(m.id)));
    }
    if (const int at = item->findData(QVariant::fromValue(qulonglong(state_->sourceMedia()))); at >= 0) item->setCurrentIndex(at);
    v->addWidget(item);
    auto* same = new QRadioButton(tr("Keep each clip's source times"), dlg);
    same->setObjectName(QStringLiteral("replaceSourceTimes"));
    auto* tc = new QRadioButton(tr("Match by timecode"), dlg);
    tc->setObjectName(QStringLiteral("replaceSourceTimecode"));
    same->setChecked(true);
    v->addWidget(same);
    v->addWidget(tc);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dlg);
    v->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dlg, [this, dlg, item, tc] {
        if (replaceSourceOfSelected(Id(item->currentData().toULongLong()), tc->isChecked())) dlg->accept();
    });
    return dlg;
}

bool MainWindow::nestInToOut(const QString& name) {
    const Sequence* s = state_->sequence();
    if (!s || s->inPoint < 0 || s->outPoint < 0) {
        state_->message(tr("Mark In and Out on the timeline first"));
        return false;
    }
    const FrameTime a = s->inPoint, b = s->outPoint + 1;  // (Out is the last frame in)
    const std::string n = name.toStdString();
    return state_->apply(tr("Nest In to Out"), [=](Project& p, Sequence& sq) { return edit::nestRange(p, sq, a, b, allTracks(sq), n); });
}

int MainWindow::extractSoundToFiles(const QString& folder) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    std::vector<Id> clips;
    for (Id id : edit::expandLinks(*s, state_->selectedClips()))
        if (const auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio) clips.push_back(id);
    if (clips.empty()) {
        state_->message(tr("Select clips with sound"));
        return 0;
    }
    QDir().mkpath(folder);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    int written = 0;
    QString failure;
    for (Id id : clips) {
        const Clip* c = edit::clipById(*s, id);
        QString base = QString::fromStdString(c->name).replace(QRegularExpression(QStringLiteral("[^\\w\\- ]")), QStringLiteral("_"));
        if (base.isEmpty()) base = tr("Clip");
        QString path = QDir(folder).filePath(base + QStringLiteral(".wav"));
        for (int n = 2; QFileInfo::exists(path); ++n) path = QDir(folder).filePath(QStringLiteral("%1 %2.wav").arg(base).arg(n));
        std::string err;
        if (!extractClipSound(state_->project(), *s, id, path.toStdString(), &err)) {
            failure = QString::fromStdString(err);
            break;
        }
        ++written;
    }
    QApplication::restoreOverrideCursor();
    if (!failure.isEmpty()) {
        state_->message(tr("Extracting the sound failed: %1").arg(failure), 6000);
        return -1;
    }
    state_->message(tr("Wrote %n sound file(s) to %1", "", written).arg(QDir::toNativeSeparators(folder)), 5000);
    return written;
}

bool MainWindow::fitToFill() {
    const Sequence* s = state_->sequence();
    const MediaItem* m = state_->project().findMedia(state_->sourceMedia());
    if (!s || !m) {
        state_->message(tr("Load a clip in the Source monitor first"));
        return false;
    }
    if (state_->sourceIn() < 0 || state_->sourceOut() < 0 || s->inPoint < 0 || s->outPoint < 0) {
        state_->message(tr("Fit to Fill needs In and Out marked in both the Source monitor and the timeline"));
        return false;
    }
    const TrackRef vt{TrackKind::Video, std::min(state_->targetVideoTrack(), int(s->videoTracks.size()) - 1)};
    const TrackRef at{TrackKind::Audio, std::min(state_->targetAudioTrack(), int(s->audioTracks.size()) - 1)};
    const double in = double(state_->sourceIn()), out = double(state_->sourceOut());
    const FrameTime tin = s->inPoint, tout = s->outPoint;
    const Id media = m->id;
    return state_->apply(tr("Fit to Fill"), [=](Project& p, Sequence& sq) { return edit::fitToFill(p, sq, media, in, out, tin, tout, vt, at); });
}

int MainWindow::renderInToOut() {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) return 0;
    const FrameTime from = s->inPoint >= 0 ? s->inPoint : 0;
    const FrameTime to = s->outPoint >= 0 ? std::min(s->outPoint, s->duration() - 1) : s->duration() - 1;
    if (to < from) return 0;
    auto project = std::make_shared<const Project>(state_->project());
    const Id seqId = s->id;
    startGraphicsNow();
    RenderOptions o = program_->renderOptions();
    o.gpu = program_->gpuRendering();  // (as the Program monitor draws them)
    int rendered = 0;
    const bool ok = runWithProgress(this, state_, tr("Rendering previews..."), [&, project, seqId](const auto& progress, const auto* cancel, std::string*) {
        const Sequence* sq = project->findSequence(seqId);
        if (!sq) return false;
        rendered = renderToCache(*project, *sq, from, to, o, RenderCache::instance(), progress, cancel);
        return rendered >= 0;
    });
    refreshRenderBar(true);
    if (!ok) return -1;
    state_->message(rendered ? tr("Rendered %n frame(s)", "", rendered) : tr("Everything there is already rendered"), 4000);
    return rendered;
}

void MainWindow::setBackgroundRender(bool on) {
    backgroundRender_ = on;
    appSettings().setValue("render/background", on);
    stopBackgroundRender();
}

void MainWindow::setBackgroundRenderDelay(int ms) {
    backgroundTimer_.setInterval(std::max(0, ms));
    stopBackgroundRender();
}

void MainWindow::stopBackgroundRender() {
    if (backgroundCancel_) *backgroundCancel_ = true;
    backgroundTimer_.stop();
    if (backgroundRender_) backgroundTimer_.start();
}

void MainWindow::startBackgroundRender() {
    const Sequence* s = state_->sequence();
    if (!backgroundRender_ || !s || backgroundBusy_) return;
    if (program_->isPlaying()) {
        backgroundTimer_.start();
        return;
    }
    auto ranges = rangesToRender(*s);
    if (ranges.empty()) return;
    auto project = std::make_shared<const Project>(state_->project());
    const Id seqId = s->id;
    startGraphicsNow();
    RenderOptions o = program_->renderOptions();
    o.gpu = program_->gpuRendering();
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    backgroundCancel_ = cancel;
    backgroundBusy_ = true;
    auto* watcher = new QFutureWatcher<int>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, cancel] {
        const int rendered = watcher->result();
        watcher->deleteLater();
        backgroundBusy_ = false;
        if (backgroundCancel_ == cancel) backgroundCancel_.reset();
        if (rendered > 0) refreshRenderBar();
        if (rendered < 0 && backgroundRender_ && !backgroundTimer_.isActive()) backgroundTimer_.start();  // stopped: try again later
    });
    watcher->setFuture(QtConcurrent::run(longWork(), [project, seqId, o, ranges, cancel] {
        const Sequence* sq = project->findSequence(seqId);
        if (!sq) return 0;
        int total = 0;
        for (const auto& [a, b] : ranges) {
            const int n = renderToCache(*project, *sq, a, std::min(b, sq->duration()) - 1, o, RenderCache::instance(), {}, cancel.get());
            if (n < 0) return -1;
            total += n;
        }
        return total;
    }));
}

void MainWindow::deleteRenderFiles() {
    RenderCache::instance().clear();
    timeline_->setRenderedRanges({});
    state_->message(tr("Render files deleted"), 3000);
}

void MainWindow::refreshRenderBar(bool wait) {
    const Sequence* s = state_->sequence();
    const int generation = ++renderBarGeneration_;
    if (!s || RenderCache::instance().count() == 0) {
        timeline_->setRenderedRanges({});
        return;
    }
    // Keys for every frame take a moment on long timelines: worked out off the UI thread.
    auto project = std::make_shared<const Project>(state_->project());
    const Id seqId = s->id;
    const RenderOptions o = program_->renderOptions();
    auto work = [project, seqId, o] {
        const Sequence* sq = project->findSequence(seqId);
        return sq ? cachedRanges(*project, *sq, 0, sq->duration(), o, RenderCache::instance())
                  : std::vector<std::pair<FrameTime, FrameTime>>{};
    };
    if (wait) {
        timeline_->setRenderedRanges(work());
        return;
    }
    auto* watcher = new QFutureWatcher<std::vector<std::pair<FrameTime, FrameTime>>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation] {
        if (generation == renderBarGeneration_) timeline_->setRenderedRanges(watcher->result());
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run(work));
}

bool MainWindow::selectNeighbourClip(int step) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    // (From the clip the keyboard is on, not a linked partner selected with it.)
    const Id on = state_->focusClip();
    const auto loc = on ? edit::locate(*s, on) : std::nullopt;
    TrackRef track = loc ? loc->track
                         : (s->videoTracks.empty() ? TrackRef{TrackKind::Audio, state_->targetAudioTrack()}
                                                   : TrackRef{TrackKind::Video, state_->targetVideoTrack()});
    const Track* t = trackAt(*s, track);
    if (!t) {
        access::announce(this, tr("No tracks"));
        return false;
    }
    const Clip* pick = nullptr;
    if (loc) {
        const auto it = std::find_if(t->clips.begin(), t->clips.end(), [&](const Clip& c) { return c.id == on; });
        const auto i = it - t->clips.begin() + step;
        if (it != t->clips.end() && i >= 0 && i < ptrdiff_t(t->clips.size())) pick = &t->clips[size_t(i)];
    } else {
        // From the playhead: the clip starting after it (or under it), else the one ending before it.
        for (const Clip& c : t->clips) {
            if (step > 0 && (c.contains(s->playhead) || c.start > s->playhead)) {
                pick = &c;
                break;
            }
            if (step < 0 && c.start < s->playhead) pick = &c;
        }
    }
    if (!pick) {
        access::announce(this, step > 0 ? tr("No clip after this on %1").arg(access::trackName(*s, track))
                                        : tr("No clip before this on %1").arg(access::trackName(*s, track)));
        return false;
    }
    const Id id = pick->id;
    const FrameTime start = pick->start;
    state_->setSelection({id});
    state_->setPlayhead(start);
    access::announce(this, access::clipDescription(*state_->sequence(), id));
    return true;
}

bool MainWindow::selectClipOnTrack(int step) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    const Id on = state_->focusClip();
    const auto loc = on ? edit::locate(*s, on) : std::nullopt;
    const TrackRef from = loc ? loc->track
                              : (s->videoTracks.empty() ? TrackRef{TrackKind::Audio, state_->targetAudioTrack()}
                                                        : TrackRef{TrackKind::Video, state_->targetVideoTrack()});
    const Clip* current = loc ? edit::clipById(*s, on) : nullptr;
    const FrameTime at = current ? current->start : s->playhead;
    const std::vector<TrackRef> shown = timeline_->shownTracks();
    const auto it = std::find(shown.begin(), shown.end(), from);
    // (From a track not shown, inside a closed folder: the first track shown going down, the last going up.)
    const ptrdiff_t base = it != shown.end() ? it - shown.begin() : step > 0 ? -1 : ptrdiff_t(shown.size());
    const auto i = base + step;
    if (i < 0 || i >= ptrdiff_t(shown.size())) {
        access::announce(this, step < 0 ? tr("No track above") : tr("No track below"));
        return false;
    }
    const TrackRef to = shown[size_t(i)];
    if (to.kind == TrackKind::Video) state_->setTargetVideoTrack(to.index);
    else state_->setTargetAudioTrack(to.index);
    s = state_->sequence();
    const Clip* pick = edit::clipAt(*s, to, at);
    const QString track = access::trackName(*s, to);
    if (!pick) {
        state_->clearSelection();
        access::announce(this, tr("%1, no clip at %2").arg(track, timecodeString(s, at)));
        return false;
    }
    const Id id = pick->id;
    state_->setSelection({id});
    access::announce(this, access::clipDescription(*state_->sequence(), id));
    return true;
}

bool MainWindow::selectClipAtPlayhead() {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    const Clip* pick = nullptr;
    if (!s->videoTracks.empty()) pick = edit::clipAt(*s, {TrackKind::Video, state_->targetVideoTrack()}, s->playhead);
    if (!pick && !s->audioTracks.empty()) pick = edit::clipAt(*s, {TrackKind::Audio, state_->targetAudioTrack()}, s->playhead);
    if (!pick) {
        access::announce(this, tr("No clip at the playhead on the target tracks"));
        return false;
    }
    const Id id = pick->id;
    state_->setSelection({id});
    access::announce(this, access::clipDescription(*state_->sequence(), id));
    return true;
}

namespace {
// The control in a panel the keyboard lands on: the one last focused there, else its first that takes focus.
QWidget* focusTarget(QWidget* panel) {
    if (QWidget* w = panel->focusWidget(); w && w->isVisible() && w->isEnabled() && panel->isAncestorOf(w)) return w;
    if (panel->focusPolicy() & Qt::TabFocus) return panel;
    for (QWidget* w : panel->findChildren<QWidget*>())
        if ((w->focusPolicy() & Qt::TabFocus) && w->isVisibleTo(panel) && w->isEnabled()) return w;
    return panel;
}
}  // namespace

QDockWidget* MainWindow::focusPanel(int step) {
    // The timeline (null here) and the panels shown, in the order the Window menu lists them.
    std::vector<QDockWidget*> panels{nullptr};
    for (QDockWidget* d : docks_)
        if (d->isVisible() && d->widget() && !d->isFloating()) panels.push_back(d);
    for (QDockWidget* d : docks_)
        if (d->isVisible() && d->widget() && d->isFloating()) panels.push_back(d);
    int current = 0;
    if (QWidget* f = QApplication::focusWidget())
        for (size_t i = 1; i < panels.size(); ++i)
            if (panels[i]->isAncestorOf(f)) current = int(i);
    const int n = int(panels.size());
    QDockWidget* next = panels[size_t(((current + step) % n + n) % n)];
    QWidget* target = next ? focusTarget(next->widget()) : timeline_;
    if (next) next->raise();
    target->activateWindow();
    target->setFocus(Qt::OtherFocusReason);
    access::announce(this, next ? tr("%1 panel").arg(next->windowTitle()) : tr("Timeline"));
    return next;
}

QDockWidget* MainWindow::nextPanelTab() {
    QWidget* f = QApplication::focusWidget();
    QDockWidget* in = nullptr;
    for (QDockWidget* d : docks_)
        if (f && d->isAncestorOf(f)) in = d;
    if (!in) return nullptr;
    // The panels tabbed with it, in the Window menu's order, and the one after it.
    const QList<QDockWidget*> tabbed = tabifiedDockWidgets(in);
    if (tabbed.isEmpty()) return nullptr;
    std::vector<QDockWidget*> group;
    for (QDockWidget* d : docks_)
        if (d == in || tabbed.contains(d)) group.push_back(d);
    const auto it = std::find(group.begin(), group.end(), in);
    QDockWidget* next = group[size_t((it - group.begin() + 1) % ptrdiff_t(group.size()))];
    next->show();
    next->raise();
    focusTarget(next->widget())->setFocus(Qt::OtherFocusReason);
    access::announce(this, tr("%1 panel").arg(next->windowTitle()));
    return next;
}

void MainWindow::setHighContrast(bool on) {
    // (one a facility's file locks, or the environment sets, stays as it is: the menu's tick says so)
    if (on != theme::highContrast() && mayChange(this, QStringLiteral("ui/highContrast"))) {
        theme::setHighContrast(on);
        theme::saveSettings();
        theme::apply(*qApp);
    }
    if (auto* a = findChild<QAction*>(QStringLiteral("highContrast"))) a->setChecked(theme::highContrast());
}

void MainWindow::setTextScale(double scale) {
    // (the size in effect ticked, and none when it is not one of the menu's: a facility's 110 % leaves no size ticked,
    // not the one clicked)
    auto tick = [this] {
        for (const int percent : {100, 125, 150, 175, 200})
            if (auto* a = findChild<QAction*>(QStringLiteral("textSize%1").arg(percent))) a->setChecked(std::lround(theme::textScale() * 100) == percent);
    };
    if (!mayChange(this, QStringLiteral("ui/textScale"))) return tick();
    theme::setTextScale(scale);
    theme::saveSettings();
    theme::apply(*qApp);
    tick();
}

int MainWindow::selectForward(bool allTracks) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    std::optional<TrackRef> track;
    if (!allTracks) track = TrackRef{TrackKind::Video, std::min(state_->targetVideoTrack(), int(s->videoTracks.size()) - 1)};
    const auto ids = edit::clipsFrom(*s, state_->playhead(), track);
    state_->setSelection(ids);
    return int(ids.size());
}

Id MainWindow::autoReframeSequence(int aspectW, int aspectH, int speed) {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("Nothing to reframe"));
        return 0;
    }
    auto project = std::make_shared<const Project>(state_->project());
    const Id seqId = s->id;
    std::map<Id, std::vector<ReframeKey>> paths;
    const bool ok = runWithProgress(this, state_, tr("Finding the subject of each shot..."),
                                    [&, project, seqId](const auto& progress, const auto* cancel, std::string* err) {
                                        const Sequence* sq = project->findSequence(seqId);
                                        return sq && analyzeSequenceReframe(*project, *sq, speed, paths, progress, cancel, err);
                                    });
    if (!ok) return 0;
    int w = 0, h = 0;
    reframeSize(*s, aspectW, aspectH, w, h);
    Id made = 0;
    state_->edit(tr("Auto Reframe Sequence"), [&](Project& p, Sequence&) {
        made = makeReframedSequence(p, seqId, w, h, paths);
        return made != 0;
    });
    if (!made) return 0;
    state_->setActiveSequence(made);
    state_->message(tr("Reframed %n clip(s) into %1 x %2", "", int(paths.size())).arg(w).arg(h), 5000);
    return made;
}

void MainWindow::autoReframeDialog() {
    if (!state_->sequence()) return;
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Auto Reframe Sequence"));
    dlg.setObjectName(QStringLiteral("autoReframeDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* aspect = new QComboBox(&dlg);
    aspect->setObjectName(QStringLiteral("reframeAspect"));
    aspect->addItem(tr("Vertical 9:16"), QSize(9, 16));
    aspect->addItem(tr("Square 1:1"), QSize(1, 1));
    aspect->addItem(tr("Vertical 4:5"), QSize(4, 5));
    aspect->addItem(tr("Horizontal 16:9"), QSize(16, 9));
    auto* motion = new QComboBox(&dlg);
    motion->setObjectName(QStringLiteral("reframeMotion"));
    motion->addItems({tr("Slower Motion"), tr("Default"), tr("Faster Motion")});
    motion->setCurrentIndex(1);
    motion->setToolTip(tr("How closely the frame follows the subject: slower for interviews, faster for sport"));
    form->addRow(tr("Aspect ratio:"), aspect);
    form->addRow(tr("Motion:"), motion);
    auto* note = new QLabel(tr("A copy of the sequence is made at the new shape; each clip follows its subject."), &dlg);
    note->setWordWrap(true);
    form->addRow(note);
    auto* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(box, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(box);
    if (dlg.exec() != QDialog::Accepted) return;
    const QSize a = aspect->currentData().toSize();
    autoReframeSequence(a.width(), a.height(), motion->currentIndex());
}

int MainWindow::autoReframeClips(int speed) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    std::vector<Id> ids(state_->selectedClips().begin(), state_->selectedClips().end());
    if (ids.empty()) {
        state_->message(tr("Select the clips to reframe"));
        return 0;
    }
    auto project = std::make_shared<const Project>(state_->project());
    const Id seqId = s->id;
    std::map<Id, std::vector<ReframeKey>> paths;
    const bool ok = runWithProgress(this, state_, tr("Finding the subject..."), [&, project, seqId](const auto& progress, const auto* cancel, std::string* err) {
        const Sequence* sq = project->findSequence(seqId);
        if (!sq) return false;
        for (size_t i = 0; i < ids.size(); ++i) {
            const Clip* c = edit::clipById(*sq, ids[i]);
            if (!c || (cancel && cancel->load())) continue;
            std::vector<ReframeKey> path;
            const auto part = [&](double f) { progress((double(i) + f) / double(ids.size())); };
            if (analyzeClipReframe(*project, *sq, *c, speed, path, part, cancel, err)) paths[ids[i]] = std::move(path);
        }
        return !paths.empty();
    });
    if (!ok) return 0;
    state_->edit(tr("Auto Reframe"), [&](Project& p, Sequence& sq) {
        for (const auto& [id, path] : paths)
            if (Clip* c = edit::clipById(sq, id)) applyReframe(p, sq, *c, path);
        return true;
    });
    state_->message(tr("Reframed %n clip(s)", "", int(paths.size())), 4000);
    return int(paths.size());
}

void MainWindow::syncByAudio() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    // Audio clips in the selection, earliest (then lowest track) first: that one is the reference.
    struct Item {
        Id id;
        FrameTime start;
        int track;
    };
    std::vector<Item> items;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio) {
            const Clip& c = trackAt(*s, loc->track)->clips[loc->index];
            const MediaItem* m = state_->project().findMedia(c.mediaId);
            if (m && m->hasAudio && !m->path.empty() && c.speed == 1.0 && !c.reverse) items.push_back({id, c.start, loc->track.index});
        }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return std::tie(a.start, a.track) < std::tie(b.start, b.track); });
    if (items.size() < 2) {
        state_->message(tr("Select two or more clips with audio (at 100% speed) to synchronize"));
        return;
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const Clip* ref = edit::clipById(*s, items[0].id);
    AudioBufferPtr refBuf = MediaPool::instance().audio(audioKey(state_->project().findMedia(ref->mediaId)->path, ref->channels), s->sampleRate);
    std::vector<std::pair<std::vector<Id>, FrameTime>> moves;
    QStringList failed;
    const Id refGroup = ref->linkGroup;
    const QString refName = QString::fromStdString(ref->name);  // (the clips move in memory with the edit)
    for (size_t i = 1; i < items.size(); ++i) {
        const Clip* o = edit::clipById(*s, items[i].id);
        if (refGroup && o->linkGroup == refGroup) continue;
        const MediaItem* om = state_->project().findMedia(o->mediaId);
        AudioBufferPtr ob = MediaPool::instance().audio(audioKey(om->path, o->channels), s->sampleRate);
        SyncResult r = refBuf && ob ? findAudioOffset(*refBuf, *ob) : SyncResult{};
        if (!r.found) {
            failed << QString::fromStdString(o->name);
            continue;
        }
        FrameTime newStart = FrameTime(std::llround(o->sourceIn - ref->sourceIn + double(ref->start) + r.offset * s->fpsValue()));
        moves.push_back({edit::linkedClips(*s, o->id), newStart - o->start});
    }
    QApplication::restoreOverrideCursor();
    if (!moves.empty())
        state_->edit(tr("Synchronize by Audio"), [moves](Project& p, Sequence& sq) {
            for (const auto& [ids, delta] : moves) edit::moveClips(p, sq, ids, delta, 0, 0);
            return true;
        });
    if (!failed.isEmpty()) QMessageBox::information(this, tr("Synchronize"), tr("No reliable audio match for: %1").arg(failed.join(", ")));
    else state_->message(tr("Synchronized %n clip(s) to %1", "", int(moves.size())).arg(refName), 5000);
}

void MainWindow::exportInterchange(Interchange format) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    QSettings st = appSettings();
    struct Kind {
        const char* ext;
        QString title, filter;
    };
    const Kind kinds[] = {{"edl", tr("Export EDL"), tr("CMX 3600 EDL (*.edl)")},
                          {"otio", tr("Export OpenTimelineIO"), tr("OpenTimelineIO (*.otio)")},
                          {"xml", tr("Export Final Cut Pro 7 XML"), tr("Final Cut Pro 7 XML (*.xml)")},
                          {"fcpxml", tr("Export FCPXML"), tr("FCPXML 1.15 (*.fcpxml);;FCPXML 1.10 (*.fcpxml)")}};
    const Kind& k = kinds[int(format)];
    QString chosen;
    QString path = exportFileName(state_, this, k.title,
                                  st.value("lastExportDir").toString() + "/" + QString::fromStdString(s->name) + "." + k.ext,
                                  k.filter, &chosen);
    if (path.isEmpty()) return;
    // A copy with each compositing graph's clip rendered to a file beside the export.
    Project pr = state_->project();
    std::string err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool baked = bakeCompositeClips(pr, s->id, path.toStdString(), &err);
    QApplication::restoreOverrideCursor();
    if (!baked) {
        QMessageBox::warning(this, tr("Export"), QString::fromStdString(err));
        return;
    }
    const Sequence& sq = *pr.findSequence(s->id);
    const std::string text = format == Interchange::Edl ? exportEdl(pr, sq)
                             : format == Interchange::Otio ? exportOtio(pr, sq)
                             : format == Interchange::Fcp7Xml ? exportFcp7Xml(pr, sq)
                                                              : exportFcpXml(pr, sq, chosen.contains("1.10") ? "1.10" : "1.15");
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(text.data(), qint64(text.size())) != qint64(text.size())) {
        QMessageBox::warning(this, tr("Export"), tr("Cannot write %1").arg(path));
        return;
    }
    st.setValue("lastExportDir", QFileInfo(path).absolutePath());
    statusBar()->showMessage(tr("Exported %1").arg(path), 4000);
}

void MainWindow::findSimilarShots() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    // The selected video clip, else the top one under the playhead; its frame at the playhead (or its middle).
    const Clip* c = state_->primaryClip();
    if (c && !(edit::locate(*s, c->id) && edit::locate(*s, c->id)->track.kind == TrackKind::Video)) c = nullptr;
    for (int i = int(s->videoTracks.size()) - 1; !c && i >= 0; --i)
        if (const Clip* under = edit::clipAt(*s, TrackRef{TrackKind::Video, i}, s->playhead); under && under->mediaId) c = under;
    const MediaItem* m = c ? state_->project().findMedia(c->mediaId) : nullptr;
    if (!m || m->kind != MediaKind::Video) {
        statusBar()->showMessage(tr("Select a video clip, or put the playhead over one"), 5000);
        return;
    }
    const FrameTime at = c->contains(s->playhead) ? s->playhead : c->start + c->duration / 2;
    const double seconds = c->sourceFrameAt(at) / s->fpsValue();
    shotsDock_->show();
    shotsDock_->raise();
    const int n = shots_->searchSimilar(m->id, seconds);
    statusBar()->showMessage(tr("%n moment(s) like this one", "", n), 5000);
}

bool MainWindow::exportAafTo(const QString& path, QString* summary, bool picture, const AafAvidMedia& avid) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    // In the background on a copy of the project: decoding and writing the WAVs takes a while.
    auto snap = std::make_shared<Project>(state_->project());
    const Id seqId = s->id;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    auto progress = std::make_shared<std::atomic<double>>(0.0);
    QProgressDialog dlg(avid.enabled ? tr("Exporting AAF and its media...") : tr("Exporting AAF and its audio files..."), tr("Cancel"), 0, 1000, this);
    dlg.setWindowModality(Qt::WindowModal);
    dlg.setMinimumDuration(300);
    connect(&dlg, &QProgressDialog::canceled, this, [cancel] { *cancel = true; });
    struct Outcome {
        bool ok = false;
        AafExportResult result;
        std::string error;
    };
    QFutureWatcher<Outcome> watcher;
    QEventLoop loop;
    connect(&watcher, &QFutureWatcher<Outcome>::finished, &loop, &QEventLoop::quit);
    QTimer poll;
    connect(&poll, &QTimer::timeout, this, [&] { dlg.setValue(int(progress->load() * 1000)); });
    poll.start(100);
    watcher.setFuture(QtConcurrent::run(longWork(), [snap, seqId, path, cancel, progress, picture, avid]() {
        Outcome o;
        if (picture && !bakeCompositeClips(*snap, seqId, path.toStdString(), &o.error, nullptr, cancel.get())) return o;
        const Sequence* sq = snap->findSequence(seqId);
        if (!sq) return o;
        AafExportOptions options;
        options.picture = picture;
        options.avid = avid;
        o.ok = exportAaf(*snap, *sq, path.toStdString(), &o.result, [progress](double f, FrameTime) { *progress = f; }, cancel.get(),
                         &o.error, options);
        return o;
    }));
    loop.exec();
    poll.stop();
    dlg.close();
    const Outcome o = watcher.result();
    if (!o.ok) {
        if (!*cancel) QMessageBox::warning(this, tr("Export AAF"), QString::fromStdString(o.error));
        return false;
    }
    if (avid.enabled) {
        QString text = tr("%1: %2 video tracks, %3 clips, %4 dissolves; %5 audio tracks, %6 clips; %7 media files in \"%8\"")
                           .arg(QFileInfo(path).fileName())
                           .arg(o.result.videoTracks)
                           .arg(o.result.videoClips)
                           .arg(o.result.videoTransitions)
                           .arg(o.result.audioTracks)
                           .arg(o.result.clips)
                           .arg(o.result.mediaFiles.size())
                           .arg(QDir::toNativeSeparators(QString::fromStdString(o.result.mediaFolder)));
        for (const std::string& w : o.result.warnings) text += "\n" + QString::fromStdString(w);
        if (summary) *summary = text;
        return true;
    }
    QString text = o.result.mediaFiles.empty() ? QFileInfo(path).fileName() + tr(": no sound")
                                               : tr("%1: %2 audio tracks, %3 clips, %4 crossfades; %5 WAV files in \"%6\"")
                                                     .arg(QFileInfo(path).fileName())
                                                     .arg(o.result.audioTracks)
                                                     .arg(o.result.clips)
                                                     .arg(o.result.transitions)
                                                     .arg(o.result.mediaFiles.size())
                                                     .arg(QFileInfo(path).completeBaseName() + tr(" Media"));
    if (o.result.videoTracks)
        text += tr("; %1 video tracks, %2 clips, %3 dissolves linked to the original files")
                    .arg(o.result.videoTracks)
                    .arg(o.result.videoClips)
                    .arg(o.result.videoTransitions);
    for (const std::string& w : o.result.warnings) text += "\n" + QString::fromStdString(w);
    if (summary) *summary = text;
    return true;
}

void MainWindow::exportAafDialog(bool picture) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    QSettings st = appSettings();
    const QString path = exportFileName(
        state_, this, tr("Export AAF"), st.value("lastExportDir").toString() + "/" + QString::fromStdString(s->name) + ".aaf",
        tr("AAF (*.aaf)"));
    if (path.isEmpty()) return;
    st.setValue("lastExportDir", QFileInfo(path).absolutePath());
    QString summary;
    if (exportAafTo(path, &summary, picture)) statusBar()->showMessage(tr("Exported %1").arg(summary), 10000);
}

void MainWindow::exportAafWithMediaDialog() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    QSettings st = appSettings();
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Export AAF with Media"));
    dlg.setObjectName(QStringLiteral("exportAafDialog"));
    auto* v = new QVBoxLayout(&dlg);
    auto* about = new QLabel(tr("The cut's media is written as Media Composer keeps its own, MXF OP-Atom files in a new numbered "
                                "folder of \"Avid MediaFiles/MXF\" on the drive, with an AAF linked to them: the sequence opens "
                                "with its media, nothing to link or import. The picture is at the sequence's size and rate."),
                             &dlg);
    about->setWordWrap(true);
    v->addWidget(about);
    auto* form = new QFormLayout;
    auto* codec = new QComboBox(&dlg);
    codec->setObjectName(QStringLiteral("avidCodec"));
    for (const AvidCodec& c : avidCodecs()) codec->addItem(QString::fromUtf8(c.name), QString::fromUtf8(c.id));
    codec->setCurrentIndex(std::max(0, codec->findData(st.value("avidCodec", "dnxhr_sq").toString())));
    form->addRow(tr("Picture:"), codec);
    auto* handles = new QSpinBox(&dlg);
    handles->setObjectName(QStringLiteral("avidHandles"));
    handles->setRange(0, 1000);
    handles->setSuffix(tr(" frames"));
    handles->setValue(st.value("avidHandles", 30).toInt());
    form->addRow(tr("Handles:"), handles);
    auto* bake = new QCheckBox(tr("Bake grades, effects and titles in (each clip a file of its own)"), &dlg);
    bake->setObjectName(QStringLiteral("avidBake"));
    bake->setChecked(st.value("avidBake", false).toBool());
    form->addRow(QString(), bake);
    auto* drive = new QLineEdit(st.value("avidDrive").toString(), &dlg);
    drive->setObjectName(QStringLiteral("avidDrive"));
    drive->setPlaceholderText(tr("Beside the AAF"));
    auto* browse = new QPushButton(tr("Choose…"), &dlg);
    connect(browse, &QPushButton::clicked, &dlg, [&] {
        const QString d = QFileDialog::getExistingDirectory(&dlg, tr("Media Drive"), drive->text());
        if (!d.isEmpty()) drive->setText(d);
    });
    auto* row = new QHBoxLayout;
    row->addWidget(drive, 1);
    row->addWidget(browse);
    form->addRow(tr("Media drive:"), row);
    v->addLayout(form);
    auto* problem = new QLabel(&dlg);
    problem->setObjectName(QStringLiteral("avidProblem"));
    problem->setWordWrap(true);
    v->addWidget(problem);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    v->addWidget(buttons);
    // A coding the sequence cannot take (DNxHD is 1080-only, at broadcast rates) says why and cannot be chosen.
    auto check = [&, s] {
        const std::string why = avidCodecProblem(codec->currentData().toString().toStdString(), s->width, s->height, s->fpsValue());
        problem->setText(QString::fromStdString(why));
        buttons->button(QDialogButtonBox::Ok)->setEnabled(why.empty());
    };
    connect(codec, &QComboBox::currentIndexChanged, &dlg, check);
    check();
    if (dlg.exec() != QDialog::Accepted) return;
    AafAvidMedia avid;
    avid.enabled = true;
    avid.codec = codec->currentData().toString().toStdString();
    avid.handles = handles->value();
    avid.bake = bake->isChecked();
    avid.drive = drive->text().trimmed().toStdString();
    st.setValue("avidCodec", codec->currentData().toString());
    st.setValue("avidHandles", handles->value());
    st.setValue("avidBake", bake->isChecked());
    st.setValue("avidDrive", drive->text().trimmed());
    const QString path = exportFileName(
        state_, this, tr("Export AAF with Media"), st.value("lastExportDir").toString() + "/" + QString::fromStdString(s->name) + ".aaf",
        tr("AAF (*.aaf)"));
    if (path.isEmpty()) return;
    st.setValue("lastExportDir", QFileInfo(path).absolutePath());
    QString summary;
    if (exportAafTo(path, &summary, true, avid)) statusBar()->showMessage(tr("Exported %1").arg(summary), 10000);
}

void MainWindow::importTimeline() {
    QSettings st = appSettings();
    QString path = QFileDialog::getOpenFileName(this, tr("Import Timeline"), st.value("lastImportTimelineDir").toString(),
                                                tr("Timelines (*.xml *.fcpxml *.otio *.edl *.aaf *.avb *.dawproject);;Final Cut Pro 7 XML (*.xml);;"
                                                   "FCPXML (*.fcpxml);;OpenTimelineIO (*.otio);;CMX 3600 EDL (*.edl);;"
                                                   "AAF (*.aaf);;Media Composer bin (*.avb);;DAW session (*.dawproject);;"
                                                   "IMF composition (CPL*.xml ASSETMAP.xml)"));
    if (path.isEmpty()) return;
    importTimelineFrom(path);
}

void MainWindow::importImfPackage() {
    QSettings st = appSettings();
    const QString dir = QFileDialog::getExistingDirectory(this, tr("Import IMF Package"), st.value("lastImportTimelineDir").toString());
    if (dir.isEmpty()) return;
    if (!isImfPackage(dir.toStdString())) {
        QMessageBox::warning(this, tr("Import IMF Package"), tr("%1 is not an IMF package: it has no ASSETMAP.xml").arg(QDir::toNativeSeparators(dir)));
        return;
    }
    importTimelineFrom(dir);
}

void MainWindow::importTimelineFrom(QString path) {
    QSettings st = appSettings();
    // An IMF package: its folder, asset map or a composition playlist.
    const bool imf = isImfPackage(path.toStdString());
    if (!imf && QFileInfo(path).isDir()) path += "/Info.fcpxml";  // an .fcpxmld bundle
    QFile f(path);
    if (!(imf && QFileInfo(path).isDir()) && !f.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, tr("Import Timeline"), tr("Cannot read %1").arg(path));
        return;
    }
    st.setValue("lastImportTimelineDir", QFileInfo(path).absolutePath());
    const QString suffix = QFileInfo(path).suffix().toLower();
    const std::string text = suffix == QLatin1String("aaf") || suffix == QLatin1String("avb") || suffix == QLatin1String("dawproject") || imf ? std::string() : f.readAll().toStdString();
    const MediaProber prober = [](const std::string& file, MediaItem& m) { return probeMedia(file, m, nullptr); };
    const QString ext = QFileInfo(path).suffix().toLower();
    // EDLs do not say their rate: take the open sequence's.
    const Rational fps = state_->sequence() ? state_->sequence()->fps : Rational{30, 1};
    const std::string dir = QFileInfo(path).absolutePath().toStdString();
    ImportResult r;
    // A bin: its clips as media, its sequences as sequences (the first opened).
    size_t binMedia = 0;
    const auto importBin = [&](Project& p) {
        const AvidBinImport b = importAvidBin(p, path.toStdString(), prober);
        binMedia = b.media.size() + b.sequences.size();
        ImportResult out;
        out.ok = b.ok, out.error = b.error, out.clips = b.clips, out.offline = b.offline, out.warnings = b.warnings;
        out.sequence = b.sequences.empty() ? 0 : b.sequences.front();
        return out;
    };
    // An IMF package whose ADM sound has several programmes: the one to bring in.
    std::string programme;
    if (imf) {
        const std::vector<std::pair<std::string, std::string>> programmes = imfAdmProgrammes(path.toStdString());
        if (programmes.size() > 1) {
            QStringList names;
            for (const auto& [id, name] : programmes)
                names << (name.empty() ? QString::fromStdString(id) : tr("%1 (%2)").arg(QString::fromStdString(name), QString::fromStdString(id)));
            QInputDialog ask(this);
            ask.setObjectName(QStringLiteral("admProgrammeChoice"));
            ask.setWindowTitle(tr("Import Timeline"));
            ask.setLabelText(tr("The package's immersive sound has %n programme(s). Bring in:", "", int(programmes.size())));
            ask.setComboBoxItems(names);
            ask.setComboBoxEditable(false);
            if (ask.exec() != QDialog::Accepted) return;
            programme = programmes[size_t(std::max<qsizetype>(0, names.indexOf(ask.textValue())))].first;
        }
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    state_->edit(tr("Import Timeline"), [&](Project& p, Sequence&) {
        r = imf                               ? importImf(p, path.toStdString(), prober, programme)
            : ext == "aaf"                    ? importAaf(p, path.toStdString(), prober)
            : ext == "avb"                    ? importBin(p)
            : ext == "dawproject"             ? importDawProject(p, path.toStdString(), fps, prober)
            : ext == "edl"                    ? importEdl(p, text, fps, prober, dir)
            : ext == "xml" || ext == "fcpxml" ? importXmlTimeline(p, text, prober)
                                              : importOtio(p, text, prober);
        return r.ok;
    });
    QApplication::restoreOverrideCursor();
    if (!r.ok) {
        QMessageBox::warning(this, tr("Import Timeline"), QString::fromStdString(r.error));
        return;
    }
    if (r.sequence) state_->setActiveSequence(r.sequence);
    QStringList notes;
    if (!r.offline.empty()) notes << tr("%n file(s) not found; their clips are offline:", "", int(r.offline.size()));
    for (size_t i = 0; i < r.offline.size() && i < 10; ++i) notes << QStringLiteral("  ") + QString::fromStdString(r.offline[i]);
    for (const auto& w : r.warnings) notes << QString::fromStdString(w);
    if (!notes.isEmpty()) QMessageBox::information(this, tr("Import Timeline"), notes.join('\n'));
    if (ext == "avb")
        statusBar()->showMessage(tr("Imported %n bin item(s) from %1", "", int(binMedia)).arg(QFileInfo(path).fileName()), 5000);
    else
        statusBar()->showMessage(tr("Imported %n clip(s) from %1", "", r.clips).arg(QFileInfo(path).fileName()), 5000);
}

void MainWindow::addTitle() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    FrameTime at = s->playhead, len = FrameTime(std::llround(5 * s->fpsValue()));
    // Put titles on the first track above the target that is free at the playhead.
    int vt = std::min(state_->targetVideoTrack() + 1, int(s->videoTracks.size()) - 1);
    for (int i = vt; i < int(s->videoTracks.size()); ++i)
        if (edit::trackEmpty(s->videoTracks[size_t(i)], at, at + len)) {
            vt = i;
            break;
        }
    std::vector<Id> created;
    state_->apply(tr("New Title"), [&](Project& p, Sequence& sq) {
        Clip c = makeGeneratorClip(p, "title", len);
        c.start = at;
        auto r = edit::overwrite(p, sq, {TrackKind::Video, vt}, c);
        created = r.created;
        return r;
    });
    if (!created.empty()) {
        state_->setSelection(created, false);
        inspectorDock_->raise();
    }
}

Id MainWindow::addOGrafGraphic(const QString& chosen) {
    if (!state_->sequence()) return 0;
    const bool asked = chosen.isEmpty();
    const QString file = asked ? QFileDialog::getOpenFileName(this, tr("Add OGraf Graphic"), QString(), tr("OGraf graphics (*.ograf.json)")) : chosen;
    if (file.isEmpty()) return 0;
    OGrafGraphic g;
    std::string err;
    if (!readOGraf(file.toStdString(), g, &err)) {
        if (asked) QMessageBox::warning(this, tr("Add OGraf Graphic"), QString::fromStdString(err));
        else state_->message(QString::fromStdString(err), 6000);
        return 0;
    }
    if (asked && ografBrowser().empty())
        QMessageBox::information(this, tr("Add OGraf Graphic"),
                                 tr("OGraf graphics are drawn by a web browser: install Chrome, Chromium or Edge (or set "
                                    "MONTAGE_CHROMIUM to one) to see this one."));
    const Sequence* s = state_->sequence();  // (after the dialogs)
    if (!s) return 0;
    FrameTime at = s->playhead, len = FrameTime(std::llround(5 * s->fpsValue()));
    // Like a title: on the first track above the target that is free at the playhead.
    int vt = std::min(state_->targetVideoTrack() + 1, int(s->videoTracks.size()) - 1);
    for (int i = vt; i < int(s->videoTracks.size()); ++i)
        if (edit::trackEmpty(s->videoTracks[size_t(i)], at, at + len)) {
            vt = i;
            break;
        }
    std::vector<Id> created;
    state_->apply(tr("Add OGraf Graphic"), [&](Project& p, Sequence& sq) {
        Clip c = makeGeneratorClip(p, "ograf", len);
        c.start = at;
        c.generator.strings["manifest"] = QFileInfo(file).absoluteFilePath().toStdString();
        c.generator.strings["data"] = ografDefaultData(g);
        if (!g.name.empty()) c.name = g.name;
        auto r = edit::overwrite(p, sq, {TrackKind::Video, vt}, c);
        created = r.created;
        return r;
    });
    if (created.empty()) return 0;
    state_->setSelection(created, false);
    inspectorDock_->raise();
    return created[0];
}

void MainWindow::newSequence() {
    auto spec = SequenceSettingsDialog::askNew(this, tr("Sequence %1").arg(state_->project().sequences.size() + 1));
    if (!spec) return;
    Id id = state_->newSequence(spec->name, spec->width, spec->height, spec->fps);
    if (id)
        state_->edit(tr("Sequence Settings"), [spec = *spec](Project&, Sequence& s) {
            s.sampleRate = spec.sampleRate;
            s.colorSpace = spec.colorSpace;
            s.colorSpaceChosen = spec.colorSpaceChosen;
            s.hdrPeakNits = spec.hdrPeakNits;
            s.audioLayout = spec.audioLayout;
            s.downmixCentreDb = spec.downmixCentreDb, s.downmixSurroundDb = spec.downmixSurroundDb;
            s.preferredDownmix = spec.preferredDownmix;
            s.mixingLevel = spec.mixingLevel, s.roomType = spec.roomType;
            s.spherical = spec.spherical;
            s.vr180 = spec.vr180;
            s.stereo3d = spec.stereo3d;
            s.filmGauge = spec.filmGauge;
            s.workingSpace = spec.workingSpace;
            s.outputTransform = spec.outputTransform;
            s.shutterAngle = spec.shutterAngle;
            return true;
        });
}

void MainWindow::offerRecovery(const std::vector<RecoveryManager::Session>& crashed) {
    // (Not a newer Montage's: its session stays, and would have the plugins disabled at every start until it is recovered.)
    const bool pluginsUsed = std::any_of(crashed.begin(), crashed.end(), [](const auto& s) { return s.pluginsUsed && !s.newer; });
    // A newer Montage's stays when it has been recovered (as a copy without what this version does not know), and is offered
    // again: this version's own come first, or it would hide them.
    auto unsaved = std::find_if(crashed.begin(), crashed.end(), [](const auto& s) { return !s.recoveryFile.isEmpty() && !s.newer; });
    if (unsaved == crashed.end()) unsaved = std::find_if(crashed.begin(), crashed.end(), [](const auto& s) { return !s.recoveryFile.isEmpty(); });
    bool safeMode = false;
    if (unsaved != crashed.end()) {
        QMessageBox box(QMessageBox::Warning, tr("Recover Unsaved Work"),
                        (unsaved->newer ? tr("A newer version of Montage closed unexpectedly, with unsaved changes to “%1” from %2.")
                                        : tr("Montage closed unexpectedly. Unsaved changes to “%1” from %2 can be recovered."))
                            .arg(unsaved->projectName.isEmpty() ? tr("Untitled") : unsaved->projectName,
                                 QLocale().toString(unsaved->lastSave.toLocalTime(), QLocale::ShortFormat)),
                        QMessageBox::NoButton, this);
        if (unsaved->newer)
            box.setInformativeText(tr("The newer version recovers all of it. This version can only open a copy, without what it does not know; the "
                                      "unsaved work stays for the newer version. Discard deletes it, for the newer version too."));
        QPushButton* recover = box.addButton(unsaved->newer ? tr("Open a Copy") : tr("Recover"), QMessageBox::AcceptRole);
        QPushButton* discard = box.addButton(tr("Discard"), QMessageBox::DestructiveRole);
        if (unsaved->newer) box.addButton(tr("Not now"), QMessageBox::RejectRole);
        box.setDefaultButton(recover);
        auto* safe = new QCheckBox(tr("Start with audio plugins disabled (safe mode)"), &box);
        safe->setChecked(pluginsUsed);
        safe->setVisible(pluginsUsed);
        box.setCheckBox(safe);
        box.exec();
        safeMode = pluginsUsed && safe->isChecked();
        if (box.clickedButton() == recover) {
            QString err;
            if (recovery_->recover(*unsaved, &err)) {
                timeline_->zoomToFit();
                // (a newer Montage's: the editor's notice that it is read-only, and that Save As keeps a copy, stays)
                if (!state_->fromNewerMontage()) statusBar()->showMessage(tr("Recovered unsaved changes; save to keep them"), 8000);
            } else {
                QMessageBox::warning(this, tr("Recover Unsaved Work"), err);
            }
        } else if (box.clickedButton() == discard || !unsaved->newer) {
            recovery_->discard(*unsaved);
        }
    } else if (pluginsUsed) {
        safeMode = QMessageBox::question(this, tr("Safe Mode"),
                                         tr("Montage closed unexpectedly while audio plugins were in use. Start with "
                                            "audio plugins disabled for this session (safe mode)?")) == QMessageBox::Yes;
    }
    // Sessions without unsaved work have been reported; forget them.
    for (const auto& s : crashed)
        if (s.recoveryFile.isEmpty() && !s.newer) recovery_->discard(s);
    if (safeMode) {
        plugins::Registry::instance().setEnabled(false);
        effects_->reload();
        statusBar()->showMessage(tr("Safe mode: audio plugins are disabled until Montage is restarted"), 10000);
    } else if (!crash::safeStart().on) {
        scanPluginsInBackground();
    }
}

void MainWindow::offerCrashReports(const QStringList& reports) {
    if (reports.isEmpty()) return;
    crash::markOffered(reports);  // (offered once: they stay in their folder)
    const QString newest = reports.front();
    auto read = [newest] {
        QFile f(newest);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    };
    auto* box = new QDialog(this);
    box->setObjectName(QStringLiteral("crashReportOffer"));
    box->setWindowTitle(tr("Crash Report"));
    box->setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QVBoxLayout(box);
    auto* text = new QLabel(tr("Montage closed unexpectedly. A report of the crash was kept on this computer: Montage’s version, "
                               "this computer’s system, how it ended, the last commands and the plug-ins loaded. It holds no "
                               "project content, and nothing was sent anywhere."),
                            box);
    text->setWordWrap(true);
    layout->addWidget(text);
    auto* where = new QLabel(QDir::toNativeSeparators(newest), box);
    where->setTextInteractionFlags(Qt::TextSelectableByMouse);
    where->setWordWrap(true);
    layout->addWidget(where);
    auto* buttons = new QDialogButtonBox(box);
    QPushButton* show = buttons->addButton(tr("Show Report"), QDialogButtonBox::ActionRole);
    show->setObjectName(QStringLiteral("showCrashReport"));
    QPushButton* copy = buttons->addButton(tr("Copy Report"), QDialogButtonBox::ActionRole);
    copy->setObjectName(QStringLiteral("copyCrashReport"));
    buttons->addButton(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, box, &QDialog::reject);
    layout->addWidget(buttons);
    connect(copy, &QPushButton::clicked, box, [this, read] {
        QGuiApplication::clipboard()->setText(read());
        statusBar()->showMessage(tr("Crash report copied"), 4000);
    });
    connect(show, &QPushButton::clicked, box, [box, newest, read] {
        auto* view = new QDialog(box);
        view->setObjectName(QStringLiteral("crashReportText"));
        view->setWindowTitle(QFileInfo(newest).fileName());
        view->setAttribute(Qt::WA_DeleteOnClose);
        auto* v = new QVBoxLayout(view);
        auto* body = new QPlainTextEdit(read(), view);
        body->setReadOnly(true);
        body->setLineWrapMode(QPlainTextEdit::NoWrap);
        v->addWidget(body);
        auto* close = new QDialogButtonBox(QDialogButtonBox::Close, view);
        connect(close, &QDialogButtonBox::rejected, view, &QDialog::reject);
        v->addWidget(close);
        view->resize(760, 520);
        view->show();
    });
    box->show();
}

void MainWindow::openSnapshot() {
    if (!maybeSave()) return;
    const QString name = state_->filePath().isEmpty() ? QString::fromStdString(state_->project().name)
                                                       : QFileInfo(state_->filePath()).completeBaseName();
    QString dir = recovery_->snapshotDir(name.isEmpty() ? tr("Untitled") : name);
    if (!QFileInfo::exists(dir)) dir = recovery_->baseDir() + "/snapshots";
    const QString path = QFileDialog::getOpenFileName(this, tr("Open Auto-Save Snapshot"), dir, tr("Montage projects (*.montage)"));
    if (path.isEmpty()) return;
    QString err;
    // Opened as an untitled copy so saving never overwrites the snapshot.
    if (!state_->recover(path, QString(), &err)) {
        QMessageBox::warning(this, tr("Open Auto-Save Snapshot"), err);
        return;
    }
    timeline_->zoomToFit();
    statusBar()->showMessage(tr("Opened snapshot %1 as an untitled project").arg(QFileInfo(path).fileName()), 6000);
}

void MainWindow::scanPluginsInBackground() {
    // Like other hosts, look for new or changed plugins at every launch; unchanged
    // ones come from the cache, so this is quick after the first run.
    if (qEnvironmentVariableIsSet("MONTAGE_NO_PLUGIN_SCAN")) return;
    PluginManagerDialog::applySavedFolders();
    // OpenGL for OpenFX plug-ins is set up here, on the GUI thread, once there is one to use it (without it they render on
    // the CPU). They are looked for first, and this is done as soon as they are known: a project opened meanwhile draws
    // with them from then on, while the audio plug-ins can take many seconds the first time.
    const auto openGlIfFound = [this] {
        wantPluginGl_ = !ofx::Registry::instance().plugins().empty();
        startPluginGl();
    };
    auto* watcher = new QFutureWatcher<plugins::ScanReport>(this);
    connect(watcher, &QFutureWatcher<plugins::ScanReport>::progressValueChanged, this, [openGlIfFound](int known) {
        if (known > 0) openGlIfFound();
    });
    connect(watcher, &QFutureWatcher<plugins::ScanReport>::finished, this, [this, watcher, openGlIfFound] {
        watcher->deleteLater();
        scanningPlugins_ = false;
        openGlIfFound();  // (before the browser offers them)
        effects_->reload();
        const int blocked = int(watcher->result().newlyBlocked.size());
        if (blocked > 0)
            state_->message(tr("%n audio plugin(s) failed to load and were blocked (Tools › Audio Plugins)", "", blocked), 8000);
    });
    scanningPlugins_ = true;
    watcher->setFuture(QtConcurrent::run(longWork(), [](QPromise<plugins::ScanReport>& scan) {
        scan.setProgressRange(0, 1);
        ofx::Registry::instance().scan();
        scan.setProgressValue(1);  // (the OpenFX video plug-ins are known)
        scan.addResult(plugins::Registry::instance().scan());
    }));
}

void MainWindow::applyFromBrowser(const QString& typeQ, EffectCategory category) {
    const Sequence* s = state_->sequence();
    if (!s) return;
    if (typeQ.startsWith(QStringLiteral("preset:"))) {
        applyEffectPreset(typeQ.mid(7));
        return;
    }
    std::string type = typeQ.toStdString();
    const EffectInfo* info = findEffectInfo(type);
    if (!info && !plugins::isPluginType(type) && !ofx::isOfxType(type)) return;
    const QString name = QString::fromStdString(plugins::effectTypeName(type));
    if (category == EffectCategory::Generator) {
        FrameTime at = s->playhead, len = FrameTime(std::llround(5 * s->fpsValue()));
        int vt = state_->targetVideoTrack();
        std::vector<Id> created;
        state_->apply(tr("Add %1").arg(info ? language::engine(info->displayName) : name), [&](Project& p, Sequence& sq) {
            Clip c = makeGeneratorClip(p, type, len);
            c.start = at;
            auto r = edit::overwrite(p, sq, {TrackKind::Video, std::min(vt, int(sq.videoTracks.size()) - 1)}, c);
            created = r.created;
            return r;
        });
        if (!created.empty()) state_->setSelection(created, false);
        return;
    }
    if (category == EffectCategory::VideoTransition || category == EffectCategory::AudioTransition) {
        bool audio = category == EffectCategory::AudioTransition;
        const Clip* c = state_->primaryClip();
        if (!c) {
            state_->message(tr("Select a clip to add a transition to"));
            return;
        }
        Id clipId = c->id;
        FrameTime t = state_->playhead();
        edit::Edge edge = std::llabs(t - c->start) <= std::llabs(c->end() - t) ? edit::Edge::In : edit::Edge::Out;
        // For audio transitions use the linked audio clip if a video clip is primary.
        if (audio)
            for (Id id : state_->selectedClips())
                if (auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Audio) clipId = id;
        FrameTime dur = FrameTime(std::llround(s->fpsValue()));
        state_->apply(tr("Add Transition"), [=](Project& p, Sequence& sq) { return edit::addTransition(p, sq, clipId, edge, type, dur); });
        return;
    }
    bool video = category == EffectCategory::VideoFilter;
    std::vector<Id> targets;
    for (Id id : state_->selectedClips())
        if (auto loc = edit::locate(*s, id); loc && (loc->track.kind == TrackKind::Video) == video) targets.push_back(id);
    if (targets.empty()) {
        state_->message(video ? tr("Select a video clip to apply the effect to") : tr("Select an audio clip to apply the effect to"));
        return;
    }
    if (type == "lens_correction") {
        // Which lens first (it goes first on the clip, and on the other clips of its media when chosen).
        montage::correctLens(this, state_, targets.front());
        return;
    }
    QString error;
    state_->edit(tr("Add %1").arg(name), [targets, type, &error](Project& p, Sequence& sq) {
        bool added = false;
        for (Id id : targets)
            if (Clip* c = edit::clipById(sq, id)) {
                std::string err;
                if (auto e = plugins::makeEffectOfType(p, type, &err)) {
                    c->effects.push_back(*e);
                    added = true;
                } else {
                    error = QString::fromStdString(err);
                }
            }
        return added;
    });
    if (!error.isEmpty()) state_->message(tr("Could not load %1: %2").arg(name, error));
    inspectorDock_->raise();
}

// ---------------------------------------------------------------------------
// Help

void MainWindow::showShortcuts() {
    keymap::Dialog dlg(this);
    dlg.exec();
}

void MainWindow::about() {
    QMessageBox::about(this, tr("About Montage"),
                       tr("<h3>Montage %1</h3><p>A professional non-linear video editor written in C++ with Qt and FFmpeg.</p>"
                          "<p>Multi-track editing with ripple, roll, slip and slide tools; keyframed effects and colour correction; "
                          "titles, transitions, scopes, an audio mixer and export to H.264, HEVC, ProRes, DNxHR, VP9 and AV1.</p>"
                          "<p>Copyright © the Montage authors. Montage is free software under the GNU General Public License, "
                          "version 3 or later, and comes with no warranty. "
                          "<a href=\"https://github.com/simon-lowes/montage\">Source code</a>.</p>"
                          "<p>It uses Qt %2 (LGPL-3.0) and FFmpeg %3 (%4), and the libraries listed in Help › Licences….</p>"
                          "<p>Montage is an independent project, not affiliated with or endorsed by the makers of the "
                          "products and formats it works with. NDI® is a registered trademark of Vizrt NDI AB "
                          "(<a href=\"https://ndi.video\">ndi.video</a>). VST® is a registered trademark of Steinberg Media "
                          "Technologies GmbH.</p>")
                           .arg(QStringLiteral(MONTAGE_VERSION), QString::fromLatin1(qVersion()), ffmpegVersion().toHtmlEscaped(),
                                ffmpegLicence().toHtmlEscaped()) +
                           tr("<p>Beta. Build %1.</p>").arg(build::describe().toHtmlEscaped()));
}

void MainWindow::raisePanel(const QString& name) {
    for (QDockWidget* d : docks_)
        if (d->objectName() == name) {
            d->show();
            d->raise();
        }
}

void MainWindow::scheduleScreenshot(const QString& path, int delayMs) {
    QTimer::singleShot(delayMs, this, [this, path] {
        QApplication::processEvents();
        grab().save(path);
        QApplication::quit();
    });
}

}  // namespace montage
