#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pf::client {

inline bool is_ascii_space(unsigned char ch) noexcept
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
}

inline bool is_hex_digit(char ch) noexcept
{
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

inline int hex_value(char ch) noexcept
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

inline std::string_view trim_ascii(std::string_view s) noexcept
{
    size_t start = 0;
    while (start < s.size() && is_ascii_space(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && is_ascii_space(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

inline std::string to_lower_ascii(std::string_view s)
{
    std::string out(s);
    for (char &ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

inline bool iequals_ascii(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

inline bool utf8_next_codepoint(std::string_view s, size_t &pos, uint32_t &out_cp) noexcept
{
    if (pos >= s.size()) {
        return false;
    }
    const unsigned char b0 = static_cast<unsigned char>(s[pos]);
    if (b0 < 0x80u) {
        out_cp = b0;
        ++pos;
        return true;
    }
    if ((b0 & 0xE0u) == 0xC0u && pos + 1 < s.size()) {
        const unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
        if ((b1 & 0xC0u) == 0x80u) {
            out_cp = ((static_cast<uint32_t>(b0 & 0x1Fu)) << 6) | static_cast<uint32_t>(b1 & 0x3Fu);
            pos += 2;
            return true;
        }
    }
    if ((b0 & 0xF0u) == 0xE0u && pos + 2 < s.size()) {
        const unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
        const unsigned char b2 = static_cast<unsigned char>(s[pos + 2]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
            out_cp = ((static_cast<uint32_t>(b0 & 0x0Fu)) << 12) | ((static_cast<uint32_t>(b1 & 0x3Fu)) << 6) |
                     static_cast<uint32_t>(b2 & 0x3Fu);
            pos += 3;
            return true;
        }
    }
    if ((b0 & 0xF8u) == 0xF0u && pos + 3 < s.size()) {
        const unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
        const unsigned char b2 = static_cast<unsigned char>(s[pos + 2]);
        const unsigned char b3 = static_cast<unsigned char>(s[pos + 3]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
            out_cp = ((static_cast<uint32_t>(b0 & 0x07u)) << 18) | ((static_cast<uint32_t>(b1 & 0x3Fu)) << 12) |
                     ((static_cast<uint32_t>(b2 & 0x3Fu)) << 6) | static_cast<uint32_t>(b3 & 0x3Fu);
            pos += 4;
            return true;
        }
    }
    out_cp = b0;
    ++pos;
    return true;
}

inline void utf8_append_codepoint(std::string &out, uint32_t cp)
{
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

inline size_t utf8_codepoint_count(std::string_view s) noexcept
{
    size_t count = 0;
    size_t pos = 0;
    uint32_t cp = 0;
    while (utf8_next_codepoint(s, pos, cp)) {
        ++count;
    }
    return count;
}

inline bool is_valid_utf8(std::string_view s) noexcept
{
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        if (b0 < 0x80u) {
            ++i;
        } else if (b0 >= 0xC2u && b0 <= 0xDFu) {
            if (i + 1 >= n) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            if ((b1 & 0xC0u) != 0x80u) return false;
            i += 2;
        } else if (b0 == 0xE0u) {
            if (i + 2 >= n) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
            if (b1 < 0xA0u || b1 > 0xBFu || (b2 & 0xC0u) != 0x80u) return false;
            i += 3;
        } else if ((b0 >= 0xE1u && b0 <= 0xECu) || (b0 >= 0xEEu && b0 <= 0xEFu)) {
            if (i + 2 >= n) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
            i += 3;
        } else if (b0 == 0xEDu) {
            if (i + 2 >= n) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
            if (b1 < 0x80u || b1 > 0x9Fu || (b2 & 0xC0u) != 0x80u) return false;
            i += 3;
        } else if (b0 == 0xF0u) {
            if (i + 3 >= n) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
            const unsigned char b3 = static_cast<unsigned char>(s[i + 3]);
            if (b1 < 0x90u || b1 > 0xBFu || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            i += 4;
        } else if (b0 >= 0xF1u && b0 <= 0xF3u) {
            if (i + 3 >= n) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
            const unsigned char b3 = static_cast<unsigned char>(s[i + 3]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            i += 4;
        } else if (b0 == 0xF4u) {
            if (i + 3 >= n) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
            const unsigned char b3 = static_cast<unsigned char>(s[i + 3]);
            if (b1 < 0x80u || b1 > 0x8Fu || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

inline std::string percent_decode(std::string_view raw)
{
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%' && i + 2 < raw.size()) {
            const int hi = hex_value(raw[i + 1]);
            const int lo = hex_value(raw[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(raw[i]);
    }
    return out;
}

inline bool starts_with_icase_ascii(std::string_view s, std::string_view prefix) noexcept
{
    return s.size() >= prefix.size() && iequals_ascii(s.substr(0, prefix.size()), prefix);
}

inline bool ends_with_icase_ascii(std::string_view s, std::string_view suffix) noexcept
{
    return s.size() >= suffix.size() && iequals_ascii(s.substr(s.size() - suffix.size()), suffix);
}

} // namespace pf::client
