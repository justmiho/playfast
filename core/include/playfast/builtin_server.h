#pragma once

#include <string_view>

namespace pf {

std::string_view builtin_server_address() noexcept;

inline bool has_builtin_server() noexcept
{
    return !builtin_server_address().empty();
}

} // namespace pf
