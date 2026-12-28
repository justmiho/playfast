#include <QElapsedTimer>
#include <QGuiApplication>
#include <QLibrary>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QThread>

#include <windows.h>
#include <commctrl.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <memory>

namespace {

QRgb readResizeFill(QQuickWindow *window)
{
    using Microsoft::WRL::ComPtr;
    auto *renderer = window->rendererInterface();
    auto *context = static_cast<ID3D11DeviceContext *>(renderer->getResource(window, QSGRendererInterface::DeviceContextResource));
    if (!context)
        return 0;
    ComPtr<ID3D11RenderTargetView> target;
    window->beginExternalCommands();
    context->OMGetRenderTargets(1, target.GetAddressOf(), nullptr);
    window->endExternalCommands();
    if (!target)
        return 0;
    ComPtr<ID3D11Resource> buffer;
    target->GetResource(buffer.GetAddressOf());
    ComPtr<IDXGISurface> surface;
    ComPtr<IDXGISwapChain1> chain;
    DXGI_RGBA fill{};
    if (!buffer || FAILED(buffer.As(&surface)) || FAILED(surface->GetParent(IID_PPV_ARGS(&chain)))
        || FAILED(chain->GetBackgroundColor(&fill)))
        return 0;
    return QColor::fromRgbF(fill.r, fill.g, fill.b).rgb();
}

struct SizeMessages {
    bool inSize = false;
    int sizes = 0;
    int nestedPaints = 0;
};

LRESULT CALLBACK monitorPaint(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR data)
{
    auto &messages = *reinterpret_cast<SizeMessages *>(data);
    if (message == WM_SIZE) {
        ++messages.sizes;
        const bool wasInSize = messages.inSize;
        messages.inSize = true;
        const LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);
        messages.inSize = wasInSize;
        return result;
    }
    if (message == WM_PAINT && messages.inSize)
        ++messages.nestedPaints;
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

int run(int argc, char **argv)
{
    QGuiApplication application(argc, argv);
    QLibrary ui(QCoreApplication::applicationDirPath() + QStringLiteral("/playfast_ui"));
    if (!ui.load()) {
        qWarning() << ui.errorString();
        return 1;
    }
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(R"(
        import QtQuick
        import Playfast
        Window {
            id: root
            width: 320; height: 240
            flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowDoesNotAcceptFocus
            WindowChromeController { id: chrome; objectName: "chrome"; backgroundColor: root.color }
            Component.onCompleted: chrome.window = root
            Rectangle { width: 8; height: 8; anchors.right: parent.right; color: "green" }
            HomeIcon {
                anchors.centerIn: parent
                width: 48; height: 48
                glyph: "settings"
                ink: "#ffffff"
            }
        }
    )", QUrl());
    std::atomic<QRgb> observed{0};
    std::unique_ptr<QObject> object(component.create());
    auto *window = qobject_cast<QQuickWindow *>(object.get());
    if (!window) {
        qWarning() << component.errors();
        return 1;
    }
    QObject::connect(window, &QQuickWindow::beforeRenderPassRecording, window, [window, &observed] {
        if (window->rendererInterface()->graphicsApi() == QSGRendererInterface::Direct3D11)
            observed.store(readResizeFill(window));
    }, Qt::DirectConnection);
    window->show();
    const auto waitForFill = [&](const QColor &color) {
        QElapsedTimer timeout;
        timeout.start();
        while (observed.load() != color.rgb() && timeout.elapsed() < 5000) {
            QCoreApplication::processEvents();
            QThread::msleep(5);
        }
        return observed.load() == color.rgb();
    };
    for (const QColor color : {QColor(243, 239, 235), QColor(32, 36, 40)}) {
        window->setColor(color);
        if (!waitForFill(color)) {
            if (!window->isExposed() || window->rendererInterface()->graphicsApi() != QSGRendererInterface::Direct3D11)
                return 77;
            std::fprintf(stderr, "DXGI resize fill: expected %08x, got %08x\n", color.rgb(), observed.load());
            return 1;
        }
    }
    if (window->requestedFormat().swapInterval() != 0) {
        std::fprintf(stderr, "UI presentation still waits for vsync\n");
        return 1;
    }
    HWND hwnd = reinterpret_cast<HWND>(window->winId());
    SizeMessages messages;
    if (!SetWindowSubclass(hwnd, monitorPaint, 1, reinterpret_cast<DWORD_PTR>(&messages)))
        return 1;
    RECT rect{};
    GetWindowRect(hwnd, &rect);
    QElapsedTimer elapsed;
    elapsed.start();
    SendMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
    for (int step = 0; step < 32; ++step) {
        rect.right += 7;
        rect.bottom += 3;
        SendMessageW(hwnd, WM_SIZING, WMSZ_BOTTOMRIGHT, reinterpret_cast<LPARAM>(&rect));
        SetWindowPos(hwnd, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                     SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
    }
    SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
    RemoveWindowSubclass(hwnd, monitorPaint, 1);
    std::printf("%d native resizes in %lld ms, %d nested paints\n", messages.sizes, elapsed.elapsed(), messages.nestedPaints);
    if (messages.sizes != 32 || messages.nestedPaints != 0)
        return 1;
    auto countBrightCenterPixels = [&]() -> int {
        const QImage img = window->grabWindow();
        if (img.isNull())
            return -1;
        int bright = 0;
        for (int y = 0; y < img.height(); ++y) {
            for (int x = 0; x < img.width(); ++x) {
                const QColor c = img.pixelColor(x, y);
                if (c.red() > 150 && c.green() > 150 && c.blue() > 150)
                    ++bright;
            }
        }
        return bright;
    };
    const int initialPixels = countBrightCenterPixels();
    window->hide();
    QCoreApplication::processEvents();
    observed.store(0);
    window->show();
    if (!waitForFill(window->color()))
        return 1;
    for (int i = 0; i < 10; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(10);
    }

    // 回归验证：模拟隐藏到托盘 -> hideToTray() -> releaseResourcesForTray() -> 重新打开主窗口后，
    // HomeIcon（QtQuick.Shapes CurveRenderer）像素必须完整恢复，不能变成空白。
    const int beforePixels = countBrightCenterPixels();
    QObject *chrome = window->findChild<QObject *>(QStringLiteral("chrome"));
    if (!chrome || !QMetaObject::invokeMethod(chrome, "hideToTray")) {
        std::fprintf(stderr, "failed to invoke hideToTray\n");
        return 1;
    }
    QCoreApplication::processEvents();
    if (window->isVisible()) {
        std::fprintf(stderr, "window remained visible after hideToTray\n");
        return 1;
    }
    if (!QMetaObject::invokeMethod(chrome, "releaseResourcesForTray")) {
        std::fprintf(stderr, "failed to invoke releaseResourcesForTray\n");
        return 1;
    }
    for (int i = 0; i < 10; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(10);
    }
    observed.store(0);
    window->show();
    if (!waitForFill(window->color()))
        return 1;
    for (int i = 0; i < 10; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(10);
    }
    const int afterPixels = countBrightCenterPixels();
    std::printf("HomeIcon pixels initial=%d, after-hide-show=%d, after-tray-release=%d\n",
                initialPixels, beforePixels, afterPixels);
    if (initialPixels < 50 || beforePixels < 50 || afterPixels < 50) {
        std::fprintf(stderr, "Shape icons failed to restore after releaseResourcesForTray (initial=%d, before=%d, after=%d)\n",
                     initialPixels, beforePixels, afterPixels);
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    HDESK previous = GetThreadDesktop(GetCurrentThreadId());
    const auto name = QStringLiteral("playfast-resize-%1").arg(GetCurrentProcessId()).toStdWString();
    HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desktop)
        return 77;
    const int result = SetThreadDesktop(desktop) ? run(argc, argv) : 77;
    SetThreadDesktop(previous);
    CloseDesktop(desktop);
    return result;
}
