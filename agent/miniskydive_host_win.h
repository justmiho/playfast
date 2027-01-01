#pragma once

#include "agent_tunnel.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace pf::agent {

struct MiniSkydivePaths {
    std::wstring python_exe;
    std::wstring bridge_script;
    std::wstring upstream_src;
    std::wstring voice_pack_dir; // optional separate offline voice data pack
    bool valid() const noexcept { return !python_exe.empty() && !bridge_script.empty() && !upstream_src.empty(); }
};

// Locate Python, integrations/miniskydive/host_bridge.py, and unmodified upstream third_party/miniskydive/src.
MiniSkydivePaths locate_miniskydive_runtime();

// Manages the on-demand upstream MiniSkydive child process on the controlled Windows host.
// Communicates solely over anonymous stdin/stdout binary pipes:
//   - No TCP port exposed on the network
//   - API key / URL never passed on argv or written to disk
//   - Process killed cleanly on disconnect (wiping in-memory credentials)
class MiniSkydiveHostProcess final {
public:
    using OnMessage = std::function<void(uint8_t kind, std::vector<uint8_t> payload)>;

    explicit MiniSkydiveHostProcess(OnMessage on_message);
    ~MiniSkydiveHostProcess();

    MiniSkydiveHostProcess(const MiniSkydiveHostProcess &) = delete;
    MiniSkydiveHostProcess &operator=(const MiniSkydiveHostProcess &) = delete;

    bool is_available() const;
    bool is_running() const;

    // Sends a framed message to the MiniSkydive process, starting it lazily on first use.
    bool send(uint8_t kind, std::span<const uint8_t> payload);

    // Syncs the currently captured Playfast display device (e.g. "\\\\.\\DISPLAY25").
    void set_active_display(const std::string &device_name);

    // Controls whether host-proxied SendInput requests from the MiniSkydive child are permitted.
    void set_input_injection_allowed(bool allowed);

    // Enables OS-level self-protection so local desktop MiniSkydive can never click, focus,
    // type into, or otherwise touch any window belonging to Playfast itself.
    void set_protect_playfast_self(bool protect);

    // Cleanly stops the child process (closing stdin first so it wipes in-memory keys and exits).
    void stop();

private:
    bool ensure_started_locked();
    void stop_locked();
    bool write_frame_locked(uint8_t kind, std::span<const uint8_t> payload);
    void handle_host_input_inject(std::span<const uint8_t> payload);
    void record_held_input_locked(const HostInputBatch &batch, uint32_t sent_count);
    void release_all_held_inputs();
    void reader_loop(void *stdout_read_handle);

    OnMessage on_message_;
    mutable MiniSkydivePaths paths_;
    mutable std::mutex mutex_;
    std::mutex held_input_mutex_;
    uint32_t held_mouse_mask_ = 0; // bit0=L, bit1=R, bit2=M, bit3=X1, bit4=X2
    std::array<uint8_t, 256> held_vks_{}; // bit0=held, bit1=KEYEVENTF_EXTENDEDKEY
    void *stdin_write_ = nullptr;
    bool stdin_overlapped_ = false;
    std::atomic<void *> stdin_abort_event_{nullptr};
    void *stdin_write_event_ = nullptr;
    void *process_handle_ = nullptr;
    std::thread reader_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> input_injection_allowed_{true};
    std::atomic<bool> protect_playfast_self_{false};
    std::atomic<bool> host_input_proxy_active_{false};
    std::string active_display_;
};

} // namespace pf::agent
