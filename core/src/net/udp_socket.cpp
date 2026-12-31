#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <mstcpip.h>

#include "udp_socket.h"
#include "bind_error.h"

#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <initializer_list>
#include <mutex>
#include <vector>

namespace pf::net {

namespace {

constexpr int kSocketBufferBytes = 4 << 20;

// 这个控制码在 mstcpip.h 里，但工程定义了 WIN32_LEAN_AND_MEAN 之类的宏时不一定露出来。
// 值是 _WSAIOW(IOC_VENDOR, 12)。
#ifndef SIO_UDP_CONNRESET
#  define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

bool ensure_winsock(std::string &error)
{
    static std::once_flag once;
    static int result = 0;
    std::call_once(once, [] {
        WSADATA data{};
        result = WSAStartup(MAKEWORD(2, 2), &data);
    });
    if (result != 0) {
        error = "WSAStartup failed: " + std::to_string(result);
        return false;
    }
    return true;
}

std::string wsa_error(const char *what)
{
    return std::string(what) + " failed: WSA error " + std::to_string(WSAGetLastError());
}

} // namespace

UdpSocket::~UdpSocket()
{
    close();
}

void UdpSocket::set_buffer_sizes(int rcv_bytes, int snd_bytes)
{
    if (socket_ == INVALID_SOCKET) {
        return;
    }
    if (rcv_bytes > 0) {
        setsockopt(socket_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&rcv_bytes), sizeof(rcv_bytes));
    }
    if (snd_bytes > 0) {
        setsockopt(socket_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&snd_bytes), sizeof(snd_bytes));
    }
}

void UdpSocket::close()
{
    if (socket_ != INVALID_SOCKET) {
        closesocket(socket_);
        socket_ = INVALID_SOCKET;
    }
    port_ = 0;
    local_ = {};
}

bool UdpSocket::open(const char *bind_ip, uint16_t port, std::string &error)
{
    close();
    if (!ensure_winsock(error)) {
        return false;
    }
    socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_ == INVALID_SOCKET) {
        error = wsa_error("socket");
        return false;
    }

    setsockopt(socket_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&kSocketBufferBytes),
               sizeof(kSocketBufferBytes));
    setsockopt(socket_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&kSocketBufferBytes),
               sizeof(kSocketBufferBytes));

    // Windows 的怪脾气：往一个没人听的端口发 UDP，伙伴的回的 ICMP "端口不可达" 会让之后的
    // recvfrom 报 WSAECONNRESET。关掉它，对端暂时不在不该影响我们收包。
    BOOL report_reset = FALSE;
    DWORD returned = 0;
    WSAIoctl(socket_, SIO_UDP_CONNRESET, &report_reset, sizeof(report_reset), nullptr, 0, &returned, nullptr,
             nullptr);

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (inet_pton(AF_INET, bind_ip, &address.sin_addr) != 1) {
        error = std::string("not an IPv4 address: ") + bind_ip;
        close();
        return false;
    }
    if (bind(socket_, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0) {
        const int code = WSAGetLastError();
        error = bind_error(bind_ip, port, code);
        close();
        return false;
    }

    sockaddr_in bound{};
    int length = sizeof(bound);
    if (getsockname(socket_, reinterpret_cast<sockaddr *>(&bound), &length) != 0) {
        error = wsa_error("getsockname");
        close();
        return false;
    }
    port_ = ntohs(bound.sin_port);
    local_.addr = bound.sin_addr.s_addr;
    local_.port = bound.sin_port;
    return true;
}

bool UdpSocket::send_to(const Endpoint &to, const uint8_t *data, size_t size)
{
    if (socket_ == INVALID_SOCKET) {
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = to.addr;
    address.sin_port = to.port;
    const int sent = sendto(socket_, reinterpret_cast<const char *>(data), static_cast<int>(size), 0,
                            reinterpret_cast<const sockaddr *>(&address), sizeof(address));
    return sent == static_cast<int>(size);
}

bool UdpSocket::send_to_prefix4(const Endpoint &to, const uint8_t prefix[4], const uint8_t *payload, size_t size)
{
    if (socket_ == INVALID_SOCKET || prefix == nullptr || (size > 0 && payload == nullptr)) {
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = to.addr;
    address.sin_port = to.port;

    WSABUF bufs[2];
    bufs[0].buf = const_cast<char *>(reinterpret_cast<const char *>(prefix));
    bufs[0].len = 4;
    bufs[1].buf = const_cast<char *>(reinterpret_cast<const char *>(payload));
    bufs[1].len = static_cast<ULONG>(size);
    DWORD sent = 0;
    const int rc = WSASendTo(socket_, bufs, size > 0 ? 2u : 1u, &sent, 0,
                             reinterpret_cast<const sockaddr *>(&address), sizeof(address), nullptr, nullptr);
    return rc == 0 && sent == static_cast<DWORD>(size + 4);
}

int UdpSocket::receive(uint8_t *buffer, size_t capacity, uint32_t timeout_ms, Endpoint *from)
{
    if (socket_ == INVALID_SOCKET) {
        return -1;
    }
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(socket_, &readable);
    timeval timeout{};
    timeout.tv_sec = static_cast<long>(timeout_ms / 1000);
    timeout.tv_usec = static_cast<long>(timeout_ms % 1000) * 1000;
    const int ready = select(0, &readable, nullptr, nullptr, &timeout);
    if (ready == 0) {
        return 0;
    }
    if (ready < 0) {
        return -1;
    }
    sockaddr_in source{};
    int source_length = sizeof(source);
    const int received = recvfrom(socket_, reinterpret_cast<char *>(buffer), static_cast<int>(capacity), 0,
                                  reinterpret_cast<sockaddr *>(&source), &source_length);
    if (received < 0) {
        const int wsa = WSAGetLastError();
        // 数据报超长或向不可达候选地址（如 P2P 打洞探测的异网段局域网/虚拟网卡 IP）发包触发的
        // ICMP 端口/主机/网络不可达错误均属于单包瞬态错误，绝不能令共用 UDP socket 致命退出。
        if (wsa == WSAEMSGSIZE || wsa == WSAECONNRESET || wsa == WSAENETRESET || wsa == WSAEHOSTUNREACH
            || wsa == WSAENETUNREACH || wsa == WSAECONNABORTED || wsa == WSAEWOULDBLOCK || wsa == WSAEINTR) {
            return 0;
        }
        return -1;
    }
    if (from != nullptr) {
        from->addr = source.sin_addr.s_addr;
        from->port = source.sin_port;
    }
    return received;
}

bool Endpoint::is_loopback() const
{
    return (ntohl(addr) >> 24) == 127;
}

WireEndpoint endpoint_to_wire(const Endpoint &ep)
{
    WireEndpoint w{};
    w.addr_be = ntohl(ep.addr);
    w.port_be = ntohs(ep.port);
    return w;
}

Endpoint wire_to_endpoint(const WireEndpoint &w)
{
    Endpoint ep{};
    ep.addr = htonl(w.addr_be);
    ep.port = htons(w.port_be);
    return ep;
}

namespace {

bool wide_contains_icase(const wchar_t *haystack, const wchar_t *needle)
{
    if (haystack == nullptr || needle == nullptr || *needle == L'\0') {
        return false;
    }
    const size_t nlen = std::wcslen(needle);
    for (const wchar_t *p = haystack; *p != L'\0'; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] != L'\0' && std::towlower(p[i]) == std::towlower(needle[i])) {
            ++i;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

bool adapter_name_matches_any(const IP_ADAPTER_ADDRESSES *ad, std::initializer_list<const wchar_t *> needles)
{
    for (const wchar_t *needle : needles) {
        if (wide_contains_icase(ad->FriendlyName, needle) || wide_contains_icase(ad->Description, needle)) {
            return true;
        }
    }
    return false;
}

bool is_excluded_proxy_tun_adapter(const IP_ADAPTER_ADDRESSES *ad)
{
    if (ad->IfType == IF_TYPE_SOFTWARE_LOOPBACK || ad->IfType == IF_TYPE_TUNNEL) {
        return true;
    }
    return adapter_name_matches_any(ad, {L"clash", L"mihomo", L"wintun", L"sing-box", L"nekoray", L"v2ray",
                                         L"bluetooth", L"loopback"});
}

int score_local_candidate_adapter(const IP_ADAPTER_ADDRESSES *ad, uint32_t ip_host_order)
{
    int score = 0;
    if (adapter_name_matches_any(ad, {L"vethernet", L"wsl", L"hyper-v", L"vmware", L"virtualbox", L"docker"})) {
        score += 100;
    } else if (adapter_name_matches_any(ad, {L"tailscale", L"zerotier", L"wireguard"})) {
        score += 30;
    }

    if (ad->IfType == IF_TYPE_ETHERNET_CSMACD) {
        score -= 20;
    } else if (ad->IfType == IF_TYPE_IEEE80211) {
        score -= 15;
    }

    const bool rfc1918 = ((ip_host_order & 0xFFFF0000u) == 0xC0A80000u)
        || ((ip_host_order & 0xFF000000u) == 0x0A000000u)
        || ((ip_host_order & 0xFFF00000u) == 0xAC100000u);
    if (!rfc1918) {
        score += 10;
    }
    return score;
}

} // namespace

std::vector<WireEndpoint> enumerate_local_ipv4_candidates(uint16_t local_port_host_order)
{
    std::vector<WireEndpoint> out;
    if (local_port_host_order == 0) {
        return out;
    }
    ULONG size = 16384;
    std::vector<uint8_t> buf(size);
    ULONG rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                    nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &size);
    if (rc == ERROR_BUFFER_OVERFLOW && size > 0 && size <= (1u << 20)) {
        buf.resize(size);
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                  nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &size);
    }
    if (rc != NO_ERROR) {
        return out;
    }

    struct ScoredCandidate {
        int score = 0;
        WireEndpoint ep{};
    };
    std::vector<ScoredCandidate> scored;

    for (const auto *ad = reinterpret_cast<const IP_ADAPTER_ADDRESSES *>(buf.data()); ad != nullptr; ad = ad->Next) {
        if (ad->OperStatus != IfOperStatusUp || is_excluded_proxy_tun_adapter(ad)) {
            continue;
        }
        for (const auto *ua = ad->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
            if (ua->Address.lpSockaddr == nullptr || ua->Address.lpSockaddr->sa_family != AF_INET) {
                continue;
            }
            const auto *sin = reinterpret_cast<const sockaddr_in *>(ua->Address.lpSockaddr);
            const uint32_t ip = ntohl(sin->sin_addr.s_addr);
            const uint32_t hi8 = (ip >> 24) & 0xFFu;
            const uint32_t hi16 = (ip >> 16) & 0xFFFFu;
            if (hi8 == 0 || hi8 == 127 || hi8 >= 224 || hi16 == 0xA9FEu || hi16 == 0xC612u || hi16 == 0xC613u) {
                // 跳过 0.x / 127.x / 组播保留段 / 169.254.x APIPA / 198.18.0.0/15 代理 Fake-IP 段
                continue;
            }
            if (ua->OnLinkPrefixLength >= 24 && ua->OnLinkPrefixLength < 32) {
                const uint32_t host_mask = (1u << (32u - ua->OnLinkPrefixLength)) - 1u;
                if ((ip & host_mask) == 0u) {
                    // 跳过典型点对点 TUN 网卡的网络基址（如 28.0.0.0/30）
                    continue;
                }
            }
            WireEndpoint w{};
            w.addr_be = ip;
            w.port_be = local_port_host_order;
            const int score = score_local_candidate_adapter(ad, ip);
            bool dup = false;
            for (ScoredCandidate &e : scored) {
                if (e.ep == w) {
                    e.score = std::min(e.score, score);
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                scored.push_back({score, w});
            }
        }
    }

    std::stable_sort(scored.begin(), scored.end(),
                     [](const ScoredCandidate &a, const ScoredCandidate &b) { return a.score < b.score; });

    out.reserve(std::min(scored.size(), kMaxWanCandidates));
    for (const ScoredCandidate &item : scored) {
        if (out.size() >= kMaxWanCandidates) {
            break;
        }
        out.push_back(item.ep);
    }
    return out;
}

std::string to_string(const Endpoint &endpoint)
{
    char text[INET_ADDRSTRLEN] = {};
    in_addr address{};
    address.s_addr = endpoint.addr;
    inet_ntop(AF_INET, &address, text, sizeof(text));
    return std::string(text) + ":" + std::to_string(ntohs(endpoint.port));
}

bool resolve_all(const std::string &host, uint16_t default_port, std::vector<Endpoint> &out, std::string &error)
{
    out.clear();
    if (!ensure_winsock(error)) {
        return false;
    }
    std::string name = host;
    uint16_t port = default_port;
    if (const size_t colon = host.rfind(':'); colon != std::string::npos) {
        name = host.substr(0, colon);
        const std::string port_text = host.substr(colon + 1);
        char *end = nullptr;
        const unsigned long value = std::strtoul(port_text.c_str(), &end, 10);
        if (port_text.empty() || *end != '\0' || value == 0 || value > 65535) {
            error = "invalid port in \"" + host + "\"";
            return false;
        }
        port = static_cast<uint16_t>(value);
    }
    if (name.empty()) {
        error = "empty host name";
        return false;
    }

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    addrinfo *result = nullptr;
    const int status = getaddrinfo(name.c_str(), nullptr, &hints, &result);
    if (status != 0 || result == nullptr) {
        error = "cannot resolve \"" + name + "\" to an IPv4 address (error " + std::to_string(status) + ")";
        return false;
    }
    const uint16_t port_net = htons(port);
    for (const addrinfo *ai = result; ai != nullptr; ai = ai->ai_next) {
        if (ai->ai_addr == nullptr || ai->ai_family != AF_INET) {
            continue;
        }
        Endpoint ep{};
        ep.addr = reinterpret_cast<const sockaddr_in *>(ai->ai_addr)->sin_addr.s_addr;
        ep.port = port_net;
        if (ep.addr == 0) {
            continue;
        }
        bool dup = false;
        for (const Endpoint &existing : out) {
            if (existing == ep) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            out.push_back(ep);
        }
    }
    freeaddrinfo(result);
    if (out.empty()) {
        error = "cannot resolve \"" + name + "\" to a valid IPv4 address";
        return false;
    }
    return true;
}

bool resolve(const std::string &host, uint16_t default_port, Endpoint &out, std::string &error)
{
    std::vector<Endpoint> all;
    if (!resolve_all(host, default_port, all, error)) {
        return false;
    }
    out = all.front();
    return true;
}

} // namespace pf::net
