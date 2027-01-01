// 本机被控端的持久身份：
//   - device_id：9..32 位纯数字（默认 9 位，支持未来在线机器增多后扩充位数；
//     首次按本机硬件/系统信息确定性派生，留给未来信令服务器做唯一性校验与冲突分配，
//     落盘后除非手动修改或服务器重分配，一直保持不变）。
//   - access_code：8 位数字/英文校验码（首次 CSPRNG 随机生成，支持手动自定义修改）。
//   - cert_pem / key_pem / cert_fingerprint：本机长期自签 ECDSA P-256 X.509 证书与私钥。
//
// 本机回环与单元测试走 generate_ephemeral_identity()，纯内存生成，不碰磁盘。
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

struct x509_st;
using X509 = struct x509_st;

namespace pf::net {

constexpr size_t kMinDeviceIdDigits = 9;
constexpr size_t kMaxDeviceIdDigits = 32;
constexpr size_t kDefaultDeviceIdDigits = 9;
constexpr size_t kAccessCodeLength = 8;
constexpr size_t kOwnerSecretLength = 32; // "pfo_" + 28 Base62 chars
constexpr size_t kCertFingerprintHexLen = 64;

struct HostIdentity {
    std::string device_id;        // 9..32 位纯数字（保留前导零）
    std::string access_code;      // 8 位 ASCII 字母/数字
    std::string owner_secret;     // 32 位持久同账号免配对密钥（"pfo_" + 28 Base62，旋转 access_code 时保持不变）
    std::string cert_pem;         // 自签 ECDSA P-256 证书 PEM
    std::string key_pem;          // PKCS#8 私钥 PEM
    std::string cert_fingerprint; // 64 位小写十六进制 SHA-256 指纹
};

// 格式校验。
bool is_valid_device_id(std::string_view id);
bool is_valid_access_code(std::string_view code);
bool is_valid_owner_secret(std::string_view secret);
bool is_valid_pairing_or_owner_secret(std::string_view code);
bool is_valid_cert_fingerprint(std::string_view fingerprint);
std::string normalize_fingerprint(std::string_view fingerprint);

// 计算一张 X.509 证书 DER 编码的 SHA-256 指纹（64 位小写十六进制）。
std::string compute_x509_fingerprint_hex(const X509 *cert);

// 返回默认本机持久化目录（Windows: %LOCALAPPDATA%\playfast）。
bool default_identity_dir(std::string &out, std::string &error);

// 从本机硬件/系统信息确定性派生 digits 位纯数字 ID（9..18 位，不含全零）。
// 硬件信息全取不到时自动退回 OpenSSL CSPRNG。
std::string derive_machine_device_id(size_t digits = kDefaultDeviceIdDigits);

// 用 OpenSSL CSPRNG 生成 8 位易读随机校验码（小写字母 + 数字，跳过易混淆字符 0/1/i/l/o）。
std::string generate_random_access_code();
std::string generate_random_owner_secret();

// 纯内存生成临时身份（含 ECDSA P-256 证书、随机 8 位校验码、派生/随机 9 位 ID），不写磁盘。
bool generate_ephemeral_identity(HostIdentity &out, std::string &error);

// 从 dir 加载本机持久身份；缺少 identity.conf 或证书/私钥时自动创建并原子落盘。
// dir 为空字符串时自动取 default_identity_dir()。
bool load_or_create_host_identity(const std::string &dir, HostIdentity &out, std::string &error);

// 修改并持久化保存 device_id 和/或 access_code（传 nullptr 表示保持原值不变）。
bool update_host_identity(const std::string &dir, const std::string *new_device_id,
                          const std::string *new_access_code, HostIdentity &out, std::string &error);

// 生成设备绑定至账号时的 ECDSA P-256 持有证明签名（防止他人抢绑已知 device_id）。
bool build_host_enrollment_proof(const HostIdentity &id, std::string_view canonical_username, uint64_t timestamp_ms,
                                 std::string &out_pubkey_hex, std::string &out_sig_hex, std::string &error);

} // namespace pf::net
