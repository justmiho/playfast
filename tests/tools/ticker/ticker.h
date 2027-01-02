// 一个置顶的小窗口，每次垂直同步重画一次：显示毫秒计数和一条来回移动的色块。
//
// 用途：
//   - 屏幕静止时 Desktop Duplication 不出帧。回环测试要有稳定的画面变化，就开着它。
//   - 肉眼 / 拍照量端到端延迟：同时拍下原屏幕和会话窗口里的毫秒数，相减。
//   - 压力模式（Options::stress）：窗口变大，里面是一张不停滚动的杂乱画面，每 2 秒整张换一次。
//     用来看画面大幅变化时编码器的码率控制和耗时。滚动是"运动补偿能处理"的变化，换图相当于场景切换。
//
// 只有头文件，Windows 专用。窗口和消息循环都在调用 run() 的线程上。
#pragma once

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include <dwmapi.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace pf::ticker {

struct Options {
    bool stress = false;
};

constexpr int kStressWidth = 1600;
constexpr int kStressHeight = 900;
constexpr int kStressSceneMs = 2000;
constexpr int kStressScrollPerSecond = 480; // 像素

struct State {
    LARGE_INTEGER start{};
    LARGE_INTEGER frequency{};
    HFONT font = nullptr;

    // 压力模式：一张两倍高的位图（下半张重复上半张），滚动时从里面截一屏。
    bool stress = false;
    HDC scene_dc = nullptr;
    HBITMAP scene_bitmap = nullptr;
    uint32_t *scene_pixels = nullptr;
    long long scene_index = -1;
};

// 画一张新的"场景"：一堆大小不一的色块（像界面），其中一部分带逐像素的杂色（像照片、视频里的纹理）。
// 内容只由 index 决定，所以每次运行的画面序列都一样。
inline void draw_stress_scene(State &state, long long index)
{
    uint32_t seed = static_cast<uint32_t>(index) * 2654435761u + 12345u;
    const auto next = [&seed] {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return seed;
    };
    uint32_t *pixels = state.scene_pixels;
    const uint32_t base = next() & 0x003f3f3f;
    for (int i = 0; i < kStressWidth * kStressHeight; ++i) {
        pixels[i] = base;
    }
    for (int block = 0; block < 300; ++block) {
        const int w = 20 + static_cast<int>(next() % 300);
        const int h = 12 + static_cast<int>(next() % 160);
        const int x = static_cast<int>(next() % kStressWidth);
        const int y = static_cast<int>(next() % kStressHeight);
        const uint32_t color = next() & 0x00ffffff;
        const bool textured = next() % 3 == 0;
        for (int row = y; row < y + h && row < kStressHeight; ++row) {
            uint32_t *line = pixels + static_cast<size_t>(row) * kStressWidth;
            for (int column = x; column < x + w && column < kStressWidth; ++column) {
                line[column] = textured ? (color ^ (next() & 0x003f3f3f)) : color;
            }
        }
    }
    std::memcpy(pixels + static_cast<size_t>(kStressWidth) * kStressHeight, pixels,
                static_cast<size_t>(kStressWidth) * kStressHeight * sizeof(uint32_t));
    state.scene_index = index;
}

inline LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    auto *state = reinterpret_cast<State *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(hwnd, &paint);
        RECT client{};
        GetClientRect(hwnd, &client);

        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const long long ms = state != nullptr
            ? (now.QuadPart - state->start.QuadPart) * 1000 / state->frequency.QuadPart
            : 0;

        if (state != nullptr && state->stress && state->scene_dc != nullptr) {
            if (ms / kStressSceneMs != state->scene_index) {
                draw_stress_scene(*state, ms / kStressSceneMs);
            }
            const int offset = static_cast<int>(ms * kStressScrollPerSecond / 1000 % kStressHeight);
            BitBlt(dc, 0, 0, kStressWidth, kStressHeight, state->scene_dc, 0, offset, SRCCOPY);
            // 毫秒数和色块画在左上角一块深色底上，和普通模式一样能读。
            client = {0, 0, 420, 140};
        }
        const HBRUSH background = CreateSolidBrush(RGB(16, 16, 16));
        FillRect(dc, &client, background);
        DeleteObject(background);

        // 色块 1 秒走一个来回，位置只由时间决定。
        const int width = client.right - client.left;
        const int bar_width = 40;
        const int phase = static_cast<int>(ms % 1000);
        const int travel = width - bar_width;
        const int x = phase < 500 ? travel * phase / 500 : travel * (1000 - phase) / 500;
        const RECT bar = {x, client.bottom - 24, x + bar_width, client.bottom};
        const HBRUSH brush = CreateSolidBrush(RGB(255, 200, 0));
        FillRect(dc, &bar, brush);
        DeleteObject(brush);

        wchar_t text[32];
        swprintf_s(text, L"%lld", ms);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        const HGDIOBJ old_font = state != nullptr && state->font != nullptr ? SelectObject(dc, state->font) : nullptr;
        RECT text_rect = client;
        text_rect.bottom -= 24;
        DrawTextW(dc, text, -1, &text_rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (old_font != nullptr) {
            SelectObject(dc, old_font);
        }
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
}

// 在屏幕坐标 (x, y) 处开窗口，一直跑到 stop 变成 true 或者窗口被关掉。
inline void run(int x, int y, const std::atomic<bool> &stop, const Options &options = {})
{
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    window_class.lpszClassName = L"PlayfastTicker";
    RegisterClassW(&window_class);

    State state;
    QueryPerformanceFrequency(&state.frequency);
    QueryPerformanceCounter(&state.start);
    state.font = CreateFontW(72, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

    if (options.stress) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = kStressWidth;
        info.bmiHeader.biHeight = -2 * kStressHeight; // 负数：第一行在最上面
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void *bits = nullptr;
        state.scene_dc = CreateCompatibleDC(nullptr);
        state.scene_bitmap = CreateDIBSection(state.scene_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (state.scene_dc != nullptr && state.scene_bitmap != nullptr) {
            SelectObject(state.scene_dc, state.scene_bitmap);
            state.scene_pixels = static_cast<uint32_t *>(bits);
            state.stress = true;
        }
    }

    const HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, window_class.lpszClassName,
                                      L"playfast ticker", WS_POPUP | WS_BORDER, x, y, state.stress ? kStressWidth : 420,
                                      state.stress ? kStressHeight : 140, nullptr, nullptr, instance, nullptr);
    if (hwnd == nullptr) {
        return;
    }
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);

    bool alive = true;
    while (alive) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                alive = false;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!alive) {
            break;
        }
        if (stop.load()) {
            DestroyWindow(hwnd);
            continue;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        UpdateWindow(hwnd);
        DwmFlush(); // 等下一次合成，相当于按刷新率节流
    }

    if (state.font != nullptr) {
        DeleteObject(state.font);
    }
    if (state.scene_dc != nullptr) {
        DeleteDC(state.scene_dc);
    }
    if (state.scene_bitmap != nullptr) {
        DeleteObject(state.scene_bitmap);
    }
    UnregisterClassW(window_class.lpszClassName, instance);
}

} // namespace pf::ticker
