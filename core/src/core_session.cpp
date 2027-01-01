// C API 薄封装（控制端 Session 与硬件解码能力探测）：唯一引入 FFmpeg 解码器的边界。

#include "playfast/core.h"
#include "playfast/agent.h"

#include "log.h"
#include "net/identity.h"
#include "session.h"

#include <cmath>
#include <memory>
#include <new>
#include <string>
#include <vector>

struct pf_session {
    std::unique_ptr<pf::Session> impl;
};

#if !defined(_WIN32)
namespace pf {
#  if !defined(__ANDROID__)
pf_result create_session(const pf_session_config &, std::unique_ptr<Session> &, std::string &error)
{
    error = "this platform is not implemented yet";
    return PF_ERR_UNSUPPORTED;
}
#  endif
pf_result can_decode_d3d11(void *, pf_codec, pf_chroma)
{
    return PF_ERR_UNSUPPORTED;
}
} // namespace pf
#endif

extern "C" {

pf_result pf_can_decode_d3d11(void *d3d11_device, pf_codec codec, pf_chroma chroma)
{
    if (d3d11_device == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    const auto codec_val = static_cast<int>(codec);
    if (codec_val != 0 && codec != PF_CODEC_H264 && codec != PF_CODEC_HEVC && codec != PF_CODEC_AV1) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    if (chroma != PF_CHROMA_420 && chroma != PF_CHROMA_444 && chroma != PF_CHROMA_444_STRICT) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return pf::can_decode_d3d11(d3d11_device, codec, chroma);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_create(const pf_session_config *config, pf_session **out_session)
{
    if (out_session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    *out_session = nullptr;

    if (config == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
#if defined(_WIN32)
    if (config->d3d11_device == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
#elif defined(__ANDROID__)
    if (config->loopback != 0) {
        return PF_ERR_UNSUPPORTED;
    }
#endif
    const bool is_loopback = (config->loopback != 0);
    const bool has_host = (config->host != nullptr && config->host[0] != '\0');
    const bool has_server = (config->server_address != nullptr && config->server_address[0] != '\0');
    const bool has_device_id = (config->device_id != nullptr && config->device_id[0] != '\0');
    if (!has_host && !(has_server && has_device_id)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    if (!is_loopback) {
        if (config->access_code == nullptr || !pf::net::is_valid_pairing_or_owner_secret(config->access_code)) {
            pf::log(PF_LOG_ERROR, "pf_session_create: access_code must be 8 alphanumeric chars or a valid owner_secret");
            return PF_ERR_INVALID_ARGUMENT;
        }
    } else if (config->access_code != nullptr && config->access_code[0] != '\0'
               && !pf::net::is_valid_pairing_or_owner_secret(config->access_code)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    if (config->device_id != nullptr && config->device_id[0] != '\0' && !pf::net::is_valid_device_id(config->device_id)) {
        pf::log(PF_LOG_ERROR, "pf_session_create: device_id must be 9..32 ASCII digits");
        return PF_ERR_INVALID_ARGUMENT;
    }
    if (config->cert_fingerprint != nullptr && config->cert_fingerprint[0] != '\0'
        && !pf::net::is_valid_cert_fingerprint(config->cert_fingerprint)) {
        pf::log(PF_LOG_ERROR, "pf_session_create: cert_fingerprint must be 64 hex characters");
        return PF_ERR_INVALID_ARGUMENT;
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
    if ((config->view_width == 0) != (config->view_height == 0)) {
        return PF_ERR_INVALID_ARGUMENT;
    }

    try {
        auto session = std::make_unique<pf_session>();
        std::string error;
        const pf_result result = pf::create_session(*config, session->impl, error);
        if (result != PF_OK) {
            pf::log(PF_LOG_ERROR, "pf_session_create: %s (%s)", pf_result_string(result), error.c_str());
            return result;
        }
        *out_session = session.release();
        return PF_OK;
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

void pf_session_destroy(pf_session *session)
{
    delete session;
}

pf_result pf_session_acquire_frame(pf_session *session, uint32_t timeout_ms, pf_frame *out_frame)
{
    if (session == nullptr || out_frame == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->acquire_frame(timeout_ms, *out_frame);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

const char *pf_session_last_error(pf_session *session)
{
    if (session == nullptr) {
        return "";
    }
    return session->impl->last_error().c_str();
}

pf_result pf_session_get_stats(pf_session *session, pf_session_stats *out_stats)
{
    if (session == nullptr || out_stats == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    *out_stats = {};
    out_stats->rtt_us = -1;
    session->impl->stats(*out_stats);
    return PF_OK;
}

pf_result pf_session_read_audio(pf_session *session, float *out_pcm, uint32_t max_frames, uint32_t *out_frames)
{
    if (out_frames != nullptr) {
        *out_frames = 0;
    }
    if (session == nullptr || out_frames == nullptr || (max_frames > 0 && out_pcm == nullptr)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    if (max_frames == 0) {
        return PF_OK;
    }
    try {
        return session->impl->read_audio(out_pcm, max_frames, *out_frames);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_poll_cursor(pf_session *session, uint64_t last_serial, pf_cursor_shape *out_cursor,
                                 uint8_t *out_rgba, size_t out_rgba_cap)
{
    if (session == nullptr || out_cursor == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->poll_cursor(last_serial, *out_cursor, out_rgba, out_rgba_cap);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_send_pointer_motion(pf_session *session, float x, float y)
{
    if (session == nullptr || !std::isfinite(x) || !std::isfinite(y)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    pf_input_event event{};
    event.type = PF_INPUT_POINTER_MOTION;
    event.x = x;
    event.y = y;
    try {
        return session->impl->send_input(event);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_send_pointer_relative(pf_session *session, float dx, float dy)
{
    if (session == nullptr || !std::isfinite(dx) || !std::isfinite(dy)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    pf_input_event event{};
    event.type = PF_INPUT_POINTER_RELATIVE;
    event.x = dx;
    event.y = dy;
    try {
        return session->impl->send_input(event);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_send_pointer_button(pf_session *session, pf_mouse_button button, uint32_t pressed)
{
    const auto raw = static_cast<uint32_t>(button);
    if (session == nullptr || raw < static_cast<uint32_t>(PF_MOUSE_BUTTON_LEFT)
        || raw > static_cast<uint32_t>(PF_MOUSE_BUTTON_X2)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    pf_input_event event{};
    event.type = PF_INPUT_POINTER_BUTTON;
    event.code = raw;
    event.pressed = pressed != 0 ? 1u : 0u;
    try {
        return session->impl->send_input(event);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_send_pointer_wheel(pf_session *session, float dx, float dy)
{
    if (session == nullptr || !std::isfinite(dx) || !std::isfinite(dy)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    pf_input_event event{};
    event.type = PF_INPUT_POINTER_WHEEL;
    event.x = dx;
    event.y = dy;
    try {
        return session->impl->send_input(event);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_send_key(pf_session *session, uint32_t hid_scancode, uint32_t pressed, uint32_t flags)
{
    if (session == nullptr || hid_scancode == 0 || hid_scancode > 0xFFFFu || (flags & ~PF_KEY_FLAG_REPEAT) != 0) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    pf_input_event event{};
    event.type = PF_INPUT_KEY;
    event.code = hid_scancode;
    event.pressed = pressed != 0 ? 1u : 0u;
    event.flags = flags;
    try {
        return session->impl->send_input(event);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_get_displays(pf_session *session, pf_display_info *out_displays, uint32_t max_displays,
                                  uint32_t *out_count, uint32_t *out_active_index)
{
    if (out_count != nullptr) {
        *out_count = 0;
    }
    if (out_active_index != nullptr) {
        *out_active_index = 0;
    }
    if (session == nullptr || out_count == nullptr || (max_displays > 0 && out_displays == nullptr)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        uint32_t active = 0;
        const pf_result rv = session->impl->get_displays(out_displays, max_displays, *out_count, active);
        if (out_active_index != nullptr) {
            *out_active_index = active;
        }
        return rv;
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_select_display(pf_session *session, uint32_t display_index)
{
    if (session == nullptr || display_index >= PF_MAX_DISPLAYS) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->select_display(display_index);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_select_format(pf_session *session, pf_codec codec, uint32_t chroma_444)
{
    if (session == nullptr
        || (codec != PF_CODEC_H264 && codec != PF_CODEC_HEVC && codec != PF_CODEC_AV1)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->select_format(codec, chroma_444 != 0);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_set_view_size(pf_session *session, uint32_t width, uint32_t height)
{
    if (session == nullptr || ((width == 0) != (height == 0))) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->set_view_size(width, height);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_set_bitrate(pf_session *session, uint32_t bitrate_kbps, uint32_t disable_abr)
{
    if (session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    if (bitrate_kbps != 0 && (bitrate_kbps < PF_MIN_BITRATE_KBPS || bitrate_kbps > PF_MAX_BITRATE_KBPS)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->set_bitrate(bitrate_kbps, disable_abr != 0);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_get_display_modes(pf_session *session, pf_display_mode *out_modes, uint32_t max_modes,
                                       uint32_t *out_count, uint32_t *out_modified, uint32_t *out_orig_width,
                                       uint32_t *out_orig_height)
{
    if (out_count != nullptr) {
        *out_count = 0;
    }
    if (out_modified != nullptr) {
        *out_modified = 0;
    }
    if (out_orig_width != nullptr) {
        *out_orig_width = 0;
    }
    if (out_orig_height != nullptr) {
        *out_orig_height = 0;
    }
    if (session == nullptr || out_count == nullptr || (max_modes > 0 && out_modes == nullptr)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        uint32_t modified = 0;
        uint32_t orig_w = 0;
        uint32_t orig_h = 0;
        const pf_result rv =
            session->impl->get_display_modes(out_modes, max_modes, *out_count, modified, orig_w, orig_h);
        if (out_modified != nullptr) {
            *out_modified = modified;
        }
        if (out_orig_width != nullptr) {
            *out_orig_width = orig_w;
        }
        if (out_orig_height != nullptr) {
            *out_orig_height = orig_h;
        }
        return rv;
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_set_display_mode(pf_session *session, uint32_t width, uint32_t height, uint32_t refresh_hz)
{
    if (session == nullptr || ((width == 0) != (height == 0))) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->set_display_mode(width, height, refresh_hz);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_unlock_remote(pf_session *session, pf_unlock_kind kind, const char *secret_utf8, size_t byte_len,
                                   uint32_t send_sas)
{
    if (session == nullptr || (kind != PF_UNLOCK_PASSWORD && kind != PF_UNLOCK_PIN)
        || byte_len > PF_MAX_UNLOCK_SECRET_BYTES || (byte_len > 0 && secret_utf8 == nullptr)
        || (byte_len == 0 && send_sas == 0)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->unlock_remote(kind, secret_utf8 != nullptr ? secret_utf8 : "", byte_len, send_sas != 0);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_send_clipboard_text(pf_session *session, const char *utf8_text, size_t byte_len)
{
    if (session == nullptr || (byte_len > 0 && utf8_text == nullptr) || byte_len > PF_MAX_CLIPBOARD_BYTES) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->send_clipboard_text(utf8_text != nullptr ? utf8_text : "", byte_len);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_set_native_window(pf_session *session, void *native_window)
{
    if (session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->set_native_window(native_window);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_poll_clipboard_text(pf_session *session, uint64_t last_serial, uint64_t *out_serial,
                                         char *out_utf8, size_t capacity, size_t *out_byte_len)
{
    if (session == nullptr || out_serial == nullptr || out_byte_len == nullptr
        || (out_utf8 == nullptr && capacity != 0)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->poll_clipboard_text(last_serial, *out_serial, out_utf8, capacity, *out_byte_len);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_set_privacy_screen(pf_session *session, uint32_t enabled)
{
    if (session == nullptr) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->set_privacy_screen(enabled != 0);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_send_dropped_paths(pf_session *session, const char *const *utf8_paths, uint32_t path_count)
{
    if (session == nullptr || utf8_paths == nullptr || path_count == 0) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        std::vector<std::string> paths;
        paths.reserve(path_count);
        for (uint32_t i = 0; i < path_count; ++i) {
            if (utf8_paths[i] != nullptr && utf8_paths[i][0] != '\0') {
                paths.emplace_back(utf8_paths[i]);
            }
        }
        if (paths.empty()) {
            return PF_ERR_INVALID_ARGUMENT;
        }
        return session->impl->send_dropped_paths(paths);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_agent_send(pf_session *session, uint32_t kind, const uint8_t *data, size_t size)
{
    if (session == nullptr || (data == nullptr && size != 0) || size > PF_AGENT_MAX_MESSAGE_BYTES) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->agent_send(kind, data, size);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

pf_result pf_session_agent_recv(pf_session *session, uint32_t *out_kind, uint8_t *out_buf, size_t capacity,
                                size_t *out_size)
{
    if (session == nullptr || out_kind == nullptr || out_size == nullptr || (out_buf == nullptr && capacity != 0)) {
        return PF_ERR_INVALID_ARGUMENT;
    }
    try {
        return session->impl->agent_recv(*out_kind, out_buf, capacity, *out_size);
    } catch (const std::bad_alloc &) {
        return PF_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return PF_ERR_INTERNAL;
    }
}

} // extern "C"
