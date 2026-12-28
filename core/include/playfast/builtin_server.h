#pragma once

#include <string_view>

namespace pf {

std::string_view builtin_server_address() noexcept;
std::string_view builtin_server_key() noexcept;

inline bool has_builtin_server() noexcept
{
    return !builtin_server_address().empty() && !builtin_server_key().empty();
}

} // namespace pf
