#include "d3d11_util.h"

#include <timeapi.h>

#include <cstdio>

namespace pf::win {

std::string narrow(const wchar_t *text)
{
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(size - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    return out;
}

std::string hresult_string(HRESULT hr)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "hr=0x%08lx", static_cast<unsigned long>(hr));
    return buffer;
}

namespace {

int64_t qpc_frequency()
{
    static const int64_t frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return value.QuadPart;
    }();
    return frequency;
}

} // namespace

int64_t qpc_to_us(int64_t qpc_ticks)
{
    const int64_t frequency = qpc_frequency();
    // 拆成整秒和余数，避免 ticks * 1000000 溢出。
    return (qpc_ticks / frequency) * 1000000 + (qpc_ticks % frequency) * 1000000 / frequency;
}

int64_t now_us()
{
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return qpc_to_us(value.QuadPart);
}

HighResolutionTimer::HighResolutionTimer() : active_(timeBeginPeriod(1) == TIMERR_NOERROR) {}

HighResolutionTimer::~HighResolutionTimer()
{
    if (active_) {
        timeEndPeriod(1);
    }
}

HRESULT create_device(IDXGIAdapter *adapter, ComPtr<ID3D11Device> &device, ComPtr<ID3D11DeviceContext> &context)
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;

    // 指定了适配器时 driver type 必须是 UNKNOWN。
    HRESULT hr = D3D11CreateDevice(adapter, adapter != nullptr ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                   nullptr, flags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr,
                                   &context);
    if (FAILED(hr)) {
        return hr;
    }

    ComPtr<ID3D11Multithread> multithread;
    hr = context.As(&multithread);
    if (FAILED(hr)) {
        return hr;
    }
    multithread->SetMultithreadProtected(TRUE);
    return S_OK;
}

namespace {

bool is_primary_monitor(const DXGI_OUTPUT_DESC &desc)
{
    if (desc.Monitor != nullptr) {
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(desc.Monitor, &info)) {
            return (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
        }
    }
    return desc.DesktopCoordinates.left == 0 && desc.DesktopCoordinates.top == 0;
}

} // namespace

void enumerate_desktop_outputs(std::vector<DesktopOutput> &out)
{
    out.clear();
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return;
    }

    uint32_t seen = 0;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 adapter_desc{};
        adapter->GetDesc1(&adapter_desc);
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) {
                continue;
            }
            ComPtr<IDXGIOutput1> output1;
            if (FAILED(output.As(&output1))) {
                continue;
            }
            DesktopOutput item{};
            item.index = seen++;
            item.primary = is_primary_monitor(desc);
            item.adapter = adapter;
            item.output = output1;
            item.adapter_desc = adapter_desc;
            item.output_desc = desc;
            out.push_back(std::move(item));
        }
    }
}

bool find_desktop_output(uint32_t index, DesktopOutput &out)
{
    std::vector<DesktopOutput> outputs;
    enumerate_desktop_outputs(outputs);
    if (index >= outputs.size()) {
        return false;
    }
    out = std::move(outputs[index]);
    return true;
}

} // namespace pf::win
