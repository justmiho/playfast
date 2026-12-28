#include "hw_encoder.h"

#include "amf_encoder.h"
#include "nvenc_encoder.h"
#include "vpl_encoder.h"

namespace pf::win {

uint32_t get_d3d11_device_vendor_id(ID3D11Device *device, std::string *adapter_name)
{
    if (adapter_name != nullptr) {
        adapter_name->clear();
    }
    if (device == nullptr) {
        return 0;
    }
    ComPtr<IDXGIDevice> dxgi_dev;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_dev)))) {
        return 0;
    }
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgi_dev->GetAdapter(&adapter)) || !adapter) {
        return 0;
    }
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(adapter->GetDesc(&desc))) {
        return 0;
    }
    if (adapter_name != nullptr) {
        *adapter_name = narrow(desc.Description);
    }
    return desc.VendorId;
}

uint32_t probe_hw_encoder_codecs(ComPtr<ID3D11Device> device, uint32_t width, uint32_t height, HwEncoderBackend backend)
{
    if (device == nullptr || width == 0 || height == 0) {
        return 0;
    }
    if (backend == HwEncoderBackend::vpl) {
        return probe_vpl_encoder_codecs(std::move(device), width, height);
    }
    if (backend == HwEncoderBackend::nvenc) {
        return probe_nvenc_encoder_codecs(std::move(device), width, height);
    }
    if (backend == HwEncoderBackend::amf) {
        return probe_amf_encoder_codecs(std::move(device), width, height);
    }

    const uint32_t vendor = get_d3d11_device_vendor_id(device.Get());
    if (vendor == 0x8086) {
        return probe_vpl_encoder_codecs(std::move(device), width, height);
    }
    if (vendor == 0x10de) {
        return probe_nvenc_encoder_codecs(std::move(device), width, height);
    }
    if (vendor == 0x1002) {
        return probe_amf_encoder_codecs(std::move(device), width, height);
    }

    // 虚拟显示适配器或未知 VendorId：依次试探三家硬件运行时。
    if (const uint32_t m = probe_nvenc_encoder_codecs(device, width, height); m != 0) {
        return m;
    }
    if (const uint32_t m = probe_vpl_encoder_codecs(device, width, height); m != 0) {
        return m;
    }
    if (const uint32_t m = probe_amf_encoder_codecs(device, width, height); m != 0) {
        return m;
    }
    return 0;
}

std::unique_ptr<VideoEncoder> create_hw_encoder(ComPtr<ID3D11Device> device, const EncoderConfig &config,
                                                bool &unsupported, std::string &error, HwEncoderBackend backend)
{
    unsupported = false;
    if (device == nullptr) {
        error = "D3D11 device is null";
        return nullptr;
    }

    if (backend == HwEncoderBackend::vpl) {
        return create_vpl_encoder(std::move(device), config, unsupported, error);
    }
    if (backend == HwEncoderBackend::nvenc) {
        return create_nvenc_encoder(std::move(device), config, unsupported, error);
    }
    if (backend == HwEncoderBackend::amf) {
        return create_amf_encoder(std::move(device), config, unsupported, error);
    }

    std::string adapter_name;
    const uint32_t vendor = get_d3d11_device_vendor_id(device.Get(), &adapter_name);
    if (vendor == 0x8086) {
        return create_vpl_encoder(std::move(device), config, unsupported, error);
    }
    if (vendor == 0x10de) {
        return create_nvenc_encoder(std::move(device), config, unsupported, error);
    }
    if (vendor == 0x1002) {
        return create_amf_encoder(std::move(device), config, unsupported, error);
    }

    // 虚拟适配器：依次尝试硬件后端。
    if (auto enc = create_nvenc_encoder(device, config, unsupported, error)) {
        return enc;
    }
    if (auto enc = create_vpl_encoder(device, config, unsupported, error)) {
        return enc;
    }
    if (auto enc = create_amf_encoder(device, config, unsupported, error)) {
        return enc;
    }
    unsupported = true;
    error = "no hardware video encoder available on adapter '" + adapter_name + "'";
    return nullptr;
}

} // namespace pf::win
