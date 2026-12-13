#include <QApplication>
#include <QIcon>
#include <QShortcut>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QFontDatabase>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QImage>
#include <QString>
#include <QFile>
#include <QDebug>
#include <cstdlib>

#include "gui/mainwindow/MainWindow.h"
#include "ui_qml/QmlUiBridge.h"
#include "ui_qml/MapView.h"
#include <QtQml>
#include "i18n/UiText.h"

static void slimeQmlMessageHandler(QtMsgType type, const QMessageLogContext&, const QString& msg)
{
    Q_UNUSED(type)
    const QString path = qEnvironmentVariable("SLIME_QML_LOG");
    if (path.isEmpty()) return;
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        f.write(msg.toUtf8());
        f.write("\n");
    }
}

namespace {
void loadBundledFonts()
{
    const QString dir = QCoreApplication::applicationDirPath() + QStringLiteral("/assets/fonts");
    const QStringList files = { QStringLiteral("NotoSansSC-Medium.otf") };
    for (const QString& name : files) {
        const QString path = dir + QLatin1Char('/') + name;
        if (QFileInfo::exists(path)) {
            const int id = QFontDatabase::addApplicationFont(path);
            if (id >= 0)
                qInfo("loaded bundled font: %s", qPrintable(QFontDatabase::applicationFontFamilies(id).value(0)));
        }
    }
}
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    loadBundledFonts();
    QCoreApplication::setOrganizationName(QStringLiteral("SlimeFinder"));
    QCoreApplication::setApplicationName(QStringLiteral("SlimeFinder QML"));
    QCoreApplication::setApplicationVersion(QStringLiteral("3.18.1.2"));
    app.setQuitOnLastWindowClosed(true);

    slime::ui::initTextCatalog();
    qmlRegisterType<MapView>("SlimeFinder.Native", 1, 0, "MapView");
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    qInstallMessageHandler(slimeQmlMessageHandler);

    // Hidden Widgets window: owns the proven search/cache/settings controllers
    // during the migration. The QML window is the only visible top-level window.
    slime::MainWindow legacyWindow;
    slime::QmlUiBridge bridge(&legacyWindow);

    if (qEnvironmentVariableIsSet("SLIME_QML_MODE")) {
        bridge.setSearchMode(qEnvironmentVariableIntValue("SLIME_QML_MODE"));
    }

    if (qEnvironmentVariableIsSet("SLIME_QML_RING_MODE")) {
        bridge.setRingScanMode(qEnvironmentVariableIntValue("SLIME_QML_RING_MODE"));
    }
    if (qEnvironmentVariableIsSet("SLIME_QML_PATTERN_GREEN")) {
        bridge.setPatternSize(5, 5);
        bridge.setPatternCell(0, 0, 2);
        bridge.setPatternCell(0, 1, 1);
    }

    if (qEnvironmentVariableIsSet("SLIME_QML_PLATFORM")) {
        bridge.setPlatform(qEnvironmentVariableIntValue("SLIME_QML_PLATFORM"));
    }
    if (qEnvironmentVariableIsSet("SLIME_QML_AUTOSTART")) {
        bridge.setSeed(qEnvironmentVariable("SLIME_QML_SEED", QStringLiteral("12345")));
        bridge.setRadius(qEnvironmentVariableIntValue("SLIME_QML_RADIUS") > 0
                             ? qEnvironmentVariableIntValue("SLIME_QML_RADIUS")
                             : 64);
        bridge.setTargetCount(5);
        if (qEnvironmentVariableIsSet("SLIME_QML_MULTI_HALF")) {
            bridge.setMultiSearchHalf(qEnvironmentVariableIntValue("SLIME_QML_MULTI_HALF"));
            bridge.setMultiScatterHalf(8);
            bridge.setMultiPortalCount(2);
            bridge.setMultiTimeHours(0.01);
        }
        if (bridge.searchMode() == 0) {
            bridge.setPatternSize(5, 5);
            bridge.setPatternCell(2, 2, 2);
            bridge.setPatternCell(2, 3, 2);
            bridge.setPatternCell(3, 2, 2);
        }
    }
    if (qEnvironmentVariableIsSet("SLIME_QML_TARGET")) {
        bridge.setTargetCount(qEnvironmentVariableIntValue("SLIME_QML_TARGET"));
    }
    if (qEnvironmentVariableIsSet("SLIME_QML_GPU_ENABLED")) {
        bridge.setGpuEnabled(qEnvironmentVariableIntValue("SLIME_QML_GPU_ENABLED") != 0);
    }

    QQmlApplicationEngine engine;
    auto* mapFrameProvider = new MapFrameProvider;
    engine.addImageProvider(QStringLiteral("mapframe"), mapFrameProvider);
    MapView::setFrameProvider(mapFrameProvider);
    engine.rootContext()->setContextProperty(QStringLiteral("backend"), &bridge);
    engine.rootContext()->setContextProperty(QStringLiteral("initialPage"),
        qEnvironmentVariableIntValue("SLIME_QML_PAGE"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialActivity"),
        qEnvironmentVariableIntValue("SLIME_QML_ACTIVITY"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialActivityTab"),
        qEnvironmentVariableIntValue("SLIME_QML_ACTIVITY_TAB"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialDownload"),
        qEnvironmentVariableIntValue("SLIME_QML_DOWNLOAD"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialInfo"),
        qEnvironmentVariableIntValue("SLIME_QML_INFO"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialAdvanced"),
        qEnvironmentVariableIntValue("SLIME_QML_ADVANCED"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialAbout"),
        qEnvironmentVariableIntValue("SLIME_QML_ABOUT"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialGpu"),
        qEnvironmentVariableIntValue("SLIME_QML_GPU"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialPatternEditor"),
        qEnvironmentVariableIntValue("SLIME_QML_PATTERN_EDITOR"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialUpdate"),
        qEnvironmentVariableIntValue("SLIME_QML_UPDATE"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialWidth"),
        qEnvironmentVariableIntValue("SLIME_QML_WIDTH"));
    engine.rootContext()->setContextProperty(QStringLiteral("initialHeight"),
        qEnvironmentVariableIntValue("SLIME_QML_HEIGHT"));
    engine.rootContext()->setContextProperty(
        QStringLiteral("cacheFxPreview"), qEnvironmentVariableIsSet("SLIME_QML_CACHE_FX_PREVIEW"));
    engine.rootContext()->setContextProperty(
        QStringLiteral("timingBubblePreview"), qEnvironmentVariableIsSet("SLIME_QML_TIMING_BUBBLE_PREVIEW"));
    engine.rootContext()->setContextProperty(QStringLiteral("sessionTraceEnabled"),
        qEnvironmentVariableIntValue("SLIME_QML_STATE_TRACE") == 1);
    engine.loadFromModule("SlimeFinder", "Main");
    if (engine.rootObjects().isEmpty()) {
        qWarning() << "SlimeFinderQml: QML root failed to load";
        return -1;
    }
    if (auto* quick = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst()))
        quick->setIcon(QIcon(QStringLiteral(":/icons/brand-mark.png")));
    if (qEnvironmentVariableIsSet("SLIME_QML_FULLSCREEN")) bridge.applyFullscreen(true);
    if (qEnvironmentVariableIsSet("SLIME_QML_ERROR_TEST")) {
        QTimer::singleShot(400, &bridge, [&bridge]() {
            bridge.setProperty("seed", QString());
            bridge.start();
        });
    }
    // QML 窗口关闭时取消并等待后台任务；若 5s 内仍停不下来，强制退出，避免残留进程。
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &bridge, [&bridge]() {
        if (!bridge.shutdown()) std::_Exit(0);
    });
    auto* fullscreenShortcut = new QShortcut(QKeySequence(Qt::Key_F11), qApp);
    fullscreenShortcut->setContext(Qt::ApplicationShortcut);
    QObject::connect(fullscreenShortcut, &QShortcut::activated, &bridge, [&bridge]() {
        bridge.toggleFullscreen();
    });

    if (qEnvironmentVariableIsSet("SLIME_QML_AUTOSTART")) {
        QTimer::singleShot(1500, &bridge, [&bridge]() { bridge.start(); });
    }
    if (qEnvironmentVariableIsSet("SLIME_QML_CANCEL_AFTER")) {
        const int ms = qEnvironmentVariableIntValue("SLIME_QML_CANCEL_AFTER");
        QTimer::singleShot(ms, &bridge, [&bridge]() { bridge.cancel(); });
    }
    if (qEnvironmentVariableIsSet("SLIME_QML_AUTOBUILD")) {
        bridge.setRadius(qEnvironmentVariableIntValue("SLIME_QML_RADIUS") > 0
                             ? qEnvironmentVariableIntValue("SLIME_QML_RADIUS")
                             : 16);
        QTimer::singleShot(1500, &bridge, [&bridge]() { bridge.startCacheBuild(); });
    }

    const QString shot = qEnvironmentVariable("SLIME_QML_SHOT");
    if (!shot.isEmpty()) {
        const int delay = qEnvironmentVariableIntValue("SLIME_QML_SHOT_DELAY") > 0
                              ? qEnvironmentVariableIntValue("SLIME_QML_SHOT_DELAY")
                              : 1000;
        QTimer::singleShot(delay, &app, [&engine, shot]() {
            if (auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst())) {
                window->grabWindow().save(shot);
            }
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
