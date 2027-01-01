#include <QCoreApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QImageReader>
#include <QPixmap>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QSettings>
#include <QStyleHints>
#include <cstring>
#include "AgentController.h"
#include "PackageManager.h"
#include "SessionLauncher.h"
#include "TrayController.h"
#include "WindowChromeController.h"
#ifdef Q_OS_WIN
#  include <QWinEventNotifier>
#  include <qt_windows.h>
#  include <memory>
#endif

#if defined(_WIN32)
#  if defined(PF_UI_BUILDING)
#    define PF_UI_API __declspec(dllexport)
#  else
#    define PF_UI_API __declspec(dllimport)
#  endif
#else
#  define PF_UI_API __attribute__((visibility("default")))
#endif

extern "C" PF_UI_API int pf_run_ui(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("playfast"));
    {
        QImageReader reader(QStringLiteral(":/icons/ios_icon_1024.png"), QByteArrayLiteral("png"));
        reader.setScaledSize(QSize(64, 64));
        const QImage img = reader.read();
        if (!img.isNull()) {
            app.setWindowIcon(QIcon(QPixmap::fromImage(img)));
        }
    }

#if defined(_WIN32)
    // Local\ is scoped to this logon session. An auto-reset event also queues
    // activation while the first instance is still loading QML.
    std::unique_ptr<void, decltype(&CloseHandle)> activation(
        CreateEventW(nullptr, FALSE, FALSE, L"Local\\playfast.ui.activate.v1"), CloseHandle);
    const DWORD activationError = GetLastError();
    if (!activation) {
        qCritical("Cannot create UI activation event: %lu", activationError);
        return 1;
    }
    if (activationError == ERROR_ALREADY_EXISTS) {
        return SetEvent(activation.get()) ? 0 : 1;
    }
    // Windows 托盘常驻：关闭主窗口只隐藏到系统托盘，显式点托盘“退出”才结束事件循环。
    QGuiApplication::setQuitOnLastWindowClosed(false);
#endif

    // 三端统一用 Fusion：外观一致，并且跟随系统的浅色 / 深色。
    // 不指定的话 Windows 上会用 "Windows" 原生样式，它在深色模式下按钮是白底白字。
    // 想试别的样式时设置环境变量 QT_QUICK_CONTROLS_STYLE（比如 FluentWinUI3、Material）。
    if (qEnvironmentVariableIsEmpty("QT_QUICK_CONTROLS_STYLE")) {
        QQuickStyle::setStyle(QStringLiteral("Fusion"));
    }

    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        const QString savedTheme = settings.value(QStringLiteral("ui/themeMode")).toString().trimmed().toLower();
        if (auto *hints = app.styleHints()) {
            if (savedTheme == QStringLiteral("dark")) {
                hints->setColorScheme(Qt::ColorScheme::Dark);
            } else if (savedTheme == QStringLiteral("light")) {
                hints->setColorScheme(Qt::ColorScheme::Light);
            } else {
                hints->unsetColorScheme();
            }
        }
    }

    QQmlApplicationEngine engine;
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed, &app,
        [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("Playfast", "Main");
#ifdef Q_OS_WIN
    QWinEventNotifier notifier(activation.get());
    QObject::connect(&notifier, &QWinEventNotifier::activated, &engine, [&engine] {
        if (!engine.rootObjects().isEmpty()) {
            QMetaObject::invokeMethod(engine.rootObjects().first(), "bringToFront");
        }
    });
#endif

    return app.exec();
}

extern "C" PF_UI_API const QMetaObject *pf_ui_meta_object(const char *class_name)
{
    if (class_name == nullptr) {
        return nullptr;
    }
    if (std::strcmp(class_name, "SessionLauncher") == 0) {
        return &SessionLauncher::staticMetaObject;
    }
    if (std::strcmp(class_name, "AgentController") == 0) {
        return &AgentController::staticMetaObject;
    }
    if (std::strcmp(class_name, "PackageManager") == 0) {
        return &PackageManager::staticMetaObject;
    }
    if (std::strcmp(class_name, "TrayController") == 0) {
        return &TrayController::staticMetaObject;
    }
    if (std::strcmp(class_name, "WindowChromeController") == 0) {
        return &WindowChromeController::staticMetaObject;
    }
    return nullptr;
}
