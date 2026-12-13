// duplis — exact and similar video duplicate finder for Omarchy.

#include <QCoreApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include "backend.h"
#include "cli.h"
#include "frameprovider.h"
#include "scanner.h"
#include "theme.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    // Decide headless CLI mode before QGuiApplication is constructed, because
    // QGuiApplication aborts when no Wayland/X11 display is present.
    if (Cli::isHeadlessCommand(argc, argv)) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
        QCoreApplication app(argc, argv);
        app.setApplicationName("duplis");
        app.setApplicationVersion("0.1.0");
        return Cli::runHeadless(argc, argv);
    }

    QGuiApplication app(argc, argv);
    app.setApplicationName("duplis");
    app.setApplicationVersion("0.1.0");

    // Matches the window to duplis.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon.
    app.setDesktopFileName("duplis");
    app.setWindowIcon(QIcon::fromTheme("duplis", QIcon(":/duplis.svg")));

    QQuickStyle::setStyle("Material");

    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    Backend backend;

    const QStringList initialFolders = Cli::guiFoldersFromArgs(app.arguments());
    for (const QString &folder : initialFolders)
        backend.addFolder(folder);

    const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT");
    // When inspecting via `omarchy agent look app -- ./build/duplis <folder>`,
    // scan synchronously before showing so the screenshot captures real results.
    if (!shot.isEmpty() && !initialFolders.isEmpty()) {
        ScanOptions opts;
        opts.folders = initialFolders;
        opts.minFileSizeBytes = 0;
        opts.minSimilarityPercent = backend.minSimilarity();
        opts.useGpu = false;
        opts.useAudio = true;
        opts.useAi = false;
        const ScanResult res = Scanner::scanBlocking(opts);
        if (res.error.isEmpty())
            backend.setResultsForTesting(res.groups, res.stats);
    }

    QQmlApplicationEngine engine;
    engine.addImageProvider(QStringLiteral("duplis"), new FrameImageProvider());
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    if (!shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
