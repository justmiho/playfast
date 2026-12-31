#pragma once

#if defined(_WIN32)
#  include <winsock2.h>
#else
#  include <cerrno>
#  include <cstring>
#endif
#include <string>

namespace pf::net {

inline std::string bind_error(const std::string &ip, unsigned port, int code)
{
#if defined(_WIN32)
    const char *reason = code == WSAEADDRINUSE ? "UDP port already in use"
        : code == WSAEADDRNOTAVAIL ? "address not assigned to a local interface"
        : code == WSAEACCES ? "access denied or port reserved" : "socket error";
    return "bind(" + ip + ":" + std::to_string(port) + ") failed: " + reason
        + " (WSA error " + std::to_string(code) + ")";
#else
    const char *reason = code == EADDRINUSE ? "UDP port already in use"
        : code == EADDRNOTAVAIL ? "address not assigned to a local interface"
        : code == EACCES ? "access denied or port reserved" : std::strerror(code);
    return "bind(" + ip + ":" + std::to_string(port) + ") failed: " + (reason != nullptr ? reason : "socket error")
        + " (errno " + std::to_string(code) + ")";
#endif
}

} // namespace pf::net
