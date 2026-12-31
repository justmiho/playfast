// C API 薄封装（身份、版本与日志）：零音视频/网络/GPU 依赖，供 UI、Host、Session、Service 共用。

#include "playfast/core.h"

#include "log.h"
#include "net/identity.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <string>

#ifndef PF_VERSION_STRING
#  define PF_VERSION_STRING "0.0.0-dev"
#endif

namespace {

void copy_cstr(char *dst, size_t dst_cap, const std::string &src)
{
    if (dst == nullptr || dst_cap == 0) {
        return;
    }
    const size_t n = std::min(dst_cap - 1, src.size());
    if (n > 0) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

} // namespace

extern "C" {

const char *pf_version_string(void)
{
    return PF_VERSION_STRING;
}

const char *pf_result_string(pf_result result)
{
    switch (result) {
    case PF_OK:
        return "ok";
    case PF_NO_FRAME:
        return "no new frame";
    case PF_ERR_INVALID_ARGUMENT:
        return "invalid argument";
    case PF_ERR_OUT_OF_MEMORY:
        return "out of memory";
    case PF_ERR_INTERNAL:
        return "internal error";
    case PF_ERR_UNSUPPORTED:
        return "no usable hardware encoder or decoder";
    case PF_ERR_NOT_FOUND:
        return "not found";
    case PF_ERR_DEVICE:
        return "device error";
    case PF_ERR_CONNECTION:
        return "cannot reach the remote host";
    case PF_ERR_AUTH:
        return "authentication failed";
    case PF_ERR_BUSY:
        return "remote host is busy";
    }
    return "unknown error";
}

void pf_set_log_callback(pf_log_callback callback, void *user)
{
    pf::set_log_callback(callback, user);
}

pf_result pf_get_host_identity(const char *data_dir, pf_host_identity *out_identity)
{
    if (out_identity == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    *out_identity = {};
    try {
        pf::net::HostIdentity id;
        std::string error;
        const std::string dir = (data_dir != nullptr) ? data_dir : "";
        if (!pf::net::load_or_create_host_identity(dir, id, error)) {
            pf::log(PF_LOG_ERROR, "pf_get_host_identity: %s", error.c_str());
            return PF_ERR_INTERNAL;
        }
        copy_cstr(out_identity->device_id, sizeof(out_identity->device_id), id.device_id);
        copy_cstr(out_identity->access_code, sizeof(out_identity->access_code), id.access_code);
        copy_cstr(out_identity->cert_fingerprint, sizeof(out_identity->cert_fingerprint), id.cert_fingerprint);
        return PF_OK;
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_set_host_identity(const char *data_dir, const char *device_id, const char *access_code)
{
    const bool has_id = (device_id != nullptr && device_id[0] != '\0');
    const bool has_code = (access_code != nullptr && access_code[0] != '\0');
    if (!has_id && !has_code) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    if (has_id && !pf::net::is_valid_device_id(device_id)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    if (has_code && !pf::net::is_valid_access_code(access_code)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        pf::net::HostIdentity id;
        std::string error;
        const std::string dir = (data_dir != nullptr) ? data_dir : "";
        const std::string id_str = has_id ? device_id : "";
        const std::string code_str = has_code ? access_code : "";
        if (!pf::net::update_host_identity(dir, has_id ? &id_str : nullptr, has_code ? &code_str : nullptr, id,
                                           error)) {
            pf::log(PF_LOG_ERROR, "pf_set_host_identity: %s", error.c_str());
            return PF_ERR_INTERNAL;
        }
        return PF_OK;
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

} // extern "C"
