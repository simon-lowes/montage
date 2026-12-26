// Montage tests — every dialog the application can open fits a small laptop's screen, with its buttons in sight and
// nothing cut off, in the languages whose words run longest: all of them opened one after another (OpenEveryDialog.h)
// with room for 1240 x 620, which is what a 1280 x 680 screen leaves inside a window's frame. A process of its own, so
// the hundreds of windows it opens share nothing with test_app's.
#include <QApplication>
#include <QFontDatabase>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>
#include <clocale>
#include <memory>

#include "Language.h"
#include "OpenEveryDialog.h"
#include "Theme.h"

using namespace montage;

class TestDialogs : public QObject {
    Q_OBJECT

    QTemporaryDir dir_;
    QString project_;
    testing::DialogPlan plan_;

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        // Settings, libraries, jobs and recovered work of its own, as test_app has them.
        QSettings::setDefaultFormat(QSettings::IniFormat);
        for (auto format : {QSettings::NativeFormat, QSettings::IniFormat}) QSettings::setPath(format, QSettings::UserScope, dir_.filePath(QStringLiteral("settings")));
        for (const auto& [name, file] : {std::pair{"MONTAGE_DCP_CERTIFICATES", "dcp-certificates"}, {"MONTAGE_DCP_DKDMS", "dkdm"}, {"MONTAGE_DCP_FACILITIES", "dcp-facilities.json"},
                                         {"MONTAGE_SOUND_LIBRARY", "sound-library.sqlite"}, {"MONTAGE_JOBS_DIR", "jobs"}, {"MONTAGE_BEATS_CACHE", "beats"}, {"MONTAGE_RECOVERY_DIR", "recovery"}})
            qputenv(name, dir_.filePath(QLatin1String(file)).toUtf8());
        qputenv("MONTAGE_LENS_DB", MONTAGE_TEST_DATA_DIR "/lensfun");
        reloadLensDatabase();
        theme::loadSettings();
        theme::apply(*qApp);
        QVERIFY(testing::saveProjectForDialogs(MONTAGE_TEST_DATA_DIR, dir_.path(), &project_));
    }
    void cleanupTestCase() { language::uninstall(); }

    // The list the next test works from is the source itself: a dialog written without a name is found here, and one
    // written later is looked for below by the name it has.
    void everyDialogHasAName() {
        const auto all = testing::dialogsInSource(QStringLiteral(MONTAGE_SOURCE_DIR "/src/app"));
        QVERIFY2(all.size() > 100, qPrintable(QString::number(all.size())));
        QStringList unnamed;
        for (const auto& [name, at] : all)
            if (name.startsWith(QLatin1Char('('))) unnamed << at;
        QVERIFY2(unnamed.isEmpty(), qPrintable(QStringLiteral("Dialogs without an object name (which the next test opens them by): ") + unnamed.join(QStringLiteral(", "))));
    }

    void everyDialogFitsALaptop_data() {
        QTest::addColumn<QString>("lang");
        for (const char* lang : {"en", "de", "ru", "fr", "pseudo"}) QTest::newRow(lang) << QString::fromLatin1(lang);
    }
    void everyDialogFitsALaptop() {
        QFETCH(QString, lang);
        language::uninstall();
        if (lang != QLatin1String("en")) QCOMPARE(language::install(lang), lang);
        auto w = std::make_unique<MainWindow>();
        w->resize(1280, 680);
        w->show();
        QStringList problems;
        {
            testing::DialogWatch watch(QSize(1240, 620));
            testing::openEveryDialog(*w, watch, project_, dir_.path(), plan_);
            for (const auto& [name, seen] : watch.seen)
                for (const QString& p : seen.problems)
                    if (const QString line = QStringLiteral("%1 (%2): %3").arg(name, seen.openedBy, p); !problems.contains(line)) problems << line;
            // Everything there is was opened: a dialog added later is either reached by a command, a menu entry or a
            // button ending in "…", or needs a line of its own in OpenEveryDialog.h.
            for (const auto& [name, at] : testing::dialogsInSource(QStringLiteral(MONTAGE_SOURCE_DIR "/src/app")))
                if (!watch.seen.count(name)) problems << QStringLiteral("%1 (%2) was not opened: nothing ending in “…” opens it, so say how in tests/OpenEveryDialog.h").arg(name, at);
        }
        QVERIFY2(problems.isEmpty(), qPrintable(QStringLiteral("%1:\n").arg(lang) + problems.join(QLatin1Char('\n'))));
    }
};

int main(int argc, char** argv) {
    qputenv("MONTAGE_INFERENCE", "cpu");
    QApplication app(argc, argv);
    std::setlocale(LC_NUMERIC, "C");  // (numbers in filter strings and files)
    QApplication::setApplicationName(QStringLiteral("Montage"));
    QApplication::setOrganizationName(QStringLiteral("Montage"));
    TestDialogs tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "test_dialogs.moc"
