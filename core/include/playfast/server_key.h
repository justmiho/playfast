#pragma once

#include <string_view>

namespace pf {

constexpr bool valid_server_key(std::string_view key)
{
    // Reserve pfk_ for generated keys; older installations may use custom secrets.
    if (key.starts_with("pfk_")) {
        return key.size() == 36
            && key.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz", 4)
                == std::string_view::npos;
    }
    if (key.size() < 8 || key.size() > 256) {
        return false;
    }
    for (char c : key) {
        if (c < '!' || c > '~' || c == '@') {
            return false;
        }
    }
    return true;
}

} // namespace pf
