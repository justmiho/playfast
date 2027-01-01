#include "playfast/client_common.h"

#include "json_lite.h"
#include "utf8_util.h"

#include <string>
#include <string_view>

namespace pf::client {
namespace {

bool contains_ci(const std::string &haystack_lower, std::string_view needle_lower)
{
    return haystack_lower.find(needle_lower) != std::string::npos;
}

} // namespace

SessionFailureInfo classify_session_failure(const SessionFailureContext &ctx)
{
    const std::string d = to_lower_ascii(ctx.raw_detail);
    SessionFailureInfo info{};

    // 1. 正在被其他远控端控制（核心占线场景：直连 QUIC busy 或公网信令 busy）
    if (ctx.error_code == kSessionErrBusy || contains_ci(d, "is busy") || contains_ci(d, "serving another client")) {
        info.category = "busy";
        info.should_invalidate_saved_code = false;
        if (ctx.path_switching && !ctx.authenticated) {
            info.user_message =
                "切换连接方式失败：对方电脑正在被其他远控端控制，或旧连接尚未完全释放，请稍后再试（无需重新配对）。";
        } else {
            info.user_message =
                "连接失败：对方电脑正在被其他远控端控制（同一时间仅支持单个远控连接）。请先断开另一端的远控连接后再试，无需重新配对。";
        }
        return info;
    }

    // 2. 会话内切换连接通路（P2P <-> UDP 中继）失败且尚未重新认证（仅限网络/连接类错误，不吞掉认证失败等明确拒绝）
    if (ctx.path_switching && !ctx.authenticated
        && (ctx.error_code == kSessionErrConnection || ctx.error_code == 0)) {
        const std::string prefix = ctx.switching_to_relay ? "切换到 UDP 中继失败" : "切回 P2P 直连失败";
        if (contains_ci(d, "offline")) {
            info.category = "offline";
            info.user_message = prefix + "：对方设备当前已离线，请确认对方在线后重新连接。";
        } else if (contains_ci(d, "signaling server") && contains_ci(d, "did not respond")) {
            info.category = "signaling_timeout";
            info.user_message = prefix + "：信令服务器无响应，请检查网络或服务器配置后重试。";
        } else if (contains_ci(d, "timed out") || contains_ci(d, "no response")) {
            info.category = "handshake_timeout";
            info.user_message = prefix + "：连接握手超时，对方可能正忙或当前网络受限，请稍后重新连接。";
        } else {
            info.category = "path_switch_failed";
            info.user_message = prefix + "，请稍后重新连接。";
        }
        return info;
    }

    // 3. 认证与接入拒绝（区分限流、证书指纹变化、控制码不符、服务器密钥错、配对码错）
    if (ctx.error_code == kSessionErrAuth) {
        if (contains_ci(d, "too many failed") || contains_ci(d, "rate_limited") || contains_ci(d, "rate limited")) {
            info.category = "rate_limited";
            info.should_invalidate_saved_code = false;
            info.user_message = "连接被暂时限制：短时间内认证失败次数过多，请等待约 30 秒后再试。";
            return info;
        }
        if (contains_ci(d, "fingerprint mismatch") || contains_ci(d, "did not present a tls certificate")) {
            info.category = "cert_mismatch";
            info.should_invalidate_saved_code = !ctx.direct_ip;
            info.user_message =
                "认证失败：对方设备的安全证书指纹与历史记录不一致（可能重装了软件或重置了设备身份），请删除该设备记录后重新配对。";
            return info;
        }
        if (contains_ci(d, "device id mismatch") || contains_ci(d, "invalid device id")) {
            info.category = "device_id_mismatch";
            info.should_invalidate_saved_code = false;
            info.user_message = "认证失败：对方设备的控制码与预期不符，请核对对方当前的控制码是否正确。";
            return info;
        }
        if (contains_ci(d, "signaling rejected")) {
            info.category = "signaling_auth_failed";
            info.should_invalidate_saved_code = false;
            info.user_message = "信令服务器认证失败：请检查设置中的服务器密钥是否正确。";
            return info;
        }
        info.category = "auth_failed";
        info.should_invalidate_saved_code = !ctx.direct_ip;
        info.user_message = ctx.direct_ip
            ? "认证失败：配对码不正确，请确认伙伴的 IP 地址并重新输入当前的 8 位配对码。"
            : "认证失败：配对码不正确，请确认伙伴的控制码并重新输入当前的 8 位配对码。";
        return info;
    }

    // 4. 硬件编解码能力不兼容
    if (ctx.error_code == kSessionErrUnsupported || contains_ci(d, "no common hardware codec")
        || contains_ci(d, "unsupported codec")) {
        info.category = "unsupported_codec";
        info.should_invalidate_saved_code = false;
        if (contains_ci(d, "4:4:4") || contains_ci(d, "444") || contains_ci(d, "chroma")) {
            info.user_message =
                "连接失败：两端显卡没有共同支持的硬件 4:4:4 编解码格式，请切换为 4:2:0 或自动模式后重试。";
        } else {
            info.user_message =
                "连接失败：本机与对方电脑没有共同支持的纯硬件视频编解码格式（H.264 / HEVC / AV1），请检查显卡驱动或切换编码格式。";
        }
        return info;
    }

    // 5. 采集或硬件编解码设备异常
    if (ctx.error_code == kSessionErrDevice) {
        info.category = "host_device_error";
        info.should_invalidate_saved_code = false;
        info.user_message = ctx.authenticated
            ? "远程会话已中断：对方采集或本机硬件解码设备发生异常，请稍后重新连接。"
            : "连接失败：硬件编解码器或网络设备初始化失败，请检查显卡驱动后重试。";
        return info;
    }

    // 6. 找不到目标或地址解析失败
    if (ctx.error_code == kSessionErrNotFound) {
        info.category = "not_found";
        info.should_invalidate_saved_code = false;
        info.user_message = ctx.direct_ip
            ? "连接失败：无法解析目标 IP 或主机地址，请检查输入是否正确。"
            : "连接失败：找不到目标设备或服务器地址无法解析，请检查控制码与网络设置。";
        return info;
    }

    // 7. 参数非法（细分服务器密钥/地址格式错误与通用参数错误）
    if (ctx.error_code == kSessionErrInvalidArgument) {
        if (contains_ci(d, "server key")) {
            info.category = "invalid_server_key";
            info.should_invalidate_saved_code = false;
            info.user_message = "服务器密钥缺失或格式无效：请前往「设置 → 网络」核对（pfk_ 后应为 32 位字母或数字）。";
            return info;
        }
        if (contains_ci(d, "server address") || contains_ci(d, "server host") || contains_ci(d, "server port")) {
            info.category = "invalid_server_address";
            info.should_invalidate_saved_code = false;
            info.user_message = "服务器地址格式无效：请前往「设置 → 网络」检查地址与端口。";
            return info;
        }
        info.category = "invalid_argument";
        info.should_invalidate_saved_code = false;
        info.user_message = "连接参数不正确：请检查控制码/IP 地址、8 位配对码及服务器配置。";
        return info;
    }

    // 8. 通信 / 信令 / 握手 / 断连类错误（PF_ERR_CONNECTION 或未细分退出码）
    if (ctx.authenticated) {
        if (contains_ci(d, "disconnected by host")) {
            info.category = "host_disconnected";
            info.user_message = "远程会话已断开：对方主动断开了远程控制连接。";
        } else if (contains_ci(d, "stopped responding") || contains_ci(d, "timed out")) {
            info.category = "connection_lost";
            info.user_message = "远程会话已断开：与对方电脑的网络连接超时，请检查双方网络后重试。";
        } else {
            info.category = "connection_lost";
            info.user_message = "远程会话已断开：对方已关闭连接或网络发生中断。";
        }
        return info;
    }

    if (contains_ci(d, "offline")) {
        info.category = "offline";
        info.user_message = "连接失败：对方设备当前不在线（未启动 Playfast 或尚未连上信令服务器）。";
        return info;
    }
    if (contains_ci(d, "rate_limited") || contains_ci(d, "rate limited")) {
        info.category = "rate_limited";
        info.user_message = "连接失败：连接请求过于频繁，已被服务器暂时限流，请稍后再试。";
        return info;
    }
    if (contains_ci(d, "signaling server") && contains_ci(d, "did not respond")) {
        info.category = "signaling_timeout";
        info.user_message = "连接失败：信令服务器无响应，请检查本机网络以及设置中的服务器地址、端口和密钥。";
        return info;
    }
    if (contains_ci(d, "protocol version mismatch") || contains_ci(d, "bad_version")) {
        info.category = "protocol_mismatch";
        info.user_message = "连接失败：两端 Playfast 协议版本不兼容，请将两端更新至同一版本后重试。";
        return info;
    }
    if (contains_ci(d, "relay unbound") || contains_ci(d, "no direct or relay response")) {
        info.category = "handshake_timeout";
        info.user_message =
            "连接超时：对方未响应连接请求（可能正在被其他远控端控制、刚下线，或所在网络/防火墙拦截了 UDP），请确认后重试。";
        return info;
    }
    if (contains_ci(d, "timed out") || contains_ci(d, "no response from")) {
        info.category = "handshake_timeout";
        info.user_message = ctx.direct_ip
            ? "连接超时：未收到对方响应，请确认对方 IP 与端口正确、被控端已运行且防火墙已放行 UDP 端口。"
            : "连接超时：与对方建立加密通道失败（可能正被其他远控端控制、网络受限或防火墙拦截），请尝试稍后重试或切换中继。";
        return info;
    }
    if (contains_ci(d, "host closed") || contains_ci(d, "dropped by peer")) {
        info.category = "host_closed";
        info.user_message = "连接失败：对方在握手阶段关闭了连接，可能正忙或已退出，请稍后再试。";
        return info;
    }

    if (ctx.error_code == kSessionErrConnection || ctx.error_code == 0) {
        info.category = "connection_failed";
        info.user_message = ctx.direct_ip
            ? "未能连接对方设备：请确认伙伴的 IP 地址、端口和网络状态正确。"
            : "未能连接对方设备：请确认对方在线、控制码正确且未被其他远控端占用。";
        return info;
    }

    info.category = "internal";
    info.user_message = "连接失败（错误码 " + std::to_string(ctx.error_code) + "），请稍后重试。";
    return info;
}

std::string dump_session_failure_json(const SessionFailureInfo &info)
{
    pf::json::Value obj = pf::json::Value::make_object();
    obj.set("category", pf::json::Value(info.category));
    obj.set("userMessage", pf::json::Value(info.user_message));
    obj.set("shouldInvalidateSavedCode", pf::json::Value(info.should_invalidate_saved_code));
    return pf::json::dump(obj);
}

std::string format_input_block_message(bool blocked, uint32_t reason, uint32_t remaining_ms)
{
    if (!blocked || reason == kInputBlockNone) {
        return {};
    }
    switch (reason) {
    case kInputBlockLocalUser: {
        const uint32_t sec = (remaining_ms > 0u) ? ((remaining_ms + 999u) / 1000u) : 1u;
        return "被控端正在本地操作（" + std::to_string(sec) + "s 后恢复远控）";
    }
    case kInputBlockViewOnly:
        return "当前为仅观看模式（被控端未允许输入注入）";
    case kInputBlockElevated:
        return "前台为管理员窗口（Windows UIPI 拦截，需被控端启用 SYSTEM 服务）";
    case kInputBlockDesktopInaccessible:
        return "被控端处于锁屏或 UAC 安全桌面（需被控端启用 SYSTEM 服务）";
    default:
        return "远端暂时暂停接收输入";
    }
}

std::string compute_relay_status(bool has_server_config, bool signaling_online, bool timed_out)
{
    if (!has_server_config) {
        return "unconfigured";
    }
    if (signaling_online) {
        return "online";
    }
    if (timed_out) {
        return "unavailable";
    }
    return "connecting";
}

std::string compute_connection_stage(bool has_active_session, bool authenticated, bool frame_ready)
{
    if (!has_active_session) {
        return "idle";
    }
    if (frame_ready) {
        return "connected";
    }
    if (authenticated) {
        return "loading_frame";
    }
    return "connecting";
}

} // namespace pf::client
