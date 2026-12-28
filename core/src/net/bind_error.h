#pragma once

#include <winsock2.h>
#include <string>

namespace pf::net {

inline std::string bind_error(const std::string &ip, unsigned port, int code)
{
    const char *reason = code == WSAEADDRINUSE ? "UDP port already in use"
        : code == WSAEADDRNOTAVAIL ? "address not assigned to a local interface"
        : code == WSAEACCES ? "access denied or port reserved" : "socket error";
    return "bind(" + ip + ":" + std::to_string(port) + ") failed: " + reason
        + " (WSA error " + std::to_string(code) + ")";
}

} // namespace pf::net
