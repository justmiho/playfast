// playfast host：被控端角色模块。
//
// 用法：playfast host [--bind <本机地址>] [--port <端口>] [--allow <控制端地址>]
//                     [--output <n>] [--codec auto|h264|hevc|av1] [--chroma 420|444|444-strict]
//                     [--bitrate <kbps>] [--min-bitrate <kbps>] [--no-abr]
//                     [--server <主机[:端口]>] [--server-key <密钥> | --server-key-stdin]
//                     [--id <设备ID>] [--code <8位校验码>] [--data-dir <目录>]
//                     [--duration <秒>] [--no-inject] [--no-audio] [--audio-bitrate <kbps>]
//                     [--parent-stdin] [--ipc-status]
//
//   --bind          在哪个本机地址上听。默认 127.0.0.1，只有本机连得上。
//                   要让别的机器连：填这台机器在局域网里的 IPv4 地址，或者 0.0.0.0（所有网卡）。
//   --allow         只接受从这个 IPv4 地址来的控制端。
//   --codec         默认 auto，按两端硬件能力交集自动协商（AV1 > HEVC > H.264），绝不退回软编。
//   --chroma        色度抽样偏好：420（默认）、444（双方硬件支持时优先 4:4:4，否则自动回退硬件 4:2:0）、
//                   444-strict（严格要求双方硬件 4:4:4）。--444 等价于 --chroma 444。
//   --id            可选覆盖本次运行的设备 ID（9..32 位纯数字）；省略则使用持久身份。
//   --code          可选覆盖本次运行的 8 位数字/英文校验码；省略则使用持久身份。
//   --data-dir      持久身份目录；省略则使用本机默认目录。
//   --no-inject      禁用操作系统级键鼠输入注入（仅观看模式 / 自动化测试用）。
//   --local-hold     被控端检测到本机物理键鼠输入后暂停远端输入的时长（毫秒，默认 5000；0 表示关闭）。
//   --no-audio       禁用本机系统音频采集与传输（默认开启 WASAPI Loopback + Opus 128 kbps）。
//   --no-clipboard   禁用双向文本剪贴板同步（默认开启）。
//   --follow-desktop 自动跟随当前活动输入桌面（仅在 SYSTEM 服务 Worker 等高权限上下文下使用）。
//   --audio-bitrate  指定 Opus 音频码率（24..320 kbps，默认 128）。
//   --parent-stdin  监听父进程 stdin 管道，收到 "quit" 或管道关闭（EOF）时优雅退出（跨平台防孤儿）。
//   --ipc-status    向 stdout 输出单行结构化状态（READY / STATUS / ERROR），供主界面实时展示。
//
// 控制面走 QUIC（TLS 1.3 + 通道绑定 SPAKE2 认证 + 硬件能力协商），与自研 UDP 媒体面共用同一端口。
// 独立在终端运行时按 Ctrl+C 退出。

#include "playfast/builtin_server.h"
#include "playfast/core.h"
#include "../launcher/credential_input.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

#if defined(_WIN32)
#  if defined(PF_HOST_BUILDING)
#    define PF_HOST_API __declspec(dllexport)
#  else
#    define PF_HOST_API __declspec(dllimport)
#  endif
#else
#  define PF_HOST_API __attribute__((visibility("default")))
#endif

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int)
{
    g_stop.store(true);
}

void watch_parent_stdin()
{
    char line[128];
    while (std::fgets(line, sizeof(line), stdin) != nullptr) {
        if (std::strncmp(line, "quit", 4) == 0 || std::strncmp(line, "stop", 4) == 0) {
            break;
        }
    }
    g_stop.store(true);
}

bool parse_number(const char *text, unsigned long max, uint32_t &out)
{
    char *end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0' || value > max) {
        return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

const char *codec_label(pf_codec codec)
{
    switch (codec) {
    case PF_CODEC_H264:
        return "H.264";
    case PF_CODEC_HEVC:
        return "HEVC";
    case PF_CODEC_AV1:
        return "AV1";
    }
    return "none";
}

void usage()
{
    std::fprintf(stderr,
                 "usage: playfast host [--bind <local address>] [--port <port>] [--allow <client address>]\n"
                 "                     [--output <n>] [--codec auto|h264|hevc|av1] [--chroma 420|444|444-strict|--444]\n"
                 "                     [--bitrate <kbps>] [--min-bitrate <kbps>] [--no-abr]\n"
                 "                     [--server <host[:port]>] [--server-key <pfk_...> | --server-key-stdin]\n"
                 "                     [--id <9..32 digits>] [--code <8 alnum>] [--data-dir <dir>]\n"
                 "                     [--duration <seconds>] [--no-inject] [--local-hold <ms>]\n"
                 "                     [--no-audio] [--no-clipboard] [--follow-desktop]\n"
                 "                     [--audio-bitrate <kbps>] [--parent-stdin] [--ipc-status]\n");
}

const char *conn_mode_label(pf_connection_mode mode)
{
    switch (mode) {
    case PF_CONN_DIRECT:
        return "direct";
    case PF_CONN_RELAY:
        return "relay";
    case PF_CONN_NONE:
    default:
        return "none";
    }
}

void emit_ipc_status(const pf_host_status &status, double fps, double kbps, bool inject_enabled, bool audio_enabled,
                     bool clipboard_enabled)
{
    const char *peer = (status.client_connected != 0 && status.client_address[0] != '\0') ? status.client_address : "-";
    const char *chroma = status.negotiated_chroma_444 != 0 ? "444" : "420";
    std::fprintf(stdout,
                 "STATUS connected=%u peer=%s codec=%s chroma=%s fps=%.1f kbps=%.0f inject=%u audio=%u clipboard=%u "
                 "disp=%u/%u inputs=%llu local_block=%u local_rem_ms=%u suppressed=%llu sig=%u mode=%s "
                 "target_kbps=%u id=%s\n",
                 status.client_connected != 0 ? 1u : 0u, peer, codec_label(status.negotiated_codec), chroma, fps, kbps,
                 inject_enabled ? 1u : 0u, audio_enabled ? 1u : 0u, clipboard_enabled ? 1u : 0u,
                 status.active_display_index + 1u, status.display_count,
                 static_cast<unsigned long long>(status.input_events_received),
                 status.local_input_blocked != 0 ? 1u : 0u, status.local_input_remaining_ms,
                 static_cast<unsigned long long>(status.input_events_suppressed),
                 status.signaling_online != 0 ? 1u : 0u, conn_mode_label(status.connection_mode),
                 status.target_bitrate_kbps, status.device_id);
    std::fflush(stdout);
}

} // namespace

extern "C" PF_HOST_API int pf_run_host(int argc, char *argv[])
{
    g_stop.store(false);

    pf_host_config config{};
    config.inject_input = 1u; // 默认允许远端键鼠输入注入；--no-inject 可切换为仅观看模式。
    config.enable_audio = 1u; // 默认开启本机系统音频传输；--no-audio 可禁用。

    std::string bind_address;
    std::string allow_address;
    std::string device_id;
    std::string access_code;
    std::string data_dir;
    std::string server_address;
    std::string server_key;
    uint32_t duration_s = 0;
    bool parent_stdin = false;
    bool server_key_stdin = false;
    bool use_builtin_server = false;
    bool ipc_status = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            usage();
            return 0;
        }
        if (arg == "--no-inject") {
            config.inject_input = 0u;
            continue;
        }
        if (arg == "--no-audio") {
            config.enable_audio = 0u;
            continue;
        }
        if (arg == "--no-clipboard") {
            config.disable_clipboard = 1u;
            continue;
        }
        if (arg == "--follow-desktop") {
            config.follow_input_desktop = 1u;
            continue;
        }
        if (arg == "--parent-stdin") {
            parent_stdin = true;
            continue;
        }
        if (arg == "--server-key-stdin") {
            server_key_stdin = true;
            continue;
        }
        if (arg == "--builtin-server") {
            use_builtin_server = true;
            continue;
        }
        if (arg == "--ipc-status") {
            ipc_status = true;
            continue;
        }
        if (arg == "--444") {
            config.chroma = PF_CHROMA_444;
            continue;
        }
        if (arg == "--no-abr") {
            config.disable_abr = 1u;
            continue;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "unknown or incomplete argument: %s\n", argv[i]);
            usage();
            return 2;
        }
        const char *value = argv[++i];
        bool ok = true;
        uint32_t number = 0;
        if (arg == "--bind") {
            bind_address = value;
        } else if (arg == "--allow") {
            allow_address = value;
        } else if (arg == "--id") {
            device_id = value;
        } else if (arg == "--code") {
            access_code = value;
        } else if (arg == "--data-dir") {
            data_dir = value;
        } else if (arg == "--server") {
            server_address = value;
        } else if (arg == "--server-key") {
            server_key = value;
        } else if (arg == "--min-bitrate") {
            ok = parse_number(value, 500000, config.min_bitrate_kbps);
        } else if (arg == "--port") {
            ok = parse_number(value, 65535, number) && number != 0;
            config.port = static_cast<uint16_t>(number);
        } else if (arg == "--output") {
            ok = parse_number(value, 64, config.capture_output);
        } else if (arg == "--bitrate") {
            ok = parse_number(value, 500000, config.bitrate_kbps);
        } else if (arg == "--local-hold") {
            ok = parse_number(value, 60000, number);
            if (ok) {
                if (number == 0) {
                    config.disable_local_input_hold = 1u;
                    config.local_input_hold_ms = 0u;
                } else {
                    config.disable_local_input_hold = 0u;
                    config.local_input_hold_ms = number;
                }
            }
        } else if (arg == "--audio-bitrate") {
            ok = parse_number(value, 320, config.audio_bitrate_kbps) && config.audio_bitrate_kbps >= 24;
        } else if (arg == "--duration") {
            ok = parse_number(value, 86400, duration_s);
        } else if (arg == "--codec") {
            const std::string_view codec = value;
            if (codec == "auto") {
                config.codec = static_cast<pf_codec>(0);
            } else if (codec == "h264") {
                config.codec = PF_CODEC_H264;
            } else if (codec == "hevc") {
                config.codec = PF_CODEC_HEVC;
            } else if (codec == "av1") {
                config.codec = PF_CODEC_AV1;
            } else {
                ok = false;
            }
        } else if (arg == "--chroma") {
            const std::string_view ch = value;
            if (ch == "420" || ch == "4:2:0") {
                config.chroma = PF_CHROMA_420;
            } else if (ch == "444" || ch == "4:4:4") {
                config.chroma = PF_CHROMA_444;
            } else if (ch == "444-strict" || ch == "4:4:4-strict") {
                config.chroma = PF_CHROMA_444_STRICT;
            } else {
                ok = false;
            }
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i - 1]);
            usage();
            return 2;
        }
        if (!ok) {
            std::fprintf(stderr, "invalid value for %s: %s\n", argv[i - 1], value);
            return 2;
        }
    }

    if (use_builtin_server) {
        if (!server_address.empty() || !server_key.empty() || server_key_stdin) {
            std::fprintf(stderr, "--builtin-server cannot be combined with --server or --server-key\n");
            return 2;
        }
        if (!pf::has_builtin_server()) {
            std::fprintf(stderr, "this build has no built-in server configured\n");
            return 2;
        }
        server_address.assign(pf::builtin_server_address());
        server_key.assign(pf::builtin_server_key());
    }
    if (server_key_stdin && (server_address.empty() || server_address.find('@') != std::string::npos
                             || !pf::read_server_key(server_key))) {
        std::fprintf(stderr, "invalid or missing server key on stdin\n");
        return 2;
    }
    config.bind_address = bind_address.empty() ? nullptr : bind_address.c_str();
    config.allow_address = allow_address.empty() ? nullptr : allow_address.c_str();
    config.device_id = device_id.empty() ? nullptr : device_id.c_str();
    config.access_code = access_code.empty() ? nullptr : access_code.c_str();
    config.data_dir = data_dir.empty() ? nullptr : data_dir.c_str();
    config.server_address = server_address.empty() ? nullptr : server_address.c_str();
    config.server_key = server_key.empty() ? nullptr : server_key.c_str();

    if (parent_stdin) {
        // 守护线程不访问任何栈局部变量，仅修改全局原子 g_stop；进程退出时由 OS 回收。
        std::thread(watch_parent_stdin).detach();
    }

    // 日志走 core 默认的出口（stderr）。
    pf_host *host = nullptr;
    char startup_error[512]{};
    const pf_result created = pf_host_create_with_error(&config, &host, startup_error, sizeof(startup_error));
    if (created != PF_OK) {
        startup_error[std::strcspn(startup_error, "\r\n")] = '\0';
        const char *reason = startup_error[0] ? startup_error : pf_result_string(created);
        std::fprintf(stderr, "playfast host: cannot start: %s\n", reason);
        std::fflush(stderr);
        if (ipc_status) {
            std::fprintf(stdout, "ERROR %d %s\n", static_cast<int>(created), reason);
            std::fflush(stdout);
        }
        return 1;
    }

    const bool inject_enabled = config.inject_input != 0;
    const bool audio_enabled = config.enable_audio != 0;
    const bool clipboard_enabled = config.disable_clipboard == 0;
    pf_host_status initial{};
    if (pf_host_get_status(host, &initial) == PF_OK) {
        std::fprintf(stderr,
                     "[playfast host] ready on UDP port %u (inject=%s, audio=%s, clipboard=%s, displays=%u)\n"
                     "[playfast host] device ID:        %s\n"
                     "[playfast host] access code:      %s\n"
                     "[playfast host] cert fingerprint: %s\n",
                     initial.port, inject_enabled ? "on" : "off", audio_enabled ? "on" : "off",
                     clipboard_enabled ? "on" : "off", initial.display_count, initial.device_id,
                     initial.access_code, initial.cert_fingerprint);
        std::fflush(stderr);
        if (ipc_status) {
            std::fprintf(stdout,
                         "READY port=%u id=%s code=%s fp=%s inject=%u audio=%u clipboard=%u disp=%u/%u sig=%u\n",
                         initial.port, initial.device_id, initial.access_code, initial.cert_fingerprint,
                         inject_enabled ? 1u : 0u, audio_enabled ? 1u : 0u, clipboard_enabled ? 1u : 0u,
                         initial.active_display_index + 1u, initial.display_count,
                         initial.signaling_online != 0 ? 1u : 0u);
            std::fflush(stdout);
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#ifdef SIGBREAK
    std::signal(SIGBREAK, on_signal);
#endif

    using Clock = std::chrono::steady_clock;
    const Clock::time_point start = Clock::now();
    Clock::time_point last_print = start;
    pf_host_status previous = initial;
    bool was_connected = initial.client_connected != 0;
    bool was_signaling_online = initial.signaling_online != 0;
    std::string last_device_id = initial.device_id;
    bool was_local_blocked = false;
    uint32_t last_blocked_sec = 0;
    double last_fps = 0.0;
    double last_kbps = 0.0;
    int exit_code = 0;

    while (!g_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const Clock::time_point now = Clock::now();

        pf_host_status status{};
        const pf_result result = pf_host_get_status(host, &status);
        if (result != PF_OK) {
            const char *reason = pf_result_string(result);
            const char *detail = pf_host_last_error(host);
            std::fprintf(stderr, "playfast host: stopped: %s (%s)\n", reason, detail);
            std::fflush(stderr);
            if (ipc_status) {
                std::fprintf(stdout, "ERROR %d %s: %s\n", static_cast<int>(result), reason, detail);
                std::fflush(stdout);
            }
            exit_code = 1;
            break;
        }

        const bool connected_now = status.client_connected != 0;
        const bool signaling_now = status.signaling_online != 0;
        const bool id_changed = (last_device_id != status.device_id);
        const bool blocked_now = connected_now && status.local_input_blocked != 0;
        const uint32_t blocked_sec_now = blocked_now ? ((status.local_input_remaining_ms + 999u) / 1000u) : 0u;
        const double seconds = std::chrono::duration<double>(now - last_print).count();

        // 连接状态、信令在线态或设备 ID 切换时立即向主界面上报，避免空闲态 UI 感知不到上线或 ID 重分配。
        if (ipc_status && (connected_now != was_connected || signaling_now != was_signaling_online || id_changed)) {
            if (connected_now != was_connected) {
                last_fps = 0.0;
                last_kbps = 0.0;
            }
            emit_ipc_status(status, last_fps, last_kbps, inject_enabled, audio_enabled, clipboard_enabled);
            was_connected = connected_now;
            was_signaling_online = signaling_now;
            last_device_id = status.device_id;
            was_local_blocked = blocked_now;
            last_blocked_sec = blocked_sec_now;
            previous = status;
            last_print = now;
        } else if (seconds >= 1.0) {
            const double fps = static_cast<double>(status.frames_sent - previous.frames_sent) / seconds;
            const double kbps = static_cast<double>(status.bytes_sent - previous.bytes_sent) * 8.0 / 1000.0 / seconds;
            last_fps = fps;
            last_kbps = kbps;
            if (connected_now) {
                std::fprintf(stderr,
                             "[playfast host] %s (%s%s): %.1f fps, %.0f kbps, FEC %u%%, %llu keyframe(s) so far\n",
                             status.client_address, codec_label(status.negotiated_codec),
                             status.negotiated_chroma_444 != 0 ? " 4:4:4" : "", fps, kbps, status.fec_percent,
                             static_cast<unsigned long long>(status.keyframes_sent));
                std::fflush(stderr);
                if (ipc_status) {
                    emit_ipc_status(status, fps, kbps, inject_enabled, audio_enabled, clipboard_enabled);
                }
            }
            was_local_blocked = blocked_now;
            last_blocked_sec = blocked_sec_now;
            previous = status;
            last_print = now;
        } else if (ipc_status && connected_now
                   && (blocked_now != was_local_blocked || (blocked_now && blocked_sec_now != last_blocked_sec))) {
            // 本地键鼠优先抢占进入/倒计时跳秒/恢复时立刻上报，主界面零延迟刷新。
            emit_ipc_status(status, last_fps, last_kbps, inject_enabled, audio_enabled, clipboard_enabled);
            was_local_blocked = blocked_now;
            last_blocked_sec = blocked_sec_now;
        }

        if (duration_s != 0 && now - start >= std::chrono::seconds(duration_s)) {
            break;
        }
    }

    pf_host_status final_status{};
    pf_host_get_status(host, &final_status);
    std::fprintf(stderr,
                 "[playfast host] exiting: %llu frames, %llu keyframes, %llu FEC datagrams, "
                 "%llu datagrams retransmitted, %llu audio frames, %llu cursor updates, "
                 "%llu/%llu clipboard tx/rx, %llu local preemption(s) (%llu suppressed), %llu client connection(s)\n",
                 static_cast<unsigned long long>(final_status.frames_sent),
                 static_cast<unsigned long long>(final_status.keyframes_sent),
                 static_cast<unsigned long long>(final_status.fec_packets_sent),
                 static_cast<unsigned long long>(final_status.packets_retransmitted),
                 static_cast<unsigned long long>(final_status.audio_frames_sent),
                 static_cast<unsigned long long>(final_status.cursor_updates_sent),
                 static_cast<unsigned long long>(final_status.clipboard_sent),
                 static_cast<unsigned long long>(final_status.clipboard_received),
                 static_cast<unsigned long long>(final_status.local_input_preemptions),
                 static_cast<unsigned long long>(final_status.input_events_suppressed),
                 static_cast<unsigned long long>(final_status.clients_accepted));
    std::fflush(stderr);
    pf_host_destroy(host);
    return exit_code;
}
