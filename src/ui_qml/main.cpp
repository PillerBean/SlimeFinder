#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QImage>
#include <QString>
#include <QFile>
#include <QDebug>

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

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("SlimeFinder"));
    QCoreApplication::setApplicationName(QStringLiteral("SlimeFinder QML"));
    QCoreApplication::setApplicationVersion(QStringLiteral("3.18.0.0"));

    QQuickStyle::setStyle(QStringLiteral("Basic"));
    qInstallMessageHandler(slimeQmlMessageHandler);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("initialPage"),
        qEnvironmentVariableIntValue("SLIME_QML_PAGE"));
    engine.loadFromModule("SlimeFinder", "Main");
    if (engine.rootObjects().isEmpty()) {
        qWarning() << "SlimeFinderQml: QML root failed to load";
        return -1;
    }

    const QString shot = qEnvironmentVariable("SLIME_QML_SHOT");
    if (!shot.isEmpty()) {
        QTimer::singleShot(1000, &app, [&engine, shot]() {
            if (auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst())) {
                window->grabWindow().save(shot);
            }
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
