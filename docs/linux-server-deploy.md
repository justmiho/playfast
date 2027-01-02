# Playfast Linux 服务器部署指南

`playfast-server` 是 Playfast 的独立跨平台账号网关、信令与 4 字节裸 UDP 中继服务端。Linux 发布版采用全静态 musl 链接，单文件即可运行，无需在目标服务器上安装 OpenSSL、Qt 或其他运行库。

## 架构概览

- **Web 门户与 API（TCP HTTP）**：默认监听 `127.0.0.1:36882`，由 **Caddy** 或 **Nginx** 反向代理并自动签发 Let's Encrypt 正规 HTTPS 证书（公网仅暴露 `TCP 443`）。客户端走系统根证书库直接连接域名（如 `pf.example.com`），无需手工配置证书指纹或服务器密钥。
- **信令与 4B 零拷贝中继（UDP）**：默认监听 `0.0.0.0:36881`，同时承载 `pfc_...` 凭据信令（非法探测包 0 字节静默丢弃）、NAT 穿透打洞与 4 字节头裸 UDP 中继（远程桌面媒体流全程由 QUIC TLS 1.3 + AES-256-GCM 端到端加密保护）。
- **注册与安全默认策略**：全新安装默认采用**邀请码注册（`invite_only`）**，且**初始不预置任何邀请码**；仅自动初始化内置管理员账号 `admin`。管理员登录网页后台后可按需生成邀请码、管理或删除用户、配置限速，以及可选开启 Gmail SMTP 6 位注册邮箱验证码；普通用户亦可在网页端或客户端「设置 → 网络」中自助注销账号。
- **支持架构**：`linux-x86_64` 与 `linux-aarch64`。

## 1. 一键安装（systemd / OpenRC）

### 在线或离线运行 `install-server.sh`

将发布包中的 `install-server.sh` 与对应架构的 `playfast-server-<版本>-linux-x86_64.tar.gz`（或 `aarch64`）上传至服务器同一目录，执行：

```bash
sudo bash ./install-server.sh \
  --port 36881 \
  --http-bind 127.0.0.1 \
  --http-port 36882 \
  --public-ip <你的服务器公网IPv4>
```

若已发布至 GitHub Releases，也可直接在线安装（自动匹配架构并校验 `manifest.json` SHA-256）：

```bash
curl -fsSL https://github.com/justmiho/playfast/releases/latest/download/install-server.sh \
  | sudo bash -s -- --port 36881 --public-ip <你的服务器公网IPv4>
```

脚本会自动完成：
1. 安装二进制到 `/usr/local/bin/playfast-server`
2. 写入启动参数配置 `/etc/playfast-server/server.env` 与数据目录 `/var/lib/playfast-server`（权限 `0700`）
3. 注册并启动 `playfast-server` 开机自启服务

### Docker Compose 部署（可选）

使用仓库 `scripts/packaging/server/docker-compose.yml` 启动：

```bash
cd scripts/packaging/server
docker compose up -d
```

## 2. 查看与重置初始管理员（`admin`）账号密码

首次启动并创建 `/var/lib/playfast-server/auth_store.json` 时，服务端会自动创建管理员账号 **`admin`**，随机生成 `pfa_...` 高强度初始密码，并**仅在首次启动日志中打印一次明文**（后续重启不会重复打印明文密码）：

```text
========================================================================
  PLAYFAST SERVER INITIALIZED (ADMIN ACCOUNT)
------------------------------------------------------------------------
  HTTP Backend  : http://127.0.0.1:36882/ (place behind Caddy / Nginx HTTPS)
  Admin User    : admin
  Admin Password: pfa_xxxxxxxxxxxxxxxx
  Auth Store    : /var/lib/playfast-server/auth_store.json
========================================================================
```

- **systemd 部署查看初始密码**：
  ```bash
  sudo journalctl -u playfast-server | grep -A 8 "ADMIN ACCOUNT"
  ```
- **Docker 部署查看初始密码**：
  ```bash
  docker logs playfast-server 2>&1 | grep -A 8 "ADMIN ACCOUNT"
  ```
- **安装前预先指定管理员密码**：可在执行 `install-server.sh` 时传入 `--admin-password '<至少8位密码>'`，或在 Docker 中设置环境变量 `PF_ADMIN_PASSWORD`。
- **忘记管理员密码时重置**：
  ```bash
  sudo systemctl stop playfast-server
  sudo /usr/local/bin/playfast-server \
    --data-dir /var/lib/playfast-server \
    --reset-admin-password \
    --duration 1
  sudo systemctl start playfast-server
  ```
  终端会打印新生成的 `admin` 密码（也可额外加上 `--admin-password '<新密码>'` 指定为固定密码），登录后可在网页门户「我的设备 → 修改密码」中随时修改。

## 3. 配置 Caddy / Nginx HTTPS 反向代理与防火墙

### 放行防火墙与云安全组

公网仅需放行 **`TCP 443`**（HTTPS 门户与 API，以及 `TCP 80` 供 ACME 自动续期）和 **`UDP 36881`**（信令与 4B 中继），**切勿**将内部 `127.0.0.1:36882` 直接暴露到公网：

```bash
# Ubuntu / Debian (ufw)
sudo ufw allow 80/tcp
sudo ufw allow 443/tcp
sudo ufw allow 36881/udp
```

> **Cloudflare DNS 提示**：若域名托管在 Cloudflare，请将子域名（如 `pf.example.com`）设为 **仅 DNS（灰色云朵 DNS Only）**，以便客户端能够直接访问同一域名的 `UDP 36881` 信令与中继端口。

### Caddy 配置示例（推荐，自动签发与续期证书）

在 `/etc/caddy/Caddyfile` 中添加（Caddy 默认支持长轮询流式响应，直接反代即可）：

```caddyfile
pf.example.com {
    reverse_proxy 127.0.0.1:36882
}
```

重载 Caddy：

```bash
sudo systemctl reload caddy
```

### Nginx 配置示例

若使用 Nginx，请为 `/api/v1/devices/mine` 设备状态长轮询设置大于 30 秒的读取超时并关闭代理缓冲：

```nginx
server {
    listen 443 ssl http2;
    server_name pf.example.com;

    ssl_certificate     /etc/letsencrypt/live/pf.example.com/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/pf.example.com/privkey.pem;

    location / {
        proxy_pass http://127.0.0.1:36882;
        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_set_header X-Real-IP $remote_addr;
        proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
        proxy_set_header X-Forwarded-Proto $scheme;
        proxy_buffering off;
        proxy_read_timeout 65s;
    }
}
```

## 4. 网页后台初始化、邀请码与可选 Gmail 邮箱验证码

浏览器访问 `https://pf.example.com/`，使用 `admin` 与初始密码登录：

1. **生成注册邀请码**：
   - 默认策略为**邀请码注册**且初始列表为空。
   - 进入「邀请码」页签，按需设置生成数量、单码可用次数与有效期，点击「生成邀请码」，在列表中点击「复制邀请码」即可发给需要注册的用户。
2. **用户与设备管理**：
   - 在「用户管理」中可手动创建账号、禁用/启用账号、重置密码、调整单会话中继带宽上限或**删除**普通用户（删除用户会同步解绑其名下设备并即时断开活跃连接）。
   - 普通用户登录后可在网页「我的设备」或桌面/Android 客户端「设置 → 网络」中验证当前密码后自助**注销账号**。
3. **可选开启 Google 邮箱（Gmail SMTP）注册验证码**：
   - 在 Google 账号开启两步验证后生成 16 位「应用专用密码」。
   - 进入网页后台「注册与邮件 → Google 邮箱 (Gmail SMTP) 验证码服务」，点击「填入 Gmail 默认参数」（`smtp.gmail.com`、端口 `465`、`SSL/TLS`），填入发件 Gmail 地址与 16 位应用专用密码，保存并点击「发送测试邮件」确认收信正常。
   - 勾选上方「开启注册邮箱验证码」并点击「保存策略」，此后新用户注册时需先获取并验证 6 位邮箱验证码。

## 5. 常用命令行参数

| 参数 | 默认值 | 说明 |
|---|---|---|
| `-p, --port <1..65535>` | `36881` | 单端口信令 + 4B 裸 UDP 中继监听端口 |
| `--bind <ipv4>` | `0.0.0.0` | UDP 信令与中继绑定的 IPv4 地址 |
| `--http-bind <ipv4>` | `127.0.0.1` | 本地 HTTP 网页与 API 绑定地址（供 Caddy/Nginx 反代） |
| `--http-port <1..65535>` | `36882` | 本地 HTTP 网页与 API 监听端口 |
| `--data-dir <dir>` | `./data` | `auth_store.json` 持久化数据目录 |
| `--admin-password <pw>` | 自动生成 | 首次初始化（或配合 `--reset-admin-password`）时指定 `admin` 密码 |
| `--reset-admin-password` | 关闭 | 重置内置 `admin` 密码并在日志打印新密码 |
| `--public-ip <ipv4>` | 自动 | NAT 后云主机显式通告公网 IPv4（写入中继地址） |
| `--max-session-kbps <kbps>` | `20000` | 全局默认单会话中继带宽上限（`0` 表示不限速） |
| `--workers <n>` | 按 CPU 核数 | 中继工作线程数（Linux 自动启用 `SO_REUSEPORT` + `CBPF` + `recvmmsg`） |
| `--light` | 关闭 | 小内存云主机轻量模式（1024 中继槽位 / 4 MiB 套接字缓冲） |
| `--stats-interval <sec>` | `30` | 统计日志输出间隔秒数（`0` 关闭周期统计） |

## 6. 客户端连接与平滑升级

- **客户端使用**：打开 Windows 或 Android 客户端，首次点击右上角「填写中转服务器」（或进入「设置 → 网络」）保存服务器域名（如 `pf.example.com`），随后点击右上角「登录」使用邮箱注册（填写管理员分发的邀请码）或直接登录。同一账号下的电脑会自动同步在线状态，点击即可免配对码直控；不同账号之间可通过 9 位控制码 + 8 位配对码连接。
- **平滑升级服务端**：直接在新版本发布包目录再次执行 `sudo bash ./install-server.sh`（或停止服务替换 `/usr/local/bin/playfast-server` 后重启），`/var/lib/playfast-server/auth_store.json` 中的账号、设备绑定与策略配置会自动完整保留。
