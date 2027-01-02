#pragma once

#include "playfast/core.h"

namespace pf::session_exit {
// Shared by the UI launcher and its session child. Busy is not evidence that
// the saved pairing code is wrong, including during a path switch.
inline constexpr int auth = 3, unsupported = 4, busy = 5;

constexpr int failure(pf_result result)
{
    switch (result) {
    case PF_ERR_AUTH: return auth;
    case PF_ERR_UNSUPPORTED: return unsupported;
    case PF_ERR_BUSY: return busy;
    default: return 1;
    }
}

constexpr bool retry_path_switch(int code, bool authenticated, bool switching, int retries)
{
    return !authenticated && switching && retries > 0 && (code == auth || code == busy);
}

constexpr bool clear_code(int code, bool direct_ip)
{
    return code == auth && !direct_ip;
}
} // namespace pf::session_exit
