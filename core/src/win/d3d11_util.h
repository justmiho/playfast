// core 内部用的 D3D11 / DXGI 小工具。不对外暴露。
#pragma once

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif

#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace pf::win {

using Microsoft::WRL::ComPtr;

std::string narrow(const wchar_t *text);
std::string hresult_string(HRESULT hr);

// 单调时钟，微秒。和 DXGI 的 LastPresentTime 同源（QueryPerformanceCounter）。
int64_t now_us();
int64_t qpc_to_us(int64_t qpc_ticks);

// 会话活跃期间把本进程的 Windows 定时器粒度调到 1 ms（timeBeginPeriod(1)），析构时配对恢复。
// 实测 Windows 11 默认 15.6 ms 粒度下，select(..., 2 ms) 的实际等待中位数是 15.6 ms；
// 打开后降到 2.3 ms，避免控制端催重传和求救被系统时钟白白拖慢十几毫秒。
class HighResolutionTimer {
public:
    HighResolutionTimer();
    ~HighResolutionTimer();
    HighResolutionTimer(const HighResolutionTimer &) = delete;
    HighResolutionTimer &operator=(const HighResolutionTimer &) = delete;

private:
    bool active_ = false;
};

// 在指定适配器上建 D3D11 设备。
//   - 带 VIDEO_SUPPORT：采集后的颜色转换、硬解都要用视频接口。
//   - 打开 multithread protection：VPL 和 libavcodec 都会在自己的线程里用这个设备。
HRESULT create_device(IDXGIAdapter *adapter, ComPtr<ID3D11Device> &device, ComPtr<ID3D11DeviceContext> &context);

// 一块接在桌面上的显示输出，以及驱动它的适配器。
struct DesktopOutput {
    uint32_t index = 0;
    bool primary = false;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput1> output;
    DXGI_ADAPTER_DESC1 adapter_desc{};
    DXGI_OUTPUT_DESC output_desc{};
};

// 按"接在桌面上的输出"从 0 开始编号，顺序是适配器顺序、再输出顺序。找不到返回 false。
bool find_desktop_output(uint32_t index, DesktopOutput &out);

// 枚举所有接在桌面上的显示输出（顺序与 find_desktop_output 一致）。
void enumerate_desktop_outputs(std::vector<DesktopOutput> &out);

} // namespace pf::win
