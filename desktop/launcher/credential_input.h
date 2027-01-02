#pragma once

#include "playfast/server_key.h"

#include <cstdio>
#include <string>

namespace pf {

// Consume exactly one complete line before the parent-control reader takes over stdin.
inline bool read_server_key(std::string &key)
{
    char line[259]{};
    if (!key.empty() || !std::fgets(line, sizeof(line), stdin)) {
        return false;
    }
    std::string_view value(line);
    if (value.empty() || value.back() != '\n') {
        return false;
    }
    value.remove_suffix(1);
    if (!value.empty() && value.back() == '\r') {
        value.remove_suffix(1);
    }
    if (!valid_server_key(value)) {
        return false;
    }
    key.assign(value);
    return true;
}

} // namespace pf
