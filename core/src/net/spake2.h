// RFC 9382 SPAKE2（NIST P-256），并将 TLS 1.3 exporter 编入转录做通道绑定。
//
// 作用：前端只需要输入简短的 8 位校验码（不需要抄写 64 位证书指纹），即可在自签证书 TLS 1.3 上同时防：
//   - 被动窃听（TLS 1.3 + SPAKE2 临时密钥）
//   - 主动中间人 MITM（中间人两段 TLS 握手的 exporter 不同，双方确认 MAC 必然失败）
//   - 离线字典爆破（SPAKE2 每次握手只能做 1 次在线猜测，配合被控端限速挡住在线爆破）
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pf::net {

class Spake2Session {
public:
    enum class Role {
        client,
        host,
    };

    static constexpr size_t kPointSize = 33;   // SEC1 compressed P-256 point
    static constexpr size_t kConfirmSize = 32; // HMAC-SHA256
    static constexpr size_t kSecretSize = 32;  // derived session secret

    Spake2Session() = default;
    ~Spake2Session();
    Spake2Session(const Spake2Session &) = delete;
    Spake2Session &operator=(const Spake2Session &) = delete;

    // 第一步：用 access_code 派生标量 w 并生成己方临时点（pA 或 pB）。
    bool start(Role role, std::string_view access_code, uint8_t out_pub[kPointSize], std::string &error);

    // 第二步：收到对端临时点后，结合本条 TLS 1.3 握手的 32 字节 exporter 和被控端 device_id，
    // 算出己方确认 MAC、期望对端发来的确认 MAC，以及可混入媒体密钥的 32 字节会话密钥。
    // 调用完后内部私钥标量立刻清零。
    bool finish(const uint8_t peer_pub[kPointSize], const uint8_t tls_exporter[32], std::string_view host_device_id,
                uint8_t out_local_confirm[kConfirmSize], uint8_t out_expected_peer_confirm[kConfirmSize],
                uint8_t out_session_secret[kSecretSize], std::string &error);

    // 恒定时间比对两个 32 字节确认 MAC。
    static bool verify_confirm(const uint8_t expected[kConfirmSize], const uint8_t received[kConfirmSize]);

    void reset();

private:
    Role role_ = Role::client;
    bool started_ = false;
    std::array<uint8_t, 32> scalar_bytes_{}; // x (client) 或 y (host)，大端
    std::array<uint8_t, 32> w_bytes_{};      // 密码派生标量 w，大端
    std::array<uint8_t, kPointSize> local_pub_{};
};

} // namespace pf::net
