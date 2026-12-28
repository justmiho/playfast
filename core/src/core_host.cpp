// C API 薄封装（被控端 Host 与单调时钟 / 采集输出查询）：不依赖 FFmpeg 解码器。

#include "playfast/core.h"

#include "log.h"
#include "net/identity.h"
#include "session.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <string>

struct pf_host {
    std::unique_ptr<pf::Host> impl;
    std::string last_error;
};

#if !defined(_WIN32)
#  include <chrono>
namespace pf {
pf_result create_host(const pf_host_config &, bool, std::unique_ptr<Host> &, std::string &error)
{
    error = "this platform is not implemented yet";
    return PF_ERR_UNSUPPORTED;
}
pf_result get_capture_output(uint32_t, pf_output_info &)
{
    return PF_ERR_UNSUPPORTED;
}
int64_t clock_now_us()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
}
} // namespace pf
#endif

extern "C" {

int64_t pf_clock_now_us(void)
{
    return pf::clock_now_us();
}

pf_result pf_get_capture_output(uint32_t index, pf_output_info *out_info)
{
    if (out_info == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return pf::get_capture_output(index, *out_info);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_host_create(const pf_host_config *config, pf_host **out_host)
{
    return pf_host_create_with_error(config, out_host, nullptr, 0);
}

pf_result pf_host_create_with_error(const pf_host_config *config, pf_host **out_host, char *detail, size_t capacity)
{
    const auto fail = [detail, capacity](pf_result result, const char *message) {
        if (detail && capacity) {
            const size_t n = std::min(capacity - 1, std::strlen(message));
            std::memcpy(detail, message, n);
            detail[n] = '\0';
        }
        pf::log(PF_LOG_ERROR, "pf_host_create: %s (%s)", pf_result_string(result), message);
        return result;
    };
    if (detail && capacity) {
        detail[0] = '\0';
    }
    if (out_host == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    *out_host = nullptr;
    if (config == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    if (config->device_id != nullptr && config->device_id[0] != '\0' && !pf::net::is_valid_device_id(config->device_id)) {
        return fail(PF_ERR_INVALID_ARGUMENT, "device_id must be 9..32 ASCII digits");
    }
    if (config->access_code != nullptr && config->access_code[0] != '\0'
        && !pf::net::is_valid_access_code(config->access_code)) {
        return fail(PF_ERR_INVALID_ARGUMENT, "access_code must be 8 ASCII alphanumeric characters");
    }
    const auto codec_val = static_cast<int>(config->codec);
    if (codec_val != 0 && config->codec != PF_CODEC_H264 && config->codec != PF_CODEC_HEVC
        && config->codec != PF_CODEC_AV1) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    if (config->chroma != PF_CHROMA_420 && config->chroma != PF_CHROMA_444
        && config->chroma != PF_CHROMA_444_STRICT) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        auto host = std::make_unique<pf_host>();
        std::string error;
        const pf_result result = pf::create_host(*config, false, host->impl, error);
        if (result != PF_OK) {
            return fail(result, error.c_str());
        }
        *out_host = host.release();
        return PF_OK;
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

void pf_host_destroy(pf_host *host)
{
    delete host;
}

pf_result pf_host_disconnect_client(pf_host *host)
{
    if (host == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return host->impl->disconnect_client();
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_host_get_status(pf_host *host, pf_host_status *out_status)
{
    if (host == nullptr || out_status == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    *out_status = {};
    try {
        return host->impl->status(*out_status, host->last_error);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

const char *pf_host_last_error(pf_host *host)
{
    return host != nullptr ? host->last_error.c_str() : "";
}

} // extern "C"
