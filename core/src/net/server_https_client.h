// 跨平台轻量 HTTPS/HTTP 1.1 客户端（标准系统根证书 CA 校验 + 本地反代/测试纯 HTTP）。
//
// 安全语义：
//   1. 公网域名（use_tls = true）：默认连接 443 端口，严格验证操作系统根证书库（Windows ROOT / Linux CA / Android Conscrypt）
//      及 X.509 域名/IP SAN 匹配（如 Caddy 自动签发的 Let's Encrypt 证书）；
//   2. 本地回环或显式 http://（use_tls = false）：供反代后端调试或本地自动化测试使用。
#pragma once

#include "client/json_lite.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pf::net {

struct HttpsRequestOptions {
    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string method = "GET";
    std::string path = "/";
    std::string body;
    std::string content_type = "application/json; charset=utf-8";
    std::string bearer_token;

    uint32_t connect_timeout_ms = 5000;
    uint32_t total_timeout_ms = 10000;
    size_t max_response_bytes = 2u * 1024u * 1024u;
};

struct HttpsResponse {
    bool transport_ok = false; // TCP (+ TLS) + HTTP 响应完整读取成功
    int status_code = 0;       // HTTP 状态码（如 200 / 401 / 403）
    std::string content_type;
    std::string body;
    bool ca_verified = false;  // use_tls == true 时已通过系统根证书链 + 域名校验

    std::string error_code;    // 机器可读错误码
    std::string error;         // 面向用户的可读错误说明
};

// 执行单次短连接 HTTPS/HTTP 1.1 请求。transport_ok == true 时返回 true（HTTP 4xx/5xx 仍返回 true，由 status_code 判断）。
bool https_request(const HttpsRequestOptions &opts, HttpsResponse &out_resp);

// JSON API 便捷封装：自动解析 pf::json::Value；仅当 transport_ok 且 status_code 为 2xx 且响应为合法 JSON 时返回 true。
bool https_json_request(const HttpsRequestOptions &opts, pf::json::Value &out_json, HttpsResponse &out_raw);

// URL 路径查询参数百分号编码辅助。
std::string url_encode_component(std::string_view raw);

} // namespace pf::net
