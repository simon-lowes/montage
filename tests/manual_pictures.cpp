// Montage tests — the manual's pictures (docs/manual/pictures), made and checked. The application is opened offscreen
// with a film made for it (ManualFootage.h: painted, so nobody holds a right in it), each scene of the manual is set up
// and its window is kept as a picture, at half as many pixels again as on an ordinary display (sharp on dense ones) and
// in the dark theme, the one Montage opens in.
//
//   manual_pictures --write [folder]     makes them all (the source tree's docs/manual/pictures unless a folder is named)
//   manual_pictures --check              sets every scene up again and says which pictures no longer show the
//                                        application as it is
//   --only <name>                        one of them; --keep <folder>  the film's footage kept there and used again
//
// The check compares what the pictures show, not their pixels: pictures.json beside them lists each scene's controls by
// name and wording, and a picture is out of date when more than an eighth of them have come, gone or changed (so another
// font, or one button more, is not). It also reads the manual's pages: each picture on one, with words that say what it
// shows, and all of them small enough to build in. ctest runs it as manual_pictures.
#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGroupBox>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSettings>
#include <QScrollBar>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTimer>
#include <QTreeView>
#include <clocale>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <set>

#include "CompositeNodePanel.h"
#include "EditorState.h"
#include "ExportDialog.h"
#include "HelpManual.h"
#include "IdeasPanel.h"
#include "Language.h"
#include "MainWindow.h"
#include "ManualFootage.h"
#include "MediaBinWidget.h"
#include "Settings.h"
#include "SimpleMode.h"
#include "Theme.h"
#include "core/CompositeGraph.h"
#include "core/ProjectIO.h"

using namespace montage;

namespace {

void wait(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

// What a scene shows: its controls' names and wordings, each once (never what the project put there).
QStringList shownBy(const QWidget* scene) {
    std::set<QString> said;
    for (const QWidget* w : scene->findChildren<const QWidget*>()) {
        if (!w->isVisibleTo(scene)) continue;
        const QString name = w->objectName(), type = QString::fromLatin1(w->metaObject()->className()).section(QStringLiteral("::"), -1);
        // (a name with a number in it is one of many, or one item's)
        if (!name.isEmpty() && !name.startsWith(QLatin1String("qt_")) && std::none_of(name.begin(), name.end(), [](QChar c) { return c.isDigit(); }))
            said.insert(type + QLatin1Char(' ') + name);
        if (const auto* b = qobject_cast<const QAbstractButton*>(w); b && b->text().size() > 2) said.insert(QStringLiteral("button “%1”").arg(QString(b->text()).remove(QLatin1Char('&')).section(QLatin1Char(':'), 0, 0)));
        if (const auto* g = qobject_cast<const QGroupBox*>(w); g && !g->title().isEmpty()) said.insert(QStringLiteral("group “%1”").arg(g->title()));
        if (const auto* d = qobject_cast<const QDockWidget*>(w)) said.insert(QStringLiteral("panel “%1”").arg(d->windowTitle()));
        if (const auto* l = qobject_cast<const QLabel*>(w); l && l->text().endsWith(QLatin1Char(':')) && l->text().size() < 40) said.insert(QStringLiteral("label “%1”").arg(l->text()));
    }
    QStringList out;
    for (const QString& s : said) out << s;
    return out;
}

struct Scene {
    QString name;
    std::function<QWidget*(MainWindow&)> set;  // the window to keep, set up
};

std::unique_ptr<QWidget> gDialog;  // a scene's own dialog, while it is shown

const Clip* shot(const EditorState* st, int n) {
    const Sequence* s = st->sequence();
    return s && n < int(s->videoTracks[0].clips.size()) ? &s->videoTracks[0].clips[size_t(n)] : nullptr;
}

// The bin's shots listed, and one of them open in the Source panel.
void openAShot(MainWindow& w) {
    if (auto* tree = w.findChild<QTreeView*>(QStringLiteral("binTree"))) {
        const QModelIndexList found = tree->model()->match(tree->model()->index(0, 0), Qt::DisplayRole, QStringLiteral("Shots"), 1, Qt::MatchExactly | Qt::MatchRecursive);
        if (!found.isEmpty()) tree->setCurrentIndex(found.front());
    }
    if (auto* bin = w.findChild<MediaBinWidget*>())
        for (const MediaItem& m : w.state()->project().media)
            if (m.name == "Viaduct") emit bin->openInSource(m.id);
}

// A graph on the picked clip: its own grade, a glow, and words merged over it.
void composite(MainWindow& w) {
    auto* panel = w.findChild<CompositeNodePanel*>();
    if (!panel || !panel->addNode(QStringLiteral("grade")) || !panel->addNode(QStringLiteral("transform")) || !panel->addInput(QStringLiteral("generator"), 0, -1, QStringLiteral("title"))) return;
    const Id clip = w.state()->primaryClip()->id;
    w.state()->apply(QStringLiteral("Words"), [clip](Project& p, Sequence& s) {
        const CompositeGraph& g = edit::clipById(s, clip)->composite;
        for (const CompositeNode& n : g.nodes) {
            if (n.source != "generator") continue;
            CompositeNode words = n;
            words.generator.strings["text"] = "Lighthouse";
            words.generator.strings["font"] = "Oswald";
            words.generator.params["size"] = 130;
            return edit::setCompositeNode(p, s, clip, words);
        }
        return edit::Result{};
    });
}

// The film as Simple mode has it: its shots in a row as they come, its title, its music and the steps in the wood.
void plainCut(MainWindow& w) {
    w.state()->edit(QStringLiteral("Plain cut"), [](Project&, Sequence& s) {
        s.videoTracks[1].clips = std::exchange(s.videoTracks[2].clips, {});
        for (Clip& c : s.videoTracks[0].clips) c.effects.clear();
        s.audioTracks[1].clips = std::exchange(s.audioTracks[3].clips, {});
        for (Track& t : s.audioTracks) t.effects.clear();
        return true;
    });
}

std::vector<Scene> scenes() {
    auto work = [](MainWindow& w, const char* workspace, int clip, FrameTime at) {
        w.applyWorkspace(QLatin1String(workspace));
        wait(300);
        w.resize(1360, 800);
        w.state()->setPlayhead(at);
        if (const Clip* c = shot(w.state(), clip)) w.state()->setSelection({c->id});
        w.timeline()->zoomToFit();
    };
    return {
        {QStringLiteral("window"), [=](MainWindow& w) { work(w, "Editing", 1, 172); openAShot(w); return static_cast<QWidget*>(&w); }},
        {QStringLiteral("trimming"), [=](MainWindow& w) {
             work(w, "Editing", 2, 338);
             openAShot(w);
             w.state()->setSelection({});
             w.selectNearestEdit();
             return static_cast<QWidget*>(&w);
         }},
        {QStringLiteral("effects"), [=](MainWindow& w) { work(w, "Effects", 1, 170); composite(w); return static_cast<QWidget*>(&w); }},
        {QStringLiteral("colour"), [=](MainWindow& w) { work(w, "Colour", 1, 180); return static_cast<QWidget*>(&w); }},
        {QStringLiteral("sound"), [=](MainWindow& w) { work(w, "Audio", 3, 420);
             w.timeline()->verticalScrollBar()->setValue(w.timeline()->verticalScrollBar()->maximum());
             return static_cast<QWidget*>(&w);
         }},
        {QStringLiteral("captions"), [=](MainWindow& w) { work(w, "Captions", 2, 250);
             w.timeline()->verticalScrollBar()->setValue(0);  // (the captions' own lane is the topmost)
             return static_cast<QWidget*>(&w);
         }},
        {QStringLiteral("export"), [=](MainWindow& w) {
             work(w, "Editing", 2, 290);
             auto d = std::make_unique<ExportDialog>(w.state(), &w);
             d->setQueue(w.renderQueue());
             if (auto* path = d->findChild<QLineEdit*>(QStringLiteral("exportPath"))) path->setText(QStringLiteral("/Films/The Coast Road.mp4"));
             d->show();
             gDialog = std::move(d);
             return gDialog.get();
         }},
        {QStringLiteral("simple"), [=](MainWindow& w) {
             w.simpleMode()->analyseMedia = false;  // (the ideas come from what the film says of its shots)
             plainCut(w);
             w.simpleMode()->setSimple(true);
             w.resize(1360, 800);
             w.state()->setPlayhead(290);
             QElapsedTimer t;
             t.start();
             const IdeasPanel* ideas = w.simpleMode()->view()->ideas();
             while ((ideas->cardCount() == 0 || ideas->waiting()) && t.elapsed() < 60000) wait(100);
             return static_cast<QWidget*>(&w);
         }},
    };
}

// The pages with their pictures: every picture kept is on a page and every one on a page is kept, each has words that say
// what it shows, together they are small enough to build in, and the manual's window shows each as wide as its page
// with its words beneath. What is wrong, a line each.
QStringList wrongWithThePages(const QString& folder) {
    QStringList wrong;
    std::map<QString, QString> words;  // by file: what it shows
    HelpManual manual;
    manual.resize(1000, 700);
    manual.show();
    for (const ManualPage& page : manualPages()) {
        static const QRegularExpression picture(QStringLiteral(R"(!\[([^\]]*)\]\(pictures/([^)]+)\))"));
        QStringList here;
        for (auto it = picture.globalMatch(page.markdown); it.hasNext();) {
            const auto m = it.next();
            words[m.captured(2)] = m.captured(1), here << m.captured(2);
            if (m.captured(1).size() < 60) wrong << QStringLiteral("%1 says too little about %2").arg(page.name, m.captured(2));
        }
        if (here.isEmpty()) continue;
        manual.showPage(page.name);
        const QString shown = manual.view()->toPlainText();
        for (const QString& file : here)
            if (!shown.contains(words[file])) wrong << QStringLiteral("%1: what %2 shows does not stand under it").arg(page.name, file);
        for (const int width : {1000, 700}) {
            manual.resize(width, 700);
            wait(20);
            const QTextDocument* doc = manual.view()->document();
            int fitted = 0;
            for (QTextBlock b = doc->begin(); b.isValid(); b = b.next())
                for (auto it = b.begin(); !it.atEnd(); ++it)
                    if (const QTextCharFormat f = it.fragment().charFormat(); f.isImageFormat()) {
                        const double wide = f.toImageFormat().width(), room = manual.view()->viewport()->width() - 2 * doc->documentMargin();
                        fitted += wide > room - 2 && wide <= room + 1 && !doc->resource(QTextDocument::ImageResource, QUrl(f.toImageFormat().name())).isNull();
                    }
            if (fitted != here.size()) wrong << QStringLiteral("%1: %2 of %3 pictures fill the page at %4 pixels").arg(page.name).arg(fitted).arg(here.size()).arg(width);
        }
    }
    qint64 bytes = 0;
    for (const QFileInfo& f : QDir(folder).entryInfoList({QStringLiteral("*.jpg")}, QDir::Files)) {
        bytes += f.size();
        if (!words.count(f.fileName())) wrong << QStringLiteral("%1 is on no page").arg(f.fileName());
        words.erase(f.fileName());
    }
    for (const auto& [file, what] : words) wrong << QStringLiteral("%1 is on a page and not in %2").arg(file, folder);
    if (bytes > 6'000'000) wrong << QStringLiteral("the pictures come to %1 MB, more than the 6 they may").arg(double(bytes) / 1e6, 0, 'f', 1);
    return wrong;
}

}  // namespace

int main(int argc, char** argv) {
    bool write = false, check = false;
    QString folder = QStringLiteral(MONTAGE_SOURCE_DIR "/docs/manual/pictures"), only, keep;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        const bool more = i + 1 < argc && argv[i + 1][0] != '-';
        if (a == QLatin1String("--write")) {
            write = true;
            if (more) folder = QString::fromLocal8Bit(argv[++i]);
        } else if (a == QLatin1String("--check")) check = true;
        else if (a == QLatin1String("--only") && more) only = QString::fromLocal8Bit(argv[++i]);
        else if (a == QLatin1String("--keep") && more) keep = QString::fromLocal8Bit(argv[++i]);
    }
    if (write == check) {
        std::fprintf(stderr, "manual_pictures --write [folder] | --check, with --only <name> and --keep <folder>\n");
        return 2;
    }
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    // Settings, caches and jobs of its own: nothing of this computer's is shown or changed.
    QTemporaryDir own;
    if (!own.isValid()) return 1;
    for (const char* name : {"MONTAGE_JOBS_DIR", "MONTAGE_BEATS_CACHE", "MONTAGE_RECOVERY_DIR", "MONTAGE_SOUND_LIBRARY"})
        qputenv(name, own.filePath(QString::fromLatin1(name).toLower()).toUtf8());
    qputenv("MONTAGE_NO_PLUGIN_SCAN", "1");
    qputenv("MONTAGE_NO_RECOVERY_PROMPT", "1");
    qputenv("MONTAGE_INFERENCE", "cpu");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    for (auto format : {QSettings::NativeFormat, QSettings::IniFormat}) QSettings::setPath(format, QSettings::UserScope, own.filePath(QStringLiteral("settings")));
    // A screen of 1920 x 1080 to open on (Qt's own offscreen one is 800 x 800), half as dense again for the pictures.
    folder = QFileInfo(folder).absoluteFilePath();
    if (!keep.isEmpty()) keep = QFileInfo(keep).absoluteFilePath();
    if (qgetenv("QT_QPA_PLATFORM") == "offscreen") {
        QDir::setCurrent(own.path());  // (the platform's options are parted by colons, which a Windows path has)
        QFile screen(QStringLiteral("screen.json"));
        const int k = write ? 3 : 2;
        if (screen.open(QIODevice::WriteOnly))
            screen.write(QJsonDocument(QJsonObject{{QStringLiteral("screens"), QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("screen")}, {QStringLiteral("x"), 0}, {QStringLiteral("y"), 0},
                                                                                                      {QStringLiteral("width"), 960 * k}, {QStringLiteral("height"), 540 * k}, {QStringLiteral("logicalDpi"), 96},
                                                                                                      {QStringLiteral("logicalBaseDpi"), 96}, {QStringLiteral("dpr"), 1}}}}})
                             .toJson());
        screen.close();
        qputenv("QT_QPA_PLATFORM", "offscreen:configfile=screen.json");
    }
    if (write) qputenv("QT_SCALE_FACTOR", "1.5");
    QApplication app(argc, argv);
    std::setlocale(LC_NUMERIC, "C");
    QApplication::setApplicationName(QStringLiteral("Montage"));
    QApplication::setOrganizationName(QStringLiteral("Montage"));
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedKingdom));
    QFontDatabase::addApplicationFont(QStringLiteral(MONTAGE_SOURCE_DIR "/tests/data/fonts/Oswald-wght.ttf"));
    theme::loadSettings();
    theme::apply(app);

    QElapsedTimer took;
    took.start();
    const QString at = keep.isEmpty() ? own.filePath(QStringLiteral("film")) : keep, project = QDir(at).filePath(QStringLiteral("The Coast Road.montage"));
    if (!QFileInfo::exists(project)) {
        Project p;
        std::string error;
        if (!testing::makeManualProject(at, p, &error, [](const QString& s) { std::fprintf(stderr, "making %s\n", qPrintable(s)); }) || !saveProject(p, project.toStdString(), &error)) {
            std::fprintf(stderr, "the film could not be made: %s\n", error.c_str());
            return 1;
        }
    }

    const QString listPath = QDir(QStringLiteral(MONTAGE_SOURCE_DIR "/docs/manual/pictures")).filePath(QStringLiteral("pictures.json"));
    QJsonObject list;
    if (QFile f((write ? QDir(folder).filePath(QStringLiteral("pictures.json")) : listPath)); f.open(QIODevice::ReadOnly)) list = QJsonDocument::fromJson(f.readAll()).object();
    if (write) QDir().mkpath(folder);
    int stale = 0, wrong = 0;
    for (const Scene& scene : scenes()) {
        if (!only.isEmpty() && scene.name != only) continue;
        MainWindow w;  // (each from the start: no scene shows what another left)
        w.show();
        if (!w.openProject(project)) return 1;
        QWidget* shown = scene.set(w);
        wait(write ? 4000 : 600);  // (pictures, waveforms and the monitor's frame arrive on their own)
        const QStringList now = shownBy(shown);
        const QString file = scene.name + QStringLiteral(".jpg");
        if (write) {
            const QImage img = shown->grab().toImage().convertToFormat(QImage::Format_RGB32);
            QImageWriter out(QDir(folder).filePath(file), "jpg");
            out.setQuality(84);
            out.setOptimizedWrite(true);
            out.setProgressiveScanWrite(true);
            if (!out.write(img)) {
                std::fprintf(stderr, "%s: %s\n", qPrintable(file), qPrintable(out.errorString()));
                return 1;
            }
            list[file] = QJsonObject{{QStringLiteral("width"), img.width()}, {QStringLiteral("height"), img.height()}, {QStringLiteral("shows"), QJsonArray::fromStringList(now)}};
            std::printf("%s  %d x %d, %lld KB, %d controls\n", qPrintable(file), img.width(), img.height(), (long long)(QFileInfo(QDir(folder).filePath(file)).size() / 1000), int(now.size()));
        } else {
            const QJsonObject was = list.value(file).toObject();
            const QSize size = QImageReader(QStringLiteral(MONTAGE_SOURCE_DIR "/docs/manual/pictures/") + file).size();
            std::set<QString> before, after(now.begin(), now.end());
            for (const QJsonValue& v : was.value(QStringLiteral("shows")).toArray()) before.insert(v.toString());
            QStringList gone, come;
            for (const QString& s : before)
                if (!after.count(s)) gone << s;
            for (const QString& s : after)
                if (!before.count(s)) come << s;
            const double changed = double(gone.size() + come.size()) / std::max<double>(1, double(before.size() + size_t(come.size())));
            const bool missing = !size.isValid() || size != QSize(was.value(QStringLiteral("width")).toInt(), was.value(QStringLiteral("height")).toInt());
            const bool old = missing || before.empty() || changed > 0.125;
            stale += old;
            std::printf("%s  %s: %.1f %% of what it shows has changed%s\n", qPrintable(file), old ? "OUT OF DATE" : "as it is", changed * 100, missing ? ", and the picture is not the one listed" : "");
            if (old || qEnvironmentVariableIsSet("MONTAGE_TEST_VERBOSE")) std::printf("  gone: %s\n  new: %s\n", qPrintable(gone.join(QStringLiteral(", "))), qPrintable(come.join(QStringLiteral(", "))));
        }
        std::fflush(stdout);
        gDialog.reset();
        if (w.simpleMode()->isSimple()) w.simpleMode()->setSimple(false);
        w.state()->newProject();  // (nothing to ask about when it closes)
        wait(50);
    }
    if (write) {
        QFile f(QDir(folder).filePath(QStringLiteral("pictures.json")));
        if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(list).toJson()) < 0) return 1;
    }
    if (check && only.isEmpty())
        for (const QString& line : wrongWithThePages(QStringLiteral(MONTAGE_SOURCE_DIR "/docs/manual/pictures"))) std::printf("%s\n", qPrintable(line)), ++wrong;
    if (stale) std::printf("%d of the manual's pictures no longer show Montage as it is: build manual_pictures and run it with --write, then look at them.\n", stale);
    std::printf("(%lld s)\n", (long long)(took.elapsed() / 1000));
    return stale || wrong ? 1 : 0;
}
