// Montage — the main window's ways to start: templates (core/ProjectTemplates.h), the start window (app/StartWindow.h),
// the sample project (render/SampleProject.h), and the bar where proposed edits wait (app/ProposalBar.h).
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QInputDialog>
#include <QMessageBox>
#include <QProgressDialog>
#include <QStatusBar>
#include <QTextDocument>
#include <QTimer>
#include <QtConcurrent>
#include <atomic>

#include "EditorState.h"
#include "LiveLink.h"
#include "MainWindow.h"
#include "PlaybackController.h"
#include "PreferencesDialog.h"
#include "ProposalBar.h"
#include "Settings.h"
#include "SimpleMode.h"
#include "StartWindow.h"
#include "TemplatesDialog.h"
#include "WorkThreads.h"
#include "core/ProjectTemplates.h"
#include "render/Exporter.h"
#include "render/SampleProject.h"

namespace montage {

ProposalBar* MainWindow::makeProposalBar(QWidget* parent) {
    proposals_ = new ProposalBar(state_, program_, [this] { syncProgram(); }, parent);
    liveLink_->addAppTool(ProposalBar::toolJson(), [this](const QJsonObject& args, QJsonObject& structured, bool& isError) {
        return proposals_->runTool(args, structured, isError);
    });
    return proposals_;
}

bool MainWindow::newProjectFromTemplate(const templates::Template& t) {
    if (t.newer) {
        state_->message(TemplatesDialog::shownDescription(t), 6000);
        return false;
    }
    if (!maybeSave()) return false;
    program_->pause();
    state_->newProject(templates::newProject(t));
    // The template's export preset is where the project's exports start from.
    if (!t.exportPreset.isEmpty() && findExportPreset(t.exportPreset.toStdString()))
        appSettings().setValue(QStringLiteral("export/preset"), t.exportPreset);
    statusBar()->showMessage(tr("A new project from the template “%1”").arg(TemplatesDialog::shownName(t)), 5000);
    return true;
}

Id MainWindow::newSequenceFromTemplate(const templates::Template& t) {
    if (t.newer) {
        state_->message(TemplatesDialog::shownDescription(t), 6000);
        return 0;
    }
    Id made = 0;
    state_->edit(tr("New Sequence from Template"), [&](Project& p, Sequence&) {
        made = templates::addSequence(p, t);
        return made != 0;
    });
    if (!made) {
        state_->message(state_->readOnly() ? tr("This project is read-only") : tr("The template has no sequence"));
        return 0;
    }
    state_->setActiveSequence(made);
    return made;
}

QString MainWindow::saveAsTemplate(bool sequenceOnly, const QString& name, const QString& description, QString* error) {
    const Sequence* s = state_->sequence();
    if (sequenceOnly && !s) {
        if (error) *error = tr("No sequence is open");
        return {};
    }
    templates::Template t = sequenceOnly ? templates::fromSequence(state_->project(), s->id, name, description)
                                         : templates::fromProject(state_->project(), name, description);
    t.exportPreset = appSettings().value(QStringLiteral("export/preset")).toString();
    QString path, why;
    if (!templates::save(t, templates::userFolder(), &path, &why)) {
        if (error) *error = why;
        return {};
    }
    return path;
}

void MainWindow::newProjectFromTemplateDialog() {
    if (const auto t = TemplatesDialog::choose(this, false)) newProjectFromTemplate(*t);
}

void MainWindow::newSequenceFromTemplateDialog() {
    if (const auto t = TemplatesDialog::choose(this, true)) newSequenceFromTemplate(*t);
}

void MainWindow::saveAsTemplateDialog(bool sequenceOnly) {
    const Sequence* s = state_->sequence();
    if (sequenceOnly && !s) return;
    const QString title = sequenceOnly ? tr("Save Sequence as Template") : tr("Save Project as Template");
    const QString suggested = sequenceOnly ? QString::fromStdString(s->name)
                                           : (state_->filePath().isEmpty() ? QString::fromStdString(state_->project().name)
                                                                           : QFileInfo(state_->filePath()).completeBaseName());
    bool ok = false;
    const QString name =
        QInputDialog::getText(this, title, tr("Name (media is left out; settings, tracks, bins and titles are kept):"), QLineEdit::Normal, suggested, &ok)
            .trimmed();
    if (!ok || name.isEmpty()) return;
    for (const templates::Template& t : templates::userTemplates())
        if (t.name.compare(name, Qt::CaseInsensitive) == 0 &&
            QMessageBox::question(this, title, Qt::convertFromPlainText(tr("A template called “%1” exists. Replace it?").arg(t.name))) != QMessageBox::Yes)
            return;
    QString why;
    if (saveAsTemplate(sequenceOnly, name, {}, &why).isEmpty()) QMessageBox::warning(this, title, why);
    else statusBar()->showMessage(tr("Saved the template “%1”").arg(name), 5000);
}

void MainWindow::showStartWindow() {
    if (auto* open = findChild<StartWindow*>(QString(), Qt::FindDirectChildrenOnly); open && open->isVisible()) {
        open->raise();
        open->activateWindow();
        return;
    }
    auto* w = new StartWindow(this);
    w->setAttribute(Qt::WA_DeleteOnClose);
    connect(w, &StartWindow::openRecent, this, [this](const QString& path) {
        if (maybeSave()) openProject(path);
    });
    connect(w, &StartWindow::newFromTemplate, this, [this](const templates::Template& t) { newProjectFromTemplate(t); });
    connect(w, &StartWindow::openSample, this, [this] { openSampleProject(); });
    connect(w, &StartWindow::openOther, this, [this] { openDialog(); });
    connect(w, &StartWindow::newEmpty, this, [this] { newProject(); });
    connect(w, &StartWindow::manageModels, this, [this] { PreferencesDialog::open(this)->showPage(QStringLiteral("Models")); });
    simple_->askIn(w);  // (the first time: Simple or Full)
    w->show();
    w->raise();
}

void MainWindow::showStartWindowAtStart() {
    if (StartWindow::showAtStart()) QTimer::singleShot(0, this, [this] { showStartWindow(); });
}

bool MainWindow::openSampleProject(const QString& folder) {
    if (!maybeSave()) return false;
    const QString where = folder.isEmpty() ? sampleProjectFolder() : folder;
    QString path = existingSampleProject(where);
    if (path.isEmpty()) {
        // Made here, the first time: its shots rendered from Montage's generators, its music synthesised.
        QProgressDialog progress(tr("Making the sample project from Montage's own generators and music…"), tr("Cancel"), 0, 1000, this);
        progress.setObjectName(QStringLiteral("sampleProgress"));
        progress.setWindowModality(Qt::WindowModal);
        progress.setMinimumDuration(500);
        std::atomic<bool> cancel{false};
        std::atomic<int> done{0};
        QString made, why;
        QFuture<bool> run = QtConcurrent::run(longWork(), [&] {
            return makeSampleProject(where, &made, [&](double f) { done = int(f * 1000); }, &cancel, &why);
        });
        // The window stays alive while it is made: its progress moves, and Cancel stops it.
        QFutureWatcher<bool> watcher;
        QEventLoop loop;
        QTimer tick;
        tick.setInterval(50);
        connect(&tick, &QTimer::timeout, &progress, [&] {
            progress.setValue(std::min(999, done.load()));
            if (progress.wasCanceled()) cancel = true;
        });
        connect(&watcher, &QFutureWatcherBase::finished, &loop, &QEventLoop::quit);
        watcher.setFuture(run);
        tick.start();
        if (!run.isFinished()) loop.exec();
        tick.stop();
        // (the wait ended before the making did: Montage is quitting, which ends every loop; it is stopped, not waited
        // out)
        if (progress.wasCanceled() || !run.isFinished()) cancel = true;
        progress.reset();
        if (!run.result()) {
            if (!cancel) QMessageBox::warning(this, tr("Sample Project"), why);
            return false;
        }
        path = made;
    }
    return openProject(path);
}

}  // namespace montage
