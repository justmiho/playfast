// playfast-server 零外部依赖原生 OpenSSL SMTP/SMTPS 邮件发送客户端（支持 Google Gmail 465 SSL / 587 STARTTLS 应用专用密码）。
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace pf::srv {

struct SmtpSettings {
    std::string host = "smtp.gmail.com";
    uint16_t port = 465;
    std::string security = "smtps"; // "smtps" (465 隐式 TLS) | "starttls" (587 显式升级) | "none" (仅限 127.0.0.1 测试)
    std::string sender_email;
    std::string sender_name = "Playfast";
    std::string username;           // 留空时默认与 sender_email 相同（适配 Gmail）
    std::string app_password;       // Google 16 位应用专用密码（自动兼容带空格粘贴）或标准 SMTP 密码

    bool is_configured() const
    {
        if (host.empty() || port == 0 || sender_email.empty()) {
            return false;
        }
        if (security == "none" && (host == "127.0.0.1" || host == "::1" || host == "localhost")) {
            return true;
        }
        return !app_password.empty();
    }
};

// 发送 6 位数字注册邮箱验证码（5 分钟有效）。
bool send_smtp_verification_code(const SmtpSettings &cfg, std::string_view recipient_email, std::string_view code6,
                                 std::string &out_error);

// 发送后台邮件服务连通性测试邮件。
bool send_smtp_test_email(const SmtpSettings &cfg, std::string_view recipient_email, std::string &out_error);

} // namespace pf::srv
