#pragma once

#include "playfast/core.h"

#include <cstdio>

namespace pf {

// Keep the machine-readable READY record separate from crash diagnostics. Only
// the standalone CLI needs to display the connection details on the console.
inline void report_host_ready(const pf_host_status &initial, bool parent_stdin, bool ipc_status,
                              bool inject, bool audio, bool clipboard)
{
    std::fprintf(stderr, "[playfast host] ready on UDP port %u (inject=%s, audio=%s, clipboard=%s, displays=%u)\n",
                 initial.port, inject ? "on" : "off", audio ? "on" : "off", clipboard ? "on" : "off", initial.display_count);
    if (!ipc_status && !parent_stdin) {
        std::fprintf(stderr, "[playfast host] device ID:        %s\n"
                             "[playfast host] access code:      %s\n"
                             "[playfast host] cert fingerprint: %s\n",
                     initial.device_id, initial.access_code, initial.cert_fingerprint);
    }
    std::fflush(stderr);
    if (ipc_status) {
        std::fprintf(stdout, "READY port=%u id=%s code=%s fp=%s inject=%u audio=%u clipboard=%u disp=%u/%u sig=%u\n",
                     initial.port, initial.device_id, initial.access_code, initial.cert_fingerprint,
                     inject ? 1u : 0u, audio ? 1u : 0u, clipboard ? 1u : 0u,
                     initial.active_display_index + 1u, initial.display_count, initial.signaling_online ? 1u : 0u);
        std::fflush(stdout);
    }
}

} // namespace pf
