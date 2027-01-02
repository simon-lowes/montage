#include "HeadlessGui.h"

#include <QAbstractEventDispatcherV2>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QList>
#include <QString>
#include <QStringList>
#include <QtCore/qplugin.h>
#include <QtGui/private/qfreetypefontdatabase_p.h>
#include <qpa/qplatformintegration.h>
#include <qpa/qplatformintegrationplugin.h>
#include <qpa/qplatformscreen.h>
#include <qpa/qwindowsysteminterface.h>

extern "C" {
extern const unsigned char kLiberationSansTtf[];
extern const unsigned int kLiberationSansTtfSize;
}

namespace {

class NoopEventDispatcher final : public QAbstractEventDispatcherV2 {
public:
    bool processEvents(QEventLoop::ProcessEventsFlags) override { return false; }
    void registerSocketNotifier(QSocketNotifier*) override {}
    void unregisterSocketNotifier(QSocketNotifier*) override {}
    bool unregisterTimers(QObject*) override { return false; }
    void registerTimer(Qt::TimerId, Duration, Qt::TimerType, QObject*) override {}
    bool unregisterTimer(Qt::TimerId) override { return false; }
    QList<TimerInfoV2> timersForObject(QObject*) const override { return {}; }
    Duration remainingTime(Qt::TimerId) const override { return Duration(-1); }
    void wakeUp() override {}
    void interrupt() override {}
};

class HeadlessScreen final : public QPlatformScreen {
public:
    QRect geometry() const override { return QRect(0, 0, 1920, 1080); }
    int depth() const override { return 32; }
    QImage::Format format() const override { return QImage::Format_RGBA8888_Premultiplied; }
    QDpi logicalDpi() const override { return QDpi(96.0, 96.0); }
};

class HeadlessFontDatabase final : public QFreeTypeFontDatabase {
public:
    void populateFontDatabase() override {
        const QByteArray fontBytes = QByteArray::fromRawData(
            reinterpret_cast<const char*>(kLiberationSansTtf),
            static_cast<qsizetype>(kLiberationSansTtfSize));
        const QByteArray fontPath = QByteArrayLiteral("/tmp/LiberationSans-Regular.ttf");
        const QString fontPathStr = QString::fromLatin1(fontPath);
        if (!QFile::exists(fontPathStr)) {
            QDir().mkpath(QStringLiteral("/tmp"));
            QFile out(fontPathStr);
            if (out.open(QIODevice::WriteOnly)) {
                out.write(fontBytes);
                out.close();
            }
        }
        const QStringList families = QFreeTypeFontDatabase::addTTFile(fontBytes, fontPath);
        primaryFamily_ = families.isEmpty() ? QStringLiteral("Liberation Sans") : families.first();
        registerAliasToFontFamily(primaryFamily_, QStringLiteral("Sans Serif"));
        registerAliasToFontFamily(primaryFamily_, QStringLiteral("sans-serif"));
        registerAliasToFontFamily(primaryFamily_, QStringLiteral("Arial"));
        registerAliasToFontFamily(primaryFamily_, QStringLiteral("Helvetica"));
    }

    QFont defaultFont() const override {
        return QFont(primaryFamily_);
    }

    QStringList fallbacksForFamily(const QString&, QFont::Style, QFont::StyleHint, QChar::Script) const override {
        return {primaryFamily_};
    }

    QString resolveFontFamilyAlias(const QString& family) const override {
        const QString lower = family.trimmed().toLower();
        if (lower.isEmpty() || lower == QLatin1String("sans serif") || lower == QLatin1String("sans-serif")
            || lower == QLatin1String("arial") || lower == QLatin1String("helvetica")) {
            return primaryFamily_;
        }
        return QFreeTypeFontDatabase::resolveFontFamilyAlias(family);
    }

private:
    QString primaryFamily_ = QStringLiteral("Liberation Sans");
};

class HeadlessPlatformIntegration final : public QPlatformIntegration {
public:
    HeadlessPlatformIntegration() : screen_(new HeadlessScreen()) {}

    void initialize() override {
        QWindowSystemInterface::handleScreenAdded(screen_);
    }

    bool hasCapability(Capability) const override { return false; }
    QPlatformWindow* createPlatformWindow(QWindow*) const override { return nullptr; }
    QPlatformBackingStore* createPlatformBackingStore(QWindow*) const override { return nullptr; }
    QAbstractEventDispatcher* createEventDispatcher() const override { return new NoopEventDispatcher(); }
    QPlatformFontDatabase* fontDatabase() const override { return &fontDb_; }

private:
    HeadlessScreen* screen_;
    mutable HeadlessFontDatabase fontDb_;
};

}  // namespace

class HeadlessPlatformPlugin final : public QPlatformIntegrationPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QPlatformIntegrationFactoryInterface_iid FILE "headless.json")
public:
    QPlatformIntegration* create(const QString& key, const QStringList&) override {
        if (key.compare(QLatin1String("headless"), Qt::CaseInsensitive) == 0) {
            return new HeadlessPlatformIntegration();
        }
        return nullptr;
    }
};

#include "HeadlessGui.moc"

namespace montage::web {

void ensureHeadlessGui() {
    if (QCoreApplication::instance()) return;
    static bool registered = false;
    if (!registered) {
        registered = true;
        // Register the static plugin right before constructing QGuiApplication so -platform headless resolves it.
        qRegisterStaticPluginFunction(qt_static_plugin_HeadlessPlatformPlugin());
    }
    static int s_argc = 3;
    static char s_arg0[] = "montage_web";
    static char s_arg1[] = "-platform";
    static char s_arg2[] = "headless";
    static char* s_argv[] = {s_arg0, s_arg1, s_arg2, nullptr};
    static QGuiApplication s_app(s_argc, s_argv);
    (void)s_app;
}

}  // namespace montage::web
