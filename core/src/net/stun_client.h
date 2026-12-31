// 轻量 RFC 5389 STUN 客户端（单 UDP 端口复用，RFC 9443 首字节 0x00..0x03 零冲突）。
//
// 作用：
//   - 当信令服务器位于 SNAT/容器/端口转发之后（导致 recvfrom 看到私有网关 IP 如 10.x），
//     或本机代理分流将信令服务器送入代理隧道时，直接通过与媒体/信令共用的同一 UdpSocket
//     探测真实直连公网反射地址（srflx），作为最高优先级的 P2P 打洞候选上报给信令服务器；
//   - DNS 解析在后台线程异步完成并带进程级缓存，绝不阻塞控制线程或会话启动；
//   - 支持 PF_STUN_SERVERS 环境变量覆盖（"off" 关闭，或逗号分隔的 "host:port" 列表用于测试/定制）。
#pragma once

#include "udp_socket.h"
#include "wan_protocol.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pf::net {

constexpr uint32_t kStunMagicCookie = 0x2112A442u;
constexpr size_t kStunHeaderSize = 20;

// RFC 9443 首字节分流：STUN 报文最高两位为 00（典型请求 0x00、响应 0x01），与 Playfast WAN (0x08..0x0E)、
// QUIC (64..127 / 192..255) 及媒体 AEAD (0xA0) 完全无重叠。
inline constexpr bool is_stun_packet_byte(uint8_t first)
{
    return first <= 0x03u;
}

// 构造 20 字节 RFC 5389 STUN Binding Request。
void build_stun_binding_request(const std::array<uint8_t, 12> &tx_id, uint8_t out[kStunHeaderSize]);

// 解析 RFC 5389 STUN Binding Success Response（优先 0x0020 XOR-MAPPED-ADDRESS，兼容 0x0001 MAPPED-ADDRESS）。
bool parse_stun_binding_response(const uint8_t *data, size_t size, const std::array<uint8_t, 12> &expected_tx_id,
                                 WireEndpoint &out_mapped);

// 单端口非阻塞 STUN 反射地址收集器（分别供 HostSignalingAgent 与 ClientWanConnector 复用共享 UdpSocket）。
class StunGatherer {
public:
    enum class Mode : uint8_t {
        host = 0,   // 长驻模式：启动即探测，此后每 25 秒静默刷新以跟踪公网 IP / NAT 端口变化
        client = 1, // 短促拨号模式：单次会话启动时并行快速探测（最多重传一次，百毫秒级收敛）
    };

    // server_is_loopback 为 true 且未显式设置 PF_STUN_SERVERS 时自动禁用公网 STUN，
    // 避免本地回环测试向公网发包或阻塞在 DNS。
    void init(Mode mode, bool server_is_loopback);

    bool enabled() const { return enabled_; }
    bool has_candidates() const { return !discovered_.empty(); }
    bool symmetric_nat_detected() const { return symmetric_nat_; }

    // 供客户端拨号阶段判断：是否已收到足够快的 STUN 结果可以立即发出 CONNECT_REQ。
    bool client_ready_to_dial(int64_t now_us) const;

    // 开始新一轮 STUN 探测（例如 ClientWanConnector::start_attempt）。
    void start_round(int64_t now_us, UdpSocket &socket);

    // 定期在事件循环调用，触发后台已解析 STUN 服务器的请求发送、重传与被控端周期刷新。
    void tick(int64_t now_us, UdpSocket &socket);

    // 拦截并消费来自已发出 STUN 请求目标的合法 Binding Response。
    // 若发现新地址或地址变更，out_changed 置为 true。
    bool on_datagram(const Endpoint &from, const uint8_t *data, size_t size, int64_t now_us, bool &out_changed);

    // 返回去重后的 STUN 公网反射候选（按优先顺序/最快响应排序，最多保留 4 个不同公网 IP 以覆盖多 WAN 出口）。
    const std::vector<WireEndpoint> &candidates() const { return discovered_; }

private:
    struct PendingProbe {
        Endpoint server_ep{};
        std::string label;
        bool is_loopback_server = false;
        std::array<uint8_t, 12> tx_id{};
        int64_t last_sent_us = 0;
        uint8_t attempts = 0;
        bool responded = false;
        WireEndpoint mapped{};
    };

    void sync_resolved_servers();
    void send_probe(PendingProbe &probe, int64_t now_us, UdpSocket &socket);
    bool record_mapped_endpoint(const PendingProbe &probe, const WireEndpoint &mapped);

    Mode mode_ = Mode::client;
    bool enabled_ = false;
    bool dns_pending_ = false;
    bool use_custom_servers_ = false;
    std::string custom_spec_;

    std::vector<PendingProbe> probes_;
    std::vector<WireEndpoint> discovered_;
    bool symmetric_nat_ = false;
    int64_t round_start_us_ = 0;
    int64_t first_reply_us_ = 0;
    int64_t next_refresh_us_ = 0;
};

} // namespace pf::net
