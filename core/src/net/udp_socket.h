// 一个 UDP socket 的薄封装。媒体面和（以后的）QUIC 控制面共用同一个 socket。
// 现状：只有 Windows 实现（Winsock），只支持 IPv4。
#pragma once

#include "wan_protocol.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pf::net {

// 一个 IPv4 地址 + 端口，都是网络字节序。
struct Endpoint {
    uint32_t addr = 0;
    uint16_t port = 0;

    bool operator==(const Endpoint &other) const { return addr == other.addr && port == other.port; }
    bool operator!=(const Endpoint &other) const { return !(*this == other); }
    bool is_loopback() const; // 127.0.0.0/8
};

// Endpoint（网络字节序）与跨平台 WireEndpoint（高位优先整型）互转。
WireEndpoint endpoint_to_wire(const Endpoint &ep);
Endpoint wire_to_endpoint(const WireEndpoint &w);

// 枚举本机活动非回环 IPv4 地址作为局域网打洞候选（端口填本机 UDP socket 实际绑定端口）。
std::vector<WireEndpoint> enumerate_local_ipv4_candidates(uint16_t local_port_host_order);

std::string to_string(const Endpoint &endpoint); // "192.168.1.5:36880"

// 把 "主机" 或 "主机:端口" 解析成地址。主机可以是 IPv4 地址，也可以是能解析出 IPv4 地址的名字。
// 文本里没写端口时用 default_port。会阻塞（名字要查 DNS）。
bool resolve(const std::string &host, uint16_t default_port, Endpoint &out, std::string &error);

// 解析主机名对应的全部去重 IPv4 地址（多 A 记录用于双 WAN / ECMP 多出口 STUN 探测）。
bool resolve_all(const std::string &host, uint16_t default_port, std::vector<Endpoint> &out, std::string &error);

class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket &) = delete;
    UdpSocket &operator=(const UdpSocket &) = delete;

    // 绑定到 bind_ip:port。port 为 0 表示让系统挑一个，挑中的端口用 port() 取。
    // 可通过 set_buffer_sizes() 按角色/连接状态动态调整内核收发缓冲（默认 4 MiB RX / 4 MiB TX）。
    bool open(const char *bind_ip, uint16_t port, std::string &error);
    void set_buffer_sizes(int rcv_bytes, int snd_bytes);
    void close();
    uint16_t port() const { return port_; }
    Endpoint local_endpoint() const { return local_; }

    // send_to() 和 receive() 可以在不同的线程上同时调用；几个线程同时 send_to() 也可以。
    bool send_to(const Endpoint &to, const uint8_t *data, size_t size);

    // 零拷贝拼装 4 字节前缀（如 4B 中继头）+ 载荷并发送（底层用 WSASendTo scatter-gather，无需复制载荷）。
    bool send_to_prefix4(const Endpoint &to, const uint8_t prefix[4], const uint8_t *payload, size_t size);

    // 等最多 timeout_ms 毫秒。返回收到的字节数；超时返回 0；出错返回 -1。
    // from 不为空时填上这个包是谁发来的。
    int receive(uint8_t *buffer, size_t capacity, uint32_t timeout_ms, Endpoint *from = nullptr);

private:
    uintptr_t socket_ = ~static_cast<uintptr_t>(0); // INVALID_SOCKET
    uint16_t port_ = 0;
    Endpoint local_{};
};

} // namespace pf::net
