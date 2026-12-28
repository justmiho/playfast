#pragma once

#include <windows.h>

#include <string>

namespace pf {

// A display-capture hint only. Never substitute this marker for peer authentication.
inline std::string local_host_marker_name(const std::string &cert_fingerprint)
{
    return "Global\\PlayfastHost." + cert_fingerprint;
}

inline bool is_local_host_certificate(const std::string &cert_fingerprint)
{
    if (cert_fingerprint.size() != 64) {
        return false;
    }
    HANDLE marker = OpenEventA(SYNCHRONIZE, FALSE, local_host_marker_name(cert_fingerprint).c_str());
    if (!marker) {
        // A SYSTEM host's default ACL may deny access even though the marker exists.
        return GetLastError() == ERROR_ACCESS_DENIED;
    }
    CloseHandle(marker);
    return true;
}

} // namespace pf
