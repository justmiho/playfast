// pf_session / pf_host 背后的实现接口。
//   - Session：控制端。实现是 win/stream_client.cpp 的 RemoteSession；本机回环是"进程里起一个 Host，
//     再用 RemoteSession 连它"。
//   - Host：被控端。实现是 win/stream_host.cpp 的 StreamHost。
#pragma once

#include "playfast/agent.h"

#include <memory>
#include <string>
#include <vector>

namespace pf {

class Session {
public:
    virtual ~Session() = default;
    virtual pf_result agent_send(uint32_t, const uint8_t *, size_t) { return PF_ERR_UNSUPPORTED; }
    virtual pf_result agent_recv(uint32_t &, uint8_t *, size_t, size_t &) { return PF_ERR_UNSUPPORTED; }
    virtual pf_result acquire_frame(uint32_t timeout_ms, pf_frame &frame) = 0;
    virtual pf_result read_audio(float *out_pcm, uint32_t max_frames, uint32_t &out_frames) = 0;
    virtual pf_result poll_cursor(uint64_t last_serial, pf_cursor_shape &out_cursor, uint8_t *out_rgba,
                                  size_t out_rgba_cap) = 0;
    virtual pf_result send_input(const pf_input_event &event) = 0;
    virtual pf_result get_displays(pf_display_info *out_displays, uint32_t max_displays, uint32_t &out_count,
                                   uint32_t &out_active_index) const = 0;
    virtual pf_result select_display(uint32_t display_index) = 0;
    virtual pf_result select_format(pf_codec codec, bool chroma_444) = 0;
    virtual pf_result set_view_size(uint32_t width, uint32_t height) = 0;
    virtual pf_result set_bitrate(uint32_t bitrate_kbps, bool disable_abr) = 0;
    virtual pf_result get_display_modes(pf_display_mode *out_modes, uint32_t max_modes, uint32_t &out_count,
                                        uint32_t &out_modified, uint32_t &out_orig_width,
                                        uint32_t &out_orig_height) const = 0;
    virtual pf_result set_display_mode(uint32_t width, uint32_t height, uint32_t refresh_hz) = 0;
    virtual pf_result unlock_remote(pf_unlock_kind kind, const char *secret_utf8, size_t byte_len, bool send_sas) = 0;
    virtual pf_result send_clipboard_text(const char *utf8_text, size_t byte_len) = 0;
    virtual pf_result set_native_window(void *native_window)
    {
        (void)native_window;
        return PF_ERR_UNSUPPORTED;
    }
    virtual pf_result poll_clipboard_text(uint64_t last_serial, uint64_t &out_serial, char *out_utf8, size_t capacity,
                                          size_t &out_byte_len)
    {
        (void)last_serial;
        (void)out_utf8;
        (void)capacity;
        out_serial = 0;
        out_byte_len = 0;
        return PF_NO_FRAME;
    }
    virtual pf_result set_privacy_screen(bool enabled)
    {
        (void)enabled;
        return PF_ERR_UNSUPPORTED;
    }
    virtual pf_result send_dropped_paths(const std::vector<std::string> &utf8_paths)
    {
        (void)utf8_paths;
        return PF_ERR_UNSUPPORTED;
    }
    virtual void stats(pf_session_stats &out) const = 0;
    virtual const std::string &last_error() const = 0;
};

class Host {
public:
    virtual ~Host() = default;
    // 出了恢复不了的错时返回 PF_ERR_DEVICE，并把说明放进 error。
    virtual pf_result status(pf_host_status &out, std::string &error) const = 0;
    virtual pf_result disconnect_client() = 0;
};

// config.loopback 决定是连远端还是本机回环。
pf_result create_session(const pf_session_config &config, std::unique_ptr<Session> &session, std::string &error);

// ephemeral_port：config.port 为 0 时让系统挑一个端口，而不是用 PF_DEFAULT_PORT（本机回环用）。
pf_result create_host(const pf_host_config &config, bool ephemeral_port, std::unique_ptr<Host> &host,
                      std::string &error);

pf_result get_capture_output(uint32_t index, pf_output_info &info);
pf_result can_decode_d3d11(void *d3d11_device, pf_codec codec, pf_chroma chroma);
int64_t clock_now_us();

} // namespace pf
