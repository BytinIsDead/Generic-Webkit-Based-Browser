// WebKit Browser entry point (desktop: Linux, Windows, macOS).
#include "app_context.h"
#include "main_window.h"
#include "browser/url.hpp"
#include "browser/util.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QScreen>
#include <QTimer>
#include <iostream>

int main(int argc, char** argv)
{
#if !defined(_WIN32) && !defined(__APPLE__)
    // WebKitGTK is embedded by reparenting its X11 window into the browser window. Force the X11
    // platform plugin and the X11 GDK backend: Wayland does not allow foreign window reparenting.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "xcb");
    if (qEnvironmentVariableIsEmpty("GDK_BACKEND"))
        qputenv("GDK_BACKEND", "x11");
#endif
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("WebKitBrowser"));
    QCoreApplication::setApplicationName(QStringLiteral("WebKit Browser"));
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0"));
    QCoreApplication::setApplicationDisplayName(QStringLiteral("GWB"));
    app.setStyle(QStringLiteral("Fusion"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("GWB (Generic WebKit Browser) — an old-Safari-style browser built on WebKit."));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption dataOption(QStringLiteral("data-dir"), QStringLiteral("Use this folder for profile data instead of the default location."), QStringLiteral("dir"));
    QCommandLineOption themeOption(QStringLiteral("theme"), QStringLiteral("Force the brushed metal brightness: light or dark (default: follow the system)."), QStringLiteral("theme"));
    QCommandLineOption installOption(QStringLiteral("install-extension"), QStringLiteral("Install an unpacked Manifest V2 extension folder, then exit."), QStringLiteral("dir"));
    QCommandLineOption privateOption(QStringLiteral("private"), QStringLiteral("Open the first tab in Private Browsing."));
    QCommandLineOption screenshotOption(QStringLiteral("screenshot"), QStringLiteral("Save a screenshot of the window to this PNG file, then exit."), QStringLiteral("file"));
    QCommandLineOption exitAfterOption(QStringLiteral("exit-after"), QStringLiteral("Quit after this many milliseconds."), QStringLiteral("ms"));
    parser.addOption(dataOption);
    parser.addOption(themeOption);
    parser.addOption(installOption);
    parser.addOption(privateOption);
    parser.addOption(screenshotOption);
    parser.addOption(exitAfterOption);
    parser.addPositionalArgument(QStringLiteral("urls"), QStringLiteral("URLs or search text to open in new tabs."));
    parser.process(app);

    if (parser.isSet(themeOption)) {
        QString forced = parser.value(themeOption);
        if (forced == QStringLiteral("dark") || forced == QStringLiteral("light"))
            qputenv("WEBKIT_BROWSER_THEME", forced.toUtf8());
    }

    AppContext context(parser.value(dataOption).toStdString());

    if (parser.isSet(installOption)) {
        std::string error;
        if (context.extensions->installFromDirectory(parser.value(installOption).toStdString(), &error)) {
            std::cout << "Installed extension into " << context.paths.extensionsDir << std::endl;
            return 0;
        }
        std::cerr << "Extension install failed: " << error << std::endl;
        return 1;
    }

    int exitCode = 0;
    {
        MainWindow window(context);
        window.show();

        for (const QString& argument : parser.positionalArguments()) {
            std::string text = argument.toStdString();
            browser::AddressInput input = browser::classifyInput(text, context.settings.searchEngine);
            std::string url = input.kind == browser::InputKind::StartPage ? std::string(browser::kStartPageUrl) : input.url;
            window.openUrlInNewTab(url, true, parser.isSet(privateOption));
        }
        if (parser.isSet(privateOption) && parser.positionalArguments().isEmpty()) {
            context.settings.sidebarVisible = context.settings.sidebarVisible; // unchanged
            window.openUrlInNewTab(browser::kStartPageUrl, true, true);
        }

        int exitAfterMs = parser.isSet(exitAfterOption) ? parser.value(exitAfterOption).toInt() : 0;
        if (parser.isSet(screenshotOption)) {
            QString path = parser.value(screenshotOption);
            int delay = exitAfterMs > 200 ? exitAfterMs - 150 : 4500;
            QTimer::singleShot(delay, &app, [&window, path]() {
                if (QScreen* screen = window.screen()) {
                    QPixmap shot = screen->grabWindow(window.winId());
                    shot.save(path);
                }
            });
        }
        if (exitAfterMs > 0)
            QTimer::singleShot(exitAfterMs, &app, [&app]() { app.quit(); });

        exitCode = app.exec();
    }

    // All engines are destroyed here; apply "clear when quitting" privacy settings.
    context.applyClearOnExit();
    context.saveAll();
    return exitCode;
}
