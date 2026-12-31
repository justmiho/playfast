// 跨平台 POSIX UDP socket 实现（供 Android / Linux / macOS 共用）。
// 仅依赖标准 POSIX / BSD socket 接口与 <ifaddrs.h>（Android Bionic API 24+ 原生支持）。

#include "udp_socket.h"
#include "bind_error.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace pf::net {

namespace {

constexpr uintptr_t kInvalidSocket = ~static_cast<uintptr_t>(0);
constexpr int kSocketBufferBytes = 4 << 20;

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

int to_fd(uintptr_t s)
{
    return static_cast<int>(static_cast<intptr_t>(s));
}

uintptr_t from_fd(int fd)
{
    return fd < 0 ? kInvalidSocket : static_cast<uintptr_t>(static_cast<intptr_t>(fd));
}

std::string errno_string(const char *what, int code)
{
    return std::string(what) + " failed: " + std::strerror(code) + " (errno " + std::to_string(code) + ")";
}

bool starts_with_ci(std::string_view text, std::string_view prefix)
{
    if (text.size() < prefix.size()) {
        return false;
    }
    for (size_t i = 0; i < prefix.size(); ++i) {
        char a = text[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

bool is_ignored_interface_name(const char *name)
{
    if (name == nullptr || name[0] == '\0') {
        return true;
    }
    const std::string_view ifname(name);
    return starts_with_ci(ifname, "lo") || starts_with_ci(ifname, "tun") || starts_with_ci(ifname, "tap")
        || starts_with_ci(ifname, "ppp") || starts_with_ci(ifname, "dummy") || starts_with_ci(ifname, "rmnet_ims")
        || starts_with_ci(ifname, "v4-");
}

int score_interface_name(const char *name, uint32_t ip_host_order)
{
    int score = 50;
    if (name != nullptr) {
        const std::string_view ifname(name);
        if (starts_with_ci(ifname, "wlan") || starts_with_ci(ifname, "eth") || starts_with_ci(ifname, "en")) {
            score = 10;
        } else if (starts_with_ci(ifname, "rmnet") || starts_with_ci(ifname, "ccmni")) {
            score = 30;
        }
    }
    // 优先常见局域网私网段
    if ((ip_host_order & 0xFFFF0000u) == 0xC0A80000u) {
        score -= 5;
    } else if ((ip_host_order & 0xFFF00000u) == 0xAC100000u) {
        score -= 3;
    } else if ((ip_host_order & 0xFF000000u) == 0x0A000000u) {
        score -= 2;
    }
    return score;
}

} // namespace

bool Endpoint::is_loopback() const
{
    const uint32_t ip = ntohl(addr);
    return ((ip >> 24) & 0xFFu) == 127u;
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

UdpSocket::~UdpSocket()
{
    close();
}

void UdpSocket::set_buffer_sizes(int rcv_bytes, int snd_bytes)
{
    if (socket_ == kInvalidSocket) {
        return;
    }
    const int fd = to_fd(socket_);
    if (rcv_bytes > 0) {
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcv_bytes, sizeof(rcv_bytes));
    }
    if (snd_bytes > 0) {
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &snd_bytes, sizeof(snd_bytes));
    }
}

void UdpSocket::close()
{
    if (socket_ != kInvalidSocket) {
        ::close(to_fd(socket_));
        socket_ = kInvalidSocket;
    }
    port_ = 0;
    local_ = {};
}

bool UdpSocket::open(const char *bind_ip, uint16_t port, std::string &error)
{
    close();
    if (bind_ip == nullptr || bind_ip[0] == '\0') {
        error = "bind_ip is empty";
        return false;
    }
#if defined(SOCK_CLOEXEC)
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
#else
    const int fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#endif
    if (fd < 0) {
        error = errno_string("socket", errno);
        return false;
    }
    socket_ = from_fd(fd);

    set_buffer_sizes(kSocketBufferBytes, kSocketBufferBytes);

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (inet_pton(AF_INET, bind_ip, &address.sin_addr) != 1) {
        error = std::string("not an IPv4 address: ") + bind_ip;
        close();
        return false;
    }
    if (::bind(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0) {
        const int code = errno;
        error = bind_error(bind_ip, port, code);
        close();
        return false;
    }

    sockaddr_in bound{};
    socklen_t length = sizeof(bound);
    if (::getsockname(fd, reinterpret_cast<sockaddr *>(&bound), &length) != 0) {
        error = errno_string("getsockname", errno);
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
    if (socket_ == kInvalidSocket || to.addr == 0 || to.port == 0 || (size > 0 && data == nullptr)) {
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = to.addr;
    address.sin_port = to.port;

    const ssize_t sent = ::sendto(to_fd(socket_), data, size, kSendFlags,
                                  reinterpret_cast<const sockaddr *>(&address), sizeof(address));
    return sent >= 0 && static_cast<size_t>(sent) == size;
}

bool UdpSocket::send_to_prefix4(const Endpoint &to, const uint8_t prefix[4], const uint8_t *payload, size_t size)
{
    if (socket_ == kInvalidSocket || prefix == nullptr || to.addr == 0 || to.port == 0
        || (size > 0 && payload == nullptr)) {
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = to.addr;
    address.sin_port = to.port;

    // 零拷贝 scatter-gather 发送 4 字节中继头 + 密文载荷，不分配临时拼接缓冲区。
    struct iovec iov[2]{};
    iov[0].iov_base = const_cast<uint8_t *>(prefix);
    iov[0].iov_len = 4;
    size_t iov_count = 1;
    if (size > 0) {
        iov[1].iov_base = const_cast<uint8_t *>(payload);
        iov[1].iov_len = size;
        iov_count = 2;
    }

    struct msghdr msg{};
    msg.msg_name = &address;
    msg.msg_namelen = sizeof(address);
    msg.msg_iov = iov;
    msg.msg_iovlen = iov_count;

    const ssize_t sent = ::sendmsg(to_fd(socket_), &msg, kSendFlags);
    return sent >= 0 && static_cast<size_t>(sent) == size + 4u;
}

int UdpSocket::receive(uint8_t *buffer, size_t capacity, uint32_t timeout_ms, Endpoint *from)
{
    if (socket_ == kInvalidSocket || buffer == nullptr || capacity == 0) {
        return -1;
    }
    const int fd = to_fd(socket_);
    struct pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN;

    int ready = 0;
    do {
        ready = ::poll(&pfd, 1, static_cast<int>(timeout_ms));
    } while (ready < 0 && errno == EINTR);

    if (ready == 0) {
        return 0;
    }
    if (ready < 0) {
        return -1;
    }
    if ((pfd.revents & POLLIN) == 0) {
        return (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 ? -1 : 0;
    }

    sockaddr_in sender{};
    socklen_t sender_len = sizeof(sender);
    ssize_t received = 0;
    do {
        received = ::recvfrom(fd, buffer, capacity, 0, reinterpret_cast<sockaddr *>(&sender), &sender_len);
    } while (received < 0 && errno == EINTR);

    if (received < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        return -1;
    }
    if (from != nullptr) {
        from->addr = sender.sin_addr.s_addr;
        from->port = sender.sin_port;
    }
    return static_cast<int>(received);
}

std::vector<WireEndpoint> enumerate_local_ipv4_candidates(uint16_t local_port_host_order)
{
    std::vector<WireEndpoint> out;
    if (local_port_host_order == 0) {
        return out;
    }
    struct ifaddrs *ifaddr = nullptr;
    if (::getifaddrs(&ifaddr) != 0 || ifaddr == nullptr) {
        return out;
    }

    struct ScoredCandidate {
        int score;
        WireEndpoint ep;
    };
    std::vector<ScoredCandidate> scored;

    for (const struct ifaddrs *ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
        if (ifa->ifa_addr == nullptr || ifa->ifa_addr->sa_family != AF_INET) {
            continue;
        }
        if ((ifa->ifa_flags & IFF_UP) == 0 || (ifa->ifa_flags & IFF_LOOPBACK) != 0) {
            continue;
        }
        if (is_ignored_interface_name(ifa->ifa_name)) {
            continue;
        }
        const auto *sa = reinterpret_cast<const sockaddr_in *>(ifa->ifa_addr);
        const uint32_t ip = ntohl(sa->sin_addr.s_addr);
        const uint32_t hi8 = (ip >> 24) & 0xFFu;
        const uint32_t hi16 = (ip >> 16) & 0xFFFFu;
        if (hi8 == 0 || hi8 == 127 || hi8 >= 224 || hi16 == 0xA9FEu || hi16 == 0xC612u || hi16 == 0xC613u) {
            continue;
        }
        WireEndpoint w{};
        w.addr_be = ip;
        w.port_be = local_port_host_order;
        const int score = score_interface_name(ifa->ifa_name, ip);
        bool dup = false;
        for (ScoredCandidate &existing : scored) {
            if (existing.ep == w) {
                existing.score = std::min(existing.score, score);
                dup = true;
                break;
            }
        }
        if (!dup) {
            scored.push_back({score, w});
        }
    }

    ::freeifaddrs(ifaddr);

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

    in_addr literal{};
    if (inet_pton(AF_INET, name.c_str(), &literal) == 1) {
        if (literal.s_addr == 0) {
            error = "invalid IPv4 address \"" + name + "\"";
            return false;
        }
        Endpoint ep{};
        ep.addr = literal.s_addr;
        ep.port = htons(port);
        out.push_back(ep);
        return true;
    }

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    addrinfo *result = nullptr;
    const int status = ::getaddrinfo(name.c_str(), nullptr, &hints, &result);
    if (status != 0 || result == nullptr) {
        error = "cannot resolve \"" + name + "\" to an IPv4 address (" + std::string(gai_strerror(status)) + ")";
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
    ::freeaddrinfo(result);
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
