#include "server_key.h"
#include "playfast/server_key.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <aclapi.h>
#else
#  include <sys/stat.h>
#endif

namespace pf::srv {

namespace {

std::string trim_ascii(const std::string &s)
{
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
        ++b;
    }
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
        --e;
    }
    return s.substr(b, e - b);
}

void restrict_file_permissions(const std::filesystem::path &path)
{
#if defined(_WIN32)
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return;
    }
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (size == 0) {
        CloseHandle(token);
        return;
    }
    std::vector<uint8_t> buf(size);
    if (!GetTokenInformation(token, TokenUser, buf.data(), size, &size)) {
        CloseHandle(token);
        return;
    }
    CloseHandle(token);

    auto *user = reinterpret_cast<TOKEN_USER *>(buf.data());
    EXPLICIT_ACCESSW ea{};
    ea.grfAccessPermissions = GENERIC_ALL;
    ea.grfAccessMode = SET_ACCESS;
    ea.grfInheritance = NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    ea.Trustee.ptstrName = static_cast<LPWCH>(user->User.Sid);

    PACL acl = nullptr;
    if (SetEntriesInAclW(1, &ea, nullptr, &acl) == ERROR_SUCCESS && acl != nullptr) {
        std::wstring wpath = path.wstring();
        SetNamedSecurityInfoW(wpath.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, acl, nullptr);
        LocalFree(acl);
    }
#else
    ::chmod(path.c_str(), 0600);
#endif
}

bool atomic_write_secret_file(const std::filesystem::path &path, const std::string &content, std::string &error)
{
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            error = "failed to create server data directory: " + ec.message();
            return false;
        }
    }

    const std::filesystem::path tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "failed to open temp key file for writing: " + tmp.string();
            return false;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            error = "failed to write temp key file: " + tmp.string();
            return false;
        }
    }
    restrict_file_permissions(tmp);

#if defined(_WIN32)
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp, ec);
        error = "failed to atomically replace server.key";
        return false;
    }
#else
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        error = "failed to atomically replace server.key: " + ec.message();
        return false;
    }
#endif
    restrict_file_permissions(path);
    return true;
}

} // namespace

bool generate_server_key(std::string &out_key, std::string &error)
{
    static constexpr char kAlphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    static constexpr size_t kAlphaLen = 62;
    static constexpr uint8_t kRejectLimit = 248; // floor(256 / 62) * 62 = 248，无模偏差

    std::string key = "pfk_";
    key.reserve(36);
    uint8_t pool[64];
    while (key.size() < 36) {
        if (!pf::net::random_bytes_csprng(pool, sizeof(pool))) {
            error = "CSPRNG failed while generating server key";
            return false;
        }
        for (uint8_t b : pool) {
            if (b < kRejectLimit) {
                key.push_back(kAlphabet[b % kAlphaLen]);
                if (key.size() == 36) {
                    break;
                }
            }
        }
    }
    out_key = std::move(key);
    return true;
}

bool load_or_create_server_key(const std::string &data_dir, bool reset_key, LoadedServerKey &out, std::string &error)
{
    out = {};
    const std::filesystem::path dir = data_dir.empty() ? std::filesystem::path("data") : std::filesystem::path(data_dir);
    const std::filesystem::path key_path = dir / "server.key";
    out.key_file_path = key_path.string();

    std::error_code ec;
    const bool exists = std::filesystem::exists(key_path, ec);

    if (!reset_key && exists) {
        std::ifstream in(key_path, std::ios::binary);
        if (!in) {
            error = "failed to open existing server key file: " + key_path.string();
            return false;
        }
        std::string line;
        std::getline(in, line);
        line = trim_ascii(line);
        if (!pf::valid_server_key(line)) {
            error = "corrupted server.key file (use --reset-key to regenerate): " + key_path.string();
            return false;
        }
        if (!pf::net::derive_server_auth_keys(line, out.auth_keys)) {
            error = "failed to derive server auth keys";
            return false;
        }
        out.plaintext_key = std::move(line);
        out.newly_generated = false;
        out.was_reset = false;
        return true;
    }

    std::string new_key;
    if (!generate_server_key(new_key, error)) {
        return false;
    }
    if (!pf::net::derive_server_auth_keys(new_key, out.auth_keys)) {
        error = "failed to derive server auth keys";
        return false;
    }
    if (!atomic_write_secret_file(key_path, new_key + "\n", error)) {
        return false;
    }
    out.plaintext_key = std::move(new_key);
    out.newly_generated = !reset_key;
    out.was_reset = reset_key;
    return true;
}

void log_server_key_startup(const LoadedServerKey &loaded)
{
    if (loaded.newly_generated || loaded.was_reset) {
        const char *title = loaded.was_reset ? "PLAYFAST SERVER KEY RESET (NEW KEY)" : "PLAYFAST SERVER KEY GENERATED (FIRST STARTUP)";
        std::fprintf(stderr,
                     "\n"
                     "========================================================================\n"
                     "  %s\n"
                     "------------------------------------------------------------------------\n"
                     "  Server Key : %s\n"
                     "  Key ID     : %s\n"
                     "  Saved To   : %s\n"
                     "------------------------------------------------------------------------\n"
                     "  IMPORTANT: Save this key now! Future startups will NOT print it again.\n"
                     "  Pass '--reset-key' on startup if you ever need to rotate and reprint.\n"
                     "========================================================================\n\n",
                     title, loaded.plaintext_key.c_str(), loaded.auth_keys.key_id_hex.c_str(),
                     loaded.key_file_path.c_str());
        std::fflush(stderr);
    } else {
        std::fprintf(stderr,
                     "[server] loaded existing server key (id=%s) from %s (plaintext suppressed; use --reset-key to rotate)\n",
                     loaded.auth_keys.key_id_hex.c_str(), loaded.key_file_path.c_str());
        std::fflush(stderr);
    }
}

} // namespace pf::srv
