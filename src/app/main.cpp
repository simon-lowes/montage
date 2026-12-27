// Montage — application entry point.
#include <QApplication>
#include <clocale>
#include <QCommandLineParser>
#include <QFileInfo>
#include <QIcon>
#include <optional>

#include "AfterPaint.h"
#include "EditorState.h"
#include "core/CrashReport.h"
#include "core/StartupTimes.h"
#include "core/ThreadStacks.h"
#include "core/WideRegisters.h"
#include "Language.h"
#include "MainWindow.h"
#include "Theme.h"

namespace {

// (Drawing the window can leave the wide registers as a thread started afterwards would take them over.)
class Application : public QApplication {
public:
    using QApplication::QApplication;
    bool notify(QObject* receiver, QEvent* event) override {
        montage::clearWideRegisters();
        return QApplication::notify(receiver, event);
    }
};

}  // namespace

int main(int argc, char** argv) {
    montage::startup::begin(argc, argv);
    montage::threadstacks::install();  // (before any thread is started: a crash's own stack on every one)
    std::optional<montage::startup::Part> part(std::in_place, "Qt");
    Application app(argc, argv);
    part.emplace("Appearance and language");
    // QApplication takes the C library's locale from the environment; numbers in files must not follow it (a German
    // system's printf writes 1,5 and its atof reads "0.5" as 0).
    std::setlocale(LC_NUMERIC, "C");
    QApplication::setApplicationName("Montage");
    QApplication::setOrganizationName("Montage");
    QApplication::setApplicationVersion(MONTAGE_VERSION);
    // (on Linux, the desktop entry a Wayland compositor matches the window with, for its icon and name)
    QApplication::setDesktopFileName(QStringLiteral("com.simonlowes.montage"));
    // (its size said: the picture is then only read where the system asks for it, some milliseconds of every start)
    QIcon icon;
    icon.addFile(QStringLiteral(":/montage.png"), QSize(1024, 1024));
    QApplication::setWindowIcon(icon);
    montage::theme::loadSettings();  // (high contrast, text size)
    montage::theme::apply(app);
    montage::language::install(montage::language::chosen());  // (Window › Language; right to left for Arabic and Hebrew)

    part.reset();

    QCommandLineParser parser;
    parser.setApplicationDescription("Montage — professional non-linear video editor");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument("project", "Project (.montage) or media files to open");
    QCommandLineOption screenshot("screenshot", "Save a screenshot of the window to <png> and quit (testing aid).", "png");
    QCommandLineOption frame("frame", "Move the playhead to <frame> after opening.", "frame");
    QCommandLineOption select("select-at", "Select the clip under the playhead on track V<n>.", "n");
    QCommandLineOption tool("source", "Open media item <index> (1-based) in the source monitor.", "index");
    QCommandLineOption panel("panel", "Bring the named panel(s) to the front (comma separated).", "names");
    QCommandLineOption workspace("workspace", "Open in workspace <name> (Editing, Colour, Audio, Effects, Captions, Logging or a saved one).", "name");
    QCommandLineOption safeMode("safe-mode", "Start without plug-ins, GPU rendering, the saved layout and control surfaces (as Shift held at start does).");
    QCommandLineOption times("startup-times", "Print how long the start took, by part, once the window answers.");
    parser.addOptions({screenshot, frame, select, tool, panel, workspace, safeMode, times});
    parser.process(app);

    // A crash from here on writes a report beside the recovery sessions (kept on this computer, sent nowhere); safe
    // mode is asked for, Shift is held, or the last two starts crashed.
    montage::crash::beginSession(parser.isSet(safeMode));

    part.emplace("Window");
    montage::MainWindow w;
    part.emplace("Showing the window");
    // (The window answers once it has been drawn, and everything asked for as it was shown has been done.)
    new montage::AfterPaint(&w, [] {
        montage::startup::answered();
        if (montage::startup::quitWhenPrinted()) qApp->quit();
    });
    w.show();
    part.reset();
    if (parser.isSet(workspace) && !w.applyWorkspace(parser.value(workspace)))
        qWarning("No workspace called %s", qPrintable(parser.value(workspace)));
    QStringList media;
    for (const QString& arg : parser.positionalArguments()) {
        if (arg.endsWith(".montage")) w.openProject(QFileInfo(arg).absoluteFilePath());
        else media << QFileInfo(arg).absoluteFilePath();
    }
    if (!media.isEmpty()) w.state()->importFiles(media);
    if (parser.isSet(frame)) w.state()->setPlayhead(parser.value(frame).toLongLong());
    if (parser.isSet(select)) {
        const montage::Sequence* s = w.state()->sequence();
        int track = parser.value(select).toInt() - 1;
        if (s) {
            if (const montage::Clip* c = montage::edit::clipAt(*s, {montage::TrackKind::Video, track}, s->playhead))
                w.state()->setSelection({c->id});
        }
    }
    if (parser.isSet(tool)) {
        int idx = parser.value(tool).toInt() - 1;
        const auto& m = w.state()->project().media;
        if (idx >= 0 && idx < int(m.size())) w.state()->setSourceMedia(m[size_t(idx)].id);
    }
    if (parser.isSet(panel))
        for (const QString& n : parser.value(panel).split(',')) w.raisePanel(n.trimmed());
    if (parser.isSet(screenshot)) w.scheduleScreenshot(parser.value(screenshot), 3500);
    // The start window, the first time (or every time, when asked), unless a project or media was named to open.
    else if (parser.positionalArguments().isEmpty()) w.showStartWindowAtStart();
    const int code = app.exec();
    montage::crash::endedCleanly();  // (closed normally: the next start counts crashes in a row from none)
    return code;
}
