#include "identity.h"

#include "../log.h"

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <aclapi.h>
#  include <sddl.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <vector>

namespace pf::net {

namespace {

struct EvpPkeyDeleter {
    void operator()(EVP_PKEY *p) const { EVP_PKEY_free(p); }
};
struct X509Deleter {
    void operator()(X509 *p) const { X509_free(p); }
};
struct BioDeleter {
    void operator()(BIO *p) const { BIO_free(p); }
};
struct BnDeleter {
    void operator()(BIGNUM *p) const { BN_free(p); }
};

using UniquePkey = std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>;
using UniqueX509 = std::unique_ptr<X509, X509Deleter>;
using UniqueBio = std::unique_ptr<BIO, BioDeleter>;
using UniqueBn = std::unique_ptr<BIGNUM, BnDeleter>;

std::string bytes_to_hex_lower(const uint8_t *data, size_t len)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = kHex[data[i] >> 4];
        out[i * 2 + 1] = kHex[data[i] & 0x0f];
    }
    return out;
}

std::string trim_ascii(std::string_view s)
{
    size_t begin = 0;
    while (begin < s.size() && (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '\r' || s[begin] == '\n')) {
        ++begin;
    }
    size_t end = s.size();
    while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return std::string(s.substr(begin, end - begin));
}

#if defined(_WIN32)
std::wstring utf8_to_wide(std::string_view text)
{
    if (text.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(std::wstring_view text)
{
    if (text.empty()) {
        return {};
    }
    const int needed =
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

void restrict_path_to_current_user(const std::filesystem::path &path)
{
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
    std::vector<uint8_t> buffer(size);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
        CloseHandle(token);
        return;
    }
    CloseHandle(token);

    const auto *user = reinterpret_cast<const TOKEN_USER *>(buffer.data());
    LPWSTR sid_str = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sid_str)) {
        return;
    }
    const std::wstring sddl = std::wstring(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;") + sid_str + L")";
    LocalFree(sid_str);

    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        return;
    }
    BOOL dacl_present = FALSE;
    PACL dacl = nullptr;
    BOOL dacl_defaulted = FALSE;
    if (GetSecurityDescriptorDacl(sd, &dacl_present, &dacl, &dacl_defaulted) && dacl_present && dacl != nullptr) {
        std::wstring target = path.wstring();
        SetNamedSecurityInfoW(target.data(), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, dacl,
                              nullptr);
    }
    LocalFree(sd);
}

bool read_windows_machine_guid(std::string &out)
{
    wchar_t value[128] = {};
    DWORD bytes = sizeof(value);
    const LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid",
                                        RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, value, &bytes);
    if (status != ERROR_SUCCESS || bytes <= sizeof(wchar_t)) {
        return false;
    }
    value[std::size(value) - 1] = L'\0';
    out = trim_ascii(wide_to_utf8(value));
    return !out.empty();
}

bool read_windows_smbios_uuid(std::array<uint8_t, 16> &uuid)
{
    const UINT size = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (size < 8 + 24 || size > (1u << 20)) {
        return false;
    }
    std::vector<uint8_t> raw(size);
    if (GetSystemFirmwareTable('RSMB', 0, raw.data(), size) != size) {
        return false;
    }
    // RawSMBIOSData 前 8 字节是头，其中偏移 4..7 是小端 table_length。
    const uint32_t table_len = static_cast<uint32_t>(raw[4]) | (static_cast<uint32_t>(raw[5]) << 8)
        | (static_cast<uint32_t>(raw[6]) << 16) | (static_cast<uint32_t>(raw[7]) << 24);
    const size_t end = std::min<size_t>(raw.size(), 8u + static_cast<size_t>(table_len));
    size_t pos = 8;
    while (pos + 4 <= end) {
        const uint8_t type = raw[pos];
        const uint8_t len = raw[pos + 1];
        if (len < 4 || pos + len > end) {
            break;
        }
        if (type == 1 && len >= 24) {
            std::memcpy(uuid.data(), raw.data() + pos + 8, 16);
            bool all_zero = true;
            bool all_ff = true;
            for (const uint8_t b : uuid) {
                if (b != 0x00) {
                    all_zero = false;
                }
                if (b != 0xff) {
                    all_ff = false;
                }
            }
            if (!all_zero && !all_ff) {
                return true;
            }
        }
        if (type == 127) {
            break;
        }
        // 跳过字符串区（以连续两个 0 结尾）。
        pos += len;
        while (pos + 1 < end && !(raw[pos] == 0 && raw[pos + 1] == 0)) {
            ++pos;
        }
        if (pos + 1 >= end) {
            break;
        }
        pos += 2;
    }
    return false;
}

bool read_windows_system_volume_serial(uint32_t &serial)
{
    wchar_t sys_dir[MAX_PATH] = {};
    const UINT len = GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (len < 3 || len >= MAX_PATH) {
        return false;
    }
    wchar_t root[4] = {sys_dir[0], L':', L'\\', L'\0'};
    DWORD vol_serial = 0;
    if (!GetVolumeInformationW(root, nullptr, 0, &vol_serial, nullptr, nullptr, nullptr, 0)) {
        return false;
    }
    serial = vol_serial;
    return serial != 0;
}
#endif

std::string format_decimal_id(const uint8_t digest[SHA256_DIGEST_LENGTH], size_t digits)
{
    // 把前 8 字节当无符号大端整数，映射到 [1, 10^digits - 1]，补前导零。
    // 最多支持到 18 位（10^18 < UINT64_MAX）；更长时拼接多轮摘要即可。
    const size_t clamped = std::clamp(digits, kMinDeviceIdDigits, kMaxDeviceIdDigits);
    std::string out;
    out.reserve(clamped);

    size_t remaining = clamped;
    uint8_t block[SHA256_DIGEST_LENGTH];
    std::memcpy(block, digest, sizeof(block));
    while (remaining > 0) {
        const size_t chunk = std::min<size_t>(remaining, 18);
        uint64_t mod = 1;
        for (size_t i = 0; i < chunk; ++i) {
            mod *= 10;
        }
        uint64_t val = 0;
        for (size_t i = 0; i < 8; ++i) {
            val = (val << 8) | block[i];
        }
        // 第一段避开全 0，确保整串不会出现 "000000000"。
        const uint64_t num = out.empty() ? ((val % (mod - 1)) + 1) : (val % mod);
        char buf[32] = {};
        std::snprintf(buf, sizeof(buf), "%0*llu", static_cast<int>(chunk), static_cast<unsigned long long>(num));
        out.append(buf, chunk);
        remaining -= chunk;
        if (remaining > 0) {
            SHA256(block, sizeof(block), block);
        }
    }
    return out;
}

bool generate_self_signed_cert(std::string &cert_pem, std::string &key_pem, std::string &fingerprint,
                               std::string &error)
{
    UniquePkey pkey(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256"));
    if (!pkey) {
        error = "EVP_PKEY_Q_keygen(EC, P-256) failed";
        return false;
    }

    UniqueX509 cert(X509_new());
    if (!cert) {
        error = "X509_new failed";
        return false;
    }

    // X.509 v3 (version = 2)
    if (X509_set_version(cert.get(), 2) != 1) {
        error = "X509_set_version failed";
        return false;
    }

    // 随机 128 位正数序列号
    uint8_t serial_bytes[16] = {};
    if (RAND_bytes(serial_bytes, sizeof(serial_bytes)) != 1) {
        error = "RAND_bytes failed";
        return false;
    }
    serial_bytes[0] &= 0x7f; // 保证非负
    if (serial_bytes[0] == 0) {
        serial_bytes[0] = 1;
    }
    UniqueBn serial_bn(BN_bin2bn(serial_bytes, sizeof(serial_bytes), nullptr));
    if (!serial_bn || !BN_to_ASN1_INTEGER(serial_bn.get(), X509_get_serialNumber(cert.get()))) {
        error = "failed to set certificate serial number";
        return false;
    }

    // 有效期：前移 1 天防时钟微偏，后延 20 年。
    if (!X509_gmtime_adj(X509_getm_notBefore(cert.get()), -86400L)
        || !X509_gmtime_adj(X509_getm_notAfter(cert.get()), 20L * 365L * 86400L)) {
        error = "failed to set certificate validity period";
        return false;
    }

    X509_NAME *name = X509_get_subject_name(cert.get());
    if (!name
        || X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("playfast-host"),
                                      -1, -1, 0)
            != 1
        || X509_set_issuer_name(cert.get(), name) != 1) {
        error = "failed to set certificate subject/issuer";
        return false;
    }

    if (X509_set_pubkey(cert.get(), pkey.get()) != 1) {
        error = "X509_set_pubkey failed";
        return false;
    }

    if (X509_sign(cert.get(), pkey.get(), EVP_sha256()) == 0) {
        error = "X509_sign failed";
        return false;
    }

    UniqueBio cert_bio(BIO_new(BIO_s_mem()));
    UniqueBio key_bio(BIO_new(BIO_s_mem()));
    if (!cert_bio || !key_bio || PEM_write_bio_X509(cert_bio.get(), cert.get()) != 1
        || PEM_write_bio_PrivateKey(key_bio.get(), pkey.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1) {
        error = "failed to serialize certificate or private key to PEM";
        return false;
    }

    char *cert_ptr = nullptr;
    const long cert_len = BIO_get_mem_data(cert_bio.get(), &cert_ptr);
    char *key_ptr = nullptr;
    const long key_len = BIO_get_mem_data(key_bio.get(), &key_ptr);
    if (cert_len <= 0 || key_len <= 0 || cert_ptr == nullptr || key_ptr == nullptr) {
        error = "empty PEM output";
        return false;
    }

    cert_pem.assign(cert_ptr, static_cast<size_t>(cert_len));
    key_pem.assign(key_ptr, static_cast<size_t>(key_len));
    fingerprint = compute_x509_fingerprint_hex(cert.get());
    return !fingerprint.empty();
}

bool validate_pem_keypair(const std::string &cert_pem, const std::string &key_pem, std::string &fingerprint)
{
    if (cert_pem.empty() || key_pem.empty()) {
        return false;
    }
    UniqueBio cert_bio(BIO_new_mem_buf(cert_pem.data(), static_cast<int>(cert_pem.size())));
    UniqueBio key_bio(BIO_new_mem_buf(key_pem.data(), static_cast<int>(key_pem.size())));
    if (!cert_bio || !key_bio) {
        return false;
    }
    UniqueX509 cert(PEM_read_bio_X509(cert_bio.get(), nullptr, nullptr, nullptr));
    UniquePkey pkey(PEM_read_bio_PrivateKey(key_bio.get(), nullptr, nullptr, nullptr));
    if (!cert || !pkey || X509_check_private_key(cert.get(), pkey.get()) != 1) {
        return false;
    }
    fingerprint = compute_x509_fingerprint_hex(cert.get());
    return fingerprint.size() == kCertFingerprintHexLen;
}

bool read_file_to_string(const std::filesystem::path &path, std::string &out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    if (!in.good() && !in.eof()) {
        return false;
    }
    out = ss.str();
    return true;
}

bool write_file_atomic(const std::filesystem::path &path, std::string_view content, bool restrict_acl,
                       std::string &error)
{
    std::filesystem::path tmp = path;
#if defined(_WIN32)
    tmp += "." + std::to_string(GetCurrentProcessId()) + ".tmp";
#else
    tmp += ".tmp";
#endif
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "failed to open temporary file for writing";
            return false;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            error = "failed to write identity file";
            return false;
        }
    }
#if defined(_WIN32)
    if (restrict_acl) {
        restrict_path_to_current_user(tmp);
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        error = "MoveFileExW failed with error " + std::to_string(err);
        return false;
    }
    if (restrict_acl) {
        restrict_path_to_current_user(path);
    }
#else
    (void)restrict_acl;
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        error = "rename failed: " + ec.message();
        return false;
    }
#endif
    return true;
}

bool parse_identity_conf(const std::string &text, std::string &device_id, std::string &access_code,
                         std::string &owner_secret)
{
    device_id.clear();
    access_code.clear();
    owner_secret.clear();
    std::istringstream ss(text);
    std::string line;
    while (std::getline(ss, line)) {
        const std::string trimmed = trim_ascii(line);
        if (trimmed.empty() || trimmed[0] == '#') {
            continue;
        }
        const size_t eq = trimmed.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = trim_ascii(std::string_view(trimmed).substr(0, eq));
        const std::string val = trim_ascii(std::string_view(trimmed).substr(eq + 1));
        if (key == "device_id") {
            device_id = val;
        } else if (key == "access_code") {
            access_code = val;
        } else if (key == "owner_secret") {
            owner_secret = val;
        }
    }
    return is_valid_device_id(device_id) && is_valid_access_code(access_code);
}

std::string serialize_identity_conf(const std::string &device_id, const std::string &access_code,
                                    const std::string &owner_secret)
{
    std::string out;
    out += "# playfast host identity (auto-generated, edit via playfast UI or API)\n";
    out += "version=1\n";
    out += "device_id=" + device_id + "\n";
    out += "access_code=" + access_code + "\n";
    if (!owner_secret.empty()) {
        out += "owner_secret=" + owner_secret + "\n";
    }
    return out;
}

std::filesystem::path utf8_to_path(const std::string &dir)
{
#if defined(_WIN32)
    return std::filesystem::path(utf8_to_wide(dir));
#else
    return std::filesystem::path(dir);
#endif
}

} // namespace

bool is_valid_device_id(std::string_view id)
{
    if (id.size() < kMinDeviceIdDigits || id.size() > kMaxDeviceIdDigits) {
        return false;
    }
    bool all_zero = true;
    for (const char c : id) {
        if (c < '0' || c > '9') {
            return false;
        }
        if (c != '0') {
            all_zero = false;
        }
    }
    return !all_zero;
}

bool is_valid_access_code(std::string_view code)
{
    if (code.size() != kAccessCodeLength) {
        return false;
    }
    for (const char c : code) {
        const bool is_digit = c >= '0' && c <= '9';
        const bool is_upper = c >= 'A' && c <= 'Z';
        const bool is_lower = c >= 'a' && c <= 'z';
        if (!is_digit && !is_upper && !is_lower) {
            return false;
        }
    }
    return true;
}

bool is_valid_owner_secret(std::string_view secret)
{
    if (!secret.starts_with("pfo_") || secret.size() != kOwnerSecretLength) {
        return false;
    }
    for (size_t i = 4; i < secret.size(); ++i) {
        const char c = secret[i];
        const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool is_valid_pairing_or_owner_secret(std::string_view code)
{
    return is_valid_access_code(code) || is_valid_owner_secret(code);
}

bool is_valid_cert_fingerprint(std::string_view fingerprint)
{
    if (fingerprint.size() != kCertFingerprintHexLen) {
        return false;
    }
    for (const char c : fingerprint) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::string normalize_fingerprint(std::string_view fingerprint)
{
    std::string out(fingerprint);
    for (char &c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string compute_x509_fingerprint_hex(const X509 *cert)
{
    if (cert == nullptr) {
        return {};
    }
    uint8_t digest[SHA256_DIGEST_LENGTH] = {};
    unsigned int len = 0;
    if (X509_digest(cert, EVP_sha256(), digest, &len) != 1 || len != SHA256_DIGEST_LENGTH) {
        return {};
    }
    return bytes_to_hex_lower(digest, len);
}

bool default_identity_dir(std::string &out, std::string &error)
{
#if defined(_WIN32)
    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        const std::filesystem::path dir = std::filesystem::path(buf) / L"playfast";
        out = wide_to_utf8(dir.wstring());
        return true;
    }
    len = GetEnvironmentVariableW(L"USERPROFILE", buf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        const std::filesystem::path dir = std::filesystem::path(buf) / L"AppData" / L"Local" / L"playfast";
        out = wide_to_utf8(dir.wstring());
        return true;
    }
    error = "neither LOCALAPPDATA nor USERPROFILE is set";
    return false;
#else
    const char *home = std::getenv("HOME");
    if (home == nullptr || home[0] == '\0') {
        error = "HOME is not set";
        return false;
    }
    out = std::string(home) + "/.config/playfast";
    return true;
#endif
}

std::string derive_machine_device_id(size_t digits)
{
    std::string material = "playfast-device-id-v1:";
    bool have_hw_signal = false;

#if defined(_WIN32)
    std::string machine_guid;
    if (read_windows_machine_guid(machine_guid)) {
        material += "guid=";
        material += machine_guid;
        material += ';';
        have_hw_signal = true;
    }
    std::array<uint8_t, 16> smbios_uuid{};
    if (read_windows_smbios_uuid(smbios_uuid)) {
        material += "smbios=";
        material += bytes_to_hex_lower(smbios_uuid.data(), smbios_uuid.size());
        material += ';';
        have_hw_signal = true;
    }
    uint32_t volume_serial = 0;
    if (read_windows_system_volume_serial(volume_serial)) {
        char hex[16] = {};
        std::snprintf(hex, sizeof(hex), "%08x", volume_serial);
        material += "vol=";
        material += hex;
        material += ';';
        have_hw_signal = true;
    }
#endif

    uint8_t digest[SHA256_DIGEST_LENGTH] = {};
    if (have_hw_signal) {
        SHA256(reinterpret_cast<const uint8_t *>(material.data()), material.size(), digest);
    } else {
        RAND_bytes(digest, sizeof(digest));
    }
    return format_decimal_id(digest, digits);
}

std::string generate_random_access_code()
{
    // 跳过 0/O、1/I/L，统一生成大写字母与数字，避免人工抄写混淆；底层接口仍兼容旧版 [0-9A-Za-z]。
    static constexpr char kAlphabet[] = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";
    constexpr size_t kAlphabetSize = sizeof(kAlphabet) - 1; // 31
    constexpr uint8_t kLimit = static_cast<uint8_t>(256 - (256 % kAlphabetSize));

    std::string code;
    code.reserve(kAccessCodeLength);
    while (code.size() < kAccessCodeLength) {
        uint8_t byte = 0;
        if (RAND_bytes(&byte, 1) != 1) {
            byte = static_cast<uint8_t>(code.size() * 37 + 13);
        }
        if (byte < kLimit) {
            code.push_back(kAlphabet[byte % kAlphabetSize]);
        }
    }
    return code;
}

std::string generate_random_owner_secret()
{
    static constexpr char kAlpha[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    constexpr size_t kAlphaLen = sizeof(kAlpha) - 1; // 62
    constexpr uint8_t kLimit = 248;                  // floor(256 / 62) * 62
    std::string out = "pfo_";
    out.reserve(kOwnerSecretLength);
    uint8_t pool[64]{};
    while (out.size() < kOwnerSecretLength) {
        if (RAND_bytes(pool, sizeof(pool)) != 1) {
            for (size_t i = 0; i < sizeof(pool); ++i) {
                pool[i] = static_cast<uint8_t>((out.size() + i) * 41u + 17u);
            }
        }
        for (uint8_t b : pool) {
            if (b < kLimit) {
                out.push_back(kAlpha[b % kAlphaLen]);
                if (out.size() == kOwnerSecretLength) {
                    break;
                }
            }
        }
    }
    return out;
}

bool generate_ephemeral_identity(HostIdentity &out, std::string &error)
{
    out = {};
    if (!generate_self_signed_cert(out.cert_pem, out.key_pem, out.cert_fingerprint, error)) {
        return false;
    }
    uint8_t rand_seed[SHA256_DIGEST_LENGTH] = {};
    if (RAND_bytes(rand_seed, sizeof(rand_seed)) != 1) {
        error = "RAND_bytes failed";
        return false;
    }
    out.device_id = format_decimal_id(rand_seed, kDefaultDeviceIdDigits);
    out.access_code = generate_random_access_code();
    out.owner_secret = generate_random_owner_secret();
    return true;
}

bool load_or_create_host_identity(const std::string &dir, HostIdentity &out, std::string &error)
{
    out = {};
    std::string resolved_dir = dir;
    if (resolved_dir.empty()) {
        if (!default_identity_dir(resolved_dir, error)) {
            return false;
        }
    }

    const std::filesystem::path base = utf8_to_path(resolved_dir);
    std::error_code ec;
    const bool existed = std::filesystem::exists(base, ec);
    std::filesystem::create_directories(base, ec);
    if (ec) {
        error = "failed to create identity directory \"" + resolved_dir + "\": " + ec.message();
        return false;
    }
#if defined(_WIN32)
    if (!existed) {
        restrict_path_to_current_user(base);
    }
#else
    (void)existed;
#endif

    const std::filesystem::path conf_path = base / "identity.conf";
    const std::filesystem::path cert_path = base / "host_cert.pem";
    const std::filesystem::path key_path = base / "host_key.pem";

    // 1. 加载或生成设备 ID + 校验码（若本地留存旧版不足 9 位的 ID，自动升级为 9 位并保留原有效配对码）。
    std::string conf_text;
    if (read_file_to_string(conf_path, conf_text)
        && parse_identity_conf(conf_text, out.device_id, out.access_code, out.owner_secret)) {
        // 已持久化，原样沿用；若旧版 identity.conf 尚无 owner_secret 则平滑补齐并原子落盘。
        if (!is_valid_owner_secret(out.owner_secret)) {
            out.owner_secret = generate_random_owner_secret();
            const std::string serialized = serialize_identity_conf(out.device_id, out.access_code, out.owner_secret);
            if (!write_file_atomic(conf_path, serialized, true, error)) {
                return false;
            }
        }
    } else {
        out.device_id = derive_machine_device_id(kDefaultDeviceIdDigits);
        if (!is_valid_access_code(out.access_code)) {
            out.access_code = generate_random_access_code();
        }
        if (!is_valid_owner_secret(out.owner_secret)) {
            out.owner_secret = generate_random_owner_secret();
        }
        const std::string serialized = serialize_identity_conf(out.device_id, out.access_code, out.owner_secret);
        if (!write_file_atomic(conf_path, serialized, true, error)) {
            return false;
        }
        log(PF_LOG_INFO, "identity: initialized persistent host identity (device_id=%s)", out.device_id.c_str());
    }

    // 2. 加载或生成自签 ECDSA P-256 证书 + 私钥。
    std::string cert_pem;
    std::string key_pem;
    std::string fingerprint;
    if (read_file_to_string(cert_path, cert_pem) && read_file_to_string(key_path, key_pem)
        && validate_pem_keypair(cert_pem, key_pem, fingerprint)) {
        out.cert_pem = std::move(cert_pem);
        out.key_pem = std::move(key_pem);
        out.cert_fingerprint = std::move(fingerprint);
    } else {
        if (!generate_self_signed_cert(out.cert_pem, out.key_pem, out.cert_fingerprint, error)) {
            return false;
        }
        if (!write_file_atomic(cert_path, out.cert_pem, false, error)
            || !write_file_atomic(key_path, out.key_pem, true, error)) {
            return false;
        }
        log(PF_LOG_INFO, "identity: generated persistent ECDSA P-256 certificate (fp=%.16s...)",
            out.cert_fingerprint.c_str());
    }

    return true;
}

bool update_host_identity(const std::string &dir, const std::string *new_device_id,
                          const std::string *new_access_code, HostIdentity &out, std::string &error)
{
    if (new_device_id != nullptr && !is_valid_device_id(*new_device_id)) {
        error = "device_id must be 9..32 ASCII digits and not all zeros";
        return false;
    }
    if (new_access_code != nullptr && !is_valid_access_code(*new_access_code)) {
        error = "access_code must be exactly 8 ASCII alphanumeric characters";
        return false;
    }

    std::string resolved_dir = dir;
    if (resolved_dir.empty()) {
        if (!default_identity_dir(resolved_dir, error)) {
            return false;
        }
    }
    if (!load_or_create_host_identity(resolved_dir, out, error)) {
        return false;
    }

    bool changed = false;
    if (new_device_id != nullptr && out.device_id != *new_device_id) {
        out.device_id = *new_device_id;
        changed = true;
    }
    if (new_access_code != nullptr && out.access_code != *new_access_code) {
        out.access_code = *new_access_code;
        changed = true;
    }

    if (changed) {
        const std::filesystem::path conf_path = utf8_to_path(resolved_dir) / "identity.conf";
        const std::string serialized = serialize_identity_conf(out.device_id, out.access_code, out.owner_secret);
        if (!write_file_atomic(conf_path, serialized, true, error)) {
            return false;
        }
    }
    return true;
}

bool build_host_enrollment_proof(const HostIdentity &id, std::string_view canonical_username, uint64_t timestamp_ms,
                                 std::string &out_pubkey_hex, std::string &out_sig_hex, std::string &error)
{
    if (id.cert_pem.empty() || id.key_pem.empty() || !is_valid_device_id(id.device_id)
        || !is_valid_cert_fingerprint(id.cert_fingerprint)) {
        error = "incomplete host identity for enrollment proof";
        return false;
    }
    UniqueBio cbio(BIO_new_mem_buf(id.cert_pem.data(), static_cast<int>(id.cert_pem.size())));
    UniqueX509 cert(cbio ? PEM_read_bio_X509(cbio.get(), nullptr, nullptr, nullptr) : nullptr);
    UniquePkey pub(cert ? X509_get_pubkey(cert.get()) : nullptr);
    uint8_t pub_raw[65]{};
    size_t pub_len = 0;
    if (!pub
        || EVP_PKEY_get_octet_string_param(pub.get(), OSSL_PKEY_PARAM_PUB_KEY, pub_raw, sizeof(pub_raw), &pub_len) != 1
        || pub_len != sizeof(pub_raw) || pub_raw[0] != 0x04) {
        error = "failed to extract uncompressed P-256 public key";
        return false;
    }

    UniqueBio kbio(BIO_new_mem_buf(id.key_pem.data(), static_cast<int>(id.key_pem.size())));
    UniquePkey priv(kbio ? PEM_read_bio_PrivateKey(kbio.get(), nullptr, nullptr, nullptr) : nullptr);
    if (!priv) {
        error = "failed to load host private key";
        return false;
    }

    const std::string fp_lower = normalize_fingerprint(id.cert_fingerprint);
    std::string tbs = "PF-DEV-ENROLL-v1|";
    tbs += canonical_username;
    tbs += '|';
    tbs += id.device_id;
    tbs += '|';
    tbs += fp_lower;
    tbs += '|';
    tbs += std::to_string(timestamp_ms);

    struct MdDeleter {
        void operator()(EVP_MD_CTX *p) const { EVP_MD_CTX_free(p); }
    };
    std::unique_ptr<EVP_MD_CTX, MdDeleter> mctx(EVP_MD_CTX_new());
    size_t sig_len = 0;
    if (!mctx || EVP_DigestSignInit(mctx.get(), nullptr, EVP_sha256(), nullptr, priv.get()) != 1
        || EVP_DigestSign(mctx.get(), nullptr, &sig_len, reinterpret_cast<const uint8_t *>(tbs.data()), tbs.size()) != 1
        || sig_len == 0 || sig_len > 128) {
        error = "EVP_DigestSignInit failed";
        return false;
    }
    std::vector<uint8_t> sig(sig_len);
    if (EVP_DigestSign(mctx.get(), sig.data(), &sig_len, reinterpret_cast<const uint8_t *>(tbs.data()), tbs.size())
        != 1) {
        error = "EVP_DigestSign failed";
        return false;
    }
    sig.resize(sig_len);
    out_pubkey_hex = bytes_to_hex_lower(pub_raw, sizeof(pub_raw));
    out_sig_hex = bytes_to_hex_lower(sig.data(), sig.size());
    return true;
}

} // namespace pf::net
