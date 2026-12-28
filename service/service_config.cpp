#include "service_config.h"
#include "playfast/server_key.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincrypt.h>
#include <dpapi.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string_view>

namespace pf::svc {

namespace {

std::wstring utf8_to_wide(std::string_view utf8)
{
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(const wchar_t *wide)
{
    if (wide == nullptr || *wide == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::string trim(std::string_view sv)
{
    size_t b = 0;
    while (b < sv.size() && (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\r' || sv[b] == '\n')) {
        ++b;
    }
    size_t e = sv.size();
    while (e > b && (sv[e - 1] == ' ' || sv[e - 1] == '\t' || sv[e - 1] == '\r' || sv[e - 1] == '\n')) {
        --e;
    }
    return std::string(sv.substr(b, e - b));
}

bool parse_u32(const std::string &s, unsigned long max_v, uint32_t &out)
{
    if (s.empty()) {
        return false;
    }
    char *end = nullptr;
    const unsigned long v = std::strtoul(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0' || v > max_v) {
        return false;
    }
    out = static_cast<uint32_t>(v);
    return true;
}

std::filesystem::path config_path_for(const std::string &data_dir)
{
    const std::string effective = data_dir.empty() ? default_service_data_dir() : data_dir;
    return std::filesystem::path(utf8_to_wide(effective)) / L"service.conf";
}

// Bind the DPAPI blob to both the worker account (normally SYSTEM) and the configured endpoint.
bool crypt_server_key(const std::string &address, const std::string &input, bool protect, std::string &result)
{
    std::string context = "playfast/service/server-key/" + address;
    DATA_BLOB entropy{static_cast<DWORD>(context.size()), reinterpret_cast<BYTE *>(context.data())};
    DATA_BLOB bytes{static_cast<DWORD>(input.size()), reinterpret_cast<BYTE *>(const_cast<char *>(input.data()))};
    DATA_BLOB output{};
    const BOOL ok = protect
        ? CryptProtectData(&bytes, L"Playfast service", &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)
        : CryptUnprotectData(&bytes, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
    if (!ok) {
        return false;
    }
    result.assign(reinterpret_cast<const char *>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return true;
}

bool encode_server_key(const ServiceConfig &config, std::string &encoded)
{
    std::string ciphertext;
    if (!crypt_server_key(config.server_address, config.server_key, true, ciphertext)) {
        return false;
    }
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    const auto *bytes = reinterpret_cast<const BYTE *>(ciphertext.data());
    const DWORD count = static_cast<DWORD>(ciphertext.size());
    DWORD size = 0;
    if (!CryptBinaryToStringA(bytes, count, flags, nullptr, &size)) {
        return false;
    }
    encoded.resize(size);
    if (!CryptBinaryToStringA(bytes, count, flags, encoded.data(), &size)) {
        return false;
    }
    encoded.resize(size);
    return true;
}

bool decode_server_key(const std::string &encoded, ServiceConfig &config)
{
    if (encoded.empty() || encoded.size() > 8192 || encoded.find('\0') != std::string::npos) {
        return false;
    }
    std::string ciphertext(encoded.size(), '\0');
    DWORD size = static_cast<DWORD>(ciphertext.size());
    if (!CryptStringToBinaryA(encoded.data(), static_cast<DWORD>(encoded.size()),
                              CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT,
                              reinterpret_cast<BYTE *>(ciphertext.data()), &size, nullptr, nullptr)) {
        return false;
    }
    ciphertext.resize(size);
    return crypt_server_key(config.server_address, ciphertext, false, config.server_key)
        && valid_server_key(config.server_key);
}

bool validate_server_config(const ServiceConfig &config, std::string &error)
{
    if (config.server_address.find_first_of("@ \r\n\t\0", 0, 6) != std::string::npos
        || config.bind_address.find_first_of("\r\n\0", 0, 3) != std::string::npos) {
        error = "invalid service.conf address; specify the server key separately";
        return false;
    }
    if ((!config.server_address.empty() || !config.server_key.empty()) && !valid_server_key(config.server_key)) {
        error = "invalid or missing service.conf server key";
        return false;
    }
    return true;
}

} // namespace

std::string default_service_data_dir()
{
    wchar_t buf[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"ProgramData", buf, MAX_PATH);
    std::filesystem::path base = (len > 0 && len < MAX_PATH) ? std::filesystem::path(buf)
                                                             : std::filesystem::path(L"C:\\ProgramData");
    return wide_to_utf8((base / L"playfast").c_str());
}

bool ensure_directory(const std::string &dir, std::string &error)
{
    const std::string effective = dir.empty() ? default_service_data_dir() : dir;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(utf8_to_wide(effective)), ec);
    if (ec) {
        error = "failed to create directory '" + effective + "': " + ec.message();
        return false;
    }
    return true;
}

bool load_service_config(const std::string &data_dir, ServiceConfig &out, std::string &error)
{
    out = ServiceConfig{};
    error.clear();
    const std::filesystem::path path = config_path_for(data_dir);
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        if (ec) {
            error = "failed to inspect service.conf: " + ec.message();
            return false;
        }
        return true;
    }
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        error = "failed to open service.conf";
        return false;
    }
    std::optional<std::string> encrypted;
    std::optional<std::string> legacy;
    std::string line;
    while (std::getline(in, line)) {
        const std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed[0] == '#') {
            continue;
        }
        const size_t eq = trimmed.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = trim(std::string_view(trimmed).substr(0, eq));
        const std::string val = trim(std::string_view(trimmed).substr(eq + 1));
        uint32_t num = 0;
        if (key == "enabled" && parse_u32(val, 1, num)) {
            out.enabled = (num != 0);
        } else if (key == "inject_input" && parse_u32(val, 1, num)) {
            out.inject_input = (num != 0);
        } else if (key == "enable_audio" && parse_u32(val, 1, num)) {
            out.enable_audio = (num != 0);
        } else if (key == "enable_clipboard" && parse_u32(val, 1, num)) {
            out.enable_clipboard = (num != 0);
        } else if (key == "port" && parse_u32(val, 65535, num) && num != 0) {
            out.port = static_cast<uint16_t>(num);
        } else if (key == "bind_address" && !val.empty()) {
            out.bind_address = val;
        } else if (key == "bitrate_kbps" && parse_u32(val, 500000, num)) {
            out.bitrate_kbps = num;
        } else if (key == "capture_output" && parse_u32(val, 64, num)) {
            out.capture_output = num;
        } else if (key == "local_hold_ms" && parse_u32(val, 60000, num)) {
            out.local_hold_ms = num;
        } else if (key == "chroma" && parse_u32(val, 2, num)) {
            out.chroma = static_cast<pf_chroma>(num);
        } else if (key == "server_address") {
            out.server_address = val;
        } else if (key == "server_key_dpapi" || key == "server_key") {
            if (encrypted || legacy) {
                error = "multiple server keys in service.conf";
                return false;
            }
            (key == "server_key_dpapi" ? encrypted : legacy) = val;
        } else if (key == "disable_abr" && parse_u32(val, 1, num)) {
            out.disable_abr = (num != 0);
        } else if (key == "min_bitrate_kbps" && parse_u32(val, 500000, num)) {
            out.min_bitrate_kbps = num;
        }
    }
    if (in.bad()) {
        error = "failed to read service.conf";
        return false;
    }
    in.close();
    // Old files could contain the key in server_address instead of the dedicated field.
    if (const auto at = out.server_address.find('@'); at != std::string::npos) {
        if (encrypted || (legacy && !legacy->empty()) || at == 0 || at + 1 == out.server_address.size()) {
            error = "invalid or ambiguous embedded server key in service.conf";
            return false;
        }
        legacy = out.server_address.substr(0, at);
        out.server_address.erase(0, at + 1);
    }
    if (encrypted && !decode_server_key(*encrypted, out)) {
        error = "cannot decrypt service.conf server key with DPAPI; check the worker account and configuration";
        return false;
    }
    if (legacy) {
        out.server_key = *legacy;
    }
    if (!validate_server_config(out, error)) {
        return false;
    }
    return !legacy || legacy->empty() || save_service_config(data_dir, out, error);
}

bool save_service_config(const std::string &data_dir, const ServiceConfig &config, std::string &error)
{
    if (!validate_server_config(config, error) || !ensure_directory(data_dir, error)) {
        return false;
    }
    std::string encrypted;
    if (!config.server_key.empty() && !encode_server_key(config, encrypted)) {
        error = "failed to protect service.conf server key with DPAPI";
        return false;
    }
    const std::filesystem::path path = config_path_for(data_dir);
    const std::filesystem::path tmp = path.wstring() + L".tmp";

    std::ostringstream oss;
    oss << "# playfast Windows service configuration\n";
    oss << "enabled=" << (config.enabled ? 1 : 0) << "\n";
    oss << "inject_input=" << (config.inject_input ? 1 : 0) << "\n";
    oss << "enable_audio=" << (config.enable_audio ? 1 : 0) << "\n";
    oss << "enable_clipboard=" << (config.enable_clipboard ? 1 : 0) << "\n";
    oss << "port=" << config.port << "\n";
    oss << "bind_address=" << (config.bind_address.empty() ? "0.0.0.0" : config.bind_address) << "\n";
    oss << "bitrate_kbps=" << config.bitrate_kbps << "\n";
    oss << "capture_output=" << config.capture_output << "\n";
    oss << "local_hold_ms=" << config.local_hold_ms << "\n";
    oss << "chroma=" << static_cast<uint32_t>(config.chroma) << "\n";
    oss << "server_address=" << config.server_address << "\n";
    if (!encrypted.empty()) {
        oss << "server_key_dpapi=" << encrypted << "\n";
    }
    oss << "disable_abr=" << (config.disable_abr ? 1 : 0) << "\n";
    oss << "min_bitrate_kbps=" << config.min_bitrate_kbps << "\n";

    {
        std::ofstream out(tmp, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            error = "failed to write temporary service.conf";
            return false;
        }
        const std::string body = oss.str();
        out.write(body.data(), static_cast<std::streamsize>(body.size()));
        out.flush();
        if (!out.good()) {
            error = "failed to flush temporary service.conf";
            return false;
        }
    }

    if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        const DWORD err = GetLastError();
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        error = "MoveFileExW failed for service.conf (err=" + std::to_string(err) + ")";
        return false;
    }
    return true;
}

} // namespace pf::svc
