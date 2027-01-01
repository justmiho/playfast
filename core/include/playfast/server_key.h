#pragma once

#include <string_view>

namespace pf {

constexpr bool valid_signal_credential_token(std::string_view key)
{
    // Per-user / per-device issued UDP signaling credential:
    // "pfc_" + 16 lowercase/uppercase hex chars (64-bit cred_id) + "_" + 32 Base62 chars (total 53 chars).
    if (!key.starts_with("pfc_") || key.size() != 53 || key[20] != '_') {
        return false;
    }
    bool non_zero_id = false;
    for (size_t i = 4; i < 20; ++i) {
        const char c = key[i];
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex) {
            return false;
        }
        if (c != '0') {
            non_zero_id = true;
        }
    }
    if (!non_zero_id) {
        return false;
    }
    return key.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz", 21)
        == std::string_view::npos;
}

constexpr bool valid_server_key(std::string_view key)
{
    if (key.starts_with("pfc_")) {
        return valid_signal_credential_token(key);
    }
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
