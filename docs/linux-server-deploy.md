# Playfast Linux 服务器部署指南

`playfast-server` 是 Playfast 的独立跨平台信令与 4 字节裸 UDP 中继服务端。Linux 发布版采用全静态 musl 链接，无需在目标服务器上安装 OpenSSL、Qt 或其他运行库，单文件即可运行。

- 默认单端口：`UDP 36881`（同时承载公网信令、NAT 穿透与 4 字节裸 UDP 中继）
- 鉴权机制：防探测黑洞密钥（`server.key`），未携带正确密钥的探测包静默丢弃
- 支持架构：`linux-x86_64` 与 `linux-aarch64`

> 下文以 `/root/playfast-server-linux-aarch64` 路径为例；若为 `x86_64` 架构，将目录名替换为 `playfast-server-linux-x86_64` 即可。

---

## 1. 上传并准备目录

将发布包 `playfast-server-linux-aarch64.tar.gz`（或 `playfast-server-linux-x86_64.tar.gz`）上传到服务器 `/root` 目录并解压：

```bash
cd /root
tar xzf playfast-server-linux-aarch64.tar.gz
chmod +x /root/playfast-server-linux-aarch64/playfast-server
mkdir -p /root/playfast-server-linux-aarch64/data
```

确认程序可正常执行：

```bash
/root/playfast-server-linux-aarch64/playfast-server --help
```

---

## 2. 配置服务器密钥（`server.key`）

服务端密钥保存在 `--data-dir` 目录下的 `server.key` 文件中：

- **方式一：首次启动自动生成（推荐全新部署）**
  不预先创建 `server.key`，首次启动时服务端会自动生成高熵 `pfk_...` 密钥写入 `data/server.key`（权限 `0600`），并**仅在首次启动日志中打印一次明文**；后续重启均静默加载，仅打印公开 `key_id`。

- **方式二：使用已有密钥（需与已编译/已配置的客户端保持一致）**
  在启动服务前手动写入并限制文件权限：
  ```bash
  printf '%s\n' 'pfk_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx' > /root/playfast-server-linux-aarch64/data/server.key
  chmod 600 /root/playfast-server-linux-aarch64/data/server.key
  ```

- **轮换密钥**：如需废弃旧密钥并重新生成，可先停止服务后执行一次：
  ```bash
  /root/playfast-server-linux-aarch64/playfast-server \
    --data-dir /root/playfast-server-linux-aarch64/data \
    --reset-key --duration 1
  ```
  记录日志中打印的新密钥后，重新启动后台服务即可。

---

## 3. 放行防火墙与云安全组

必须在**云厂商安全组**及**系统防火墙**中同时放行 **UDP 36881**（若修改了 `--port`，放行对应 UDP 端口）：

```bash
# Ubuntu / Debian (ufw)
ufw allow 36881/udp

# CentOS / Rocky / AlmaLinux (firewalld)
firewall-cmd --permanent --add-port=36881/udp
firewall-cmd --reload

# iptables
iptables -I INPUT -p udp --dport 36881 -j ACCEPT
```

---

## 4. 配置开机自启

### 方式 A：systemd（Ubuntu / Debian / CentOS / Rocky / AlmaLinux 等）

1. 创建服务单元文件 `/etc/systemd/system/playfast-server.service`：

```bash
cat > /etc/systemd/system/playfast-server.service <<'EOF'
[Unit]
Description=Playfast Signaling & UDP Relay Server
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
WorkingDirectory=/root/playfast-server-linux-aarch64
ExecStart=/root/playfast-server-linux-aarch64/playfast-server --bind 0.0.0.0 --port 36881 --data-dir /root/playfast-server-linux-aarch64/data
Restart=always
RestartSec=3
LimitNOFILE=65536

[Install]
WantedBy=multi-user.target
EOF
```

2. 重载配置、启用开机自启并立即启动：

```bash
systemctl daemon-reload
systemctl enable --now playfast-server
```

3. 常用管理命令：

```bash
# 查看服务状态
systemctl status playfast-server

# 实时查看日志（首次自动生成的 server.key 也会输出在此）
journalctl -u playfast-server -f

# 查看最近 100 行日志
journalctl -u playfast-server -n 100 --no-pager

# 重启 / 停止 / 取消开机自启
systemctl restart playfast-server
systemctl stop playfast-server
systemctl disable playfast-server
```

### 方式 B：OpenRC（Alpine Linux）

```sh
cat > /etc/init.d/playfast-server <<'EOF'
#!/sbin/openrc-run

name="playfast-server"
command="/root/playfast-server-linux-aarch64/playfast-server"
command_args="--bind 0.0.0.0 --port 36881 --data-dir /root/playfast-server-linux-aarch64/data"
directory="/root/playfast-server-linux-aarch64"
command_background=true
pidfile="/run/${RC_SVCNAME}.pid"
error_log="/var/log/playfast-server.log"

depend() {
    need net
}
EOF

chmod +x /etc/init.d/playfast-server
rc-update add playfast-server default
rc-service playfast-server start
```

---

## 5. 常用启动参数

| 参数 | 默认值 | 说明 |
|---|---|---|
| `-p, --port <1..65535>` | `36881` | 单端口信令 + 裸 UDP 中继监听端口 |
| `--bind <ipv4>` | `0.0.0.0` | 本地绑定的 IPv4 地址 |
| `--data-dir <dir>` | `./data` | `server.key` 与 `devices.tab` 持久化目录 |
| `--reset-key` | 关闭 | 重新生成 `server.key` 并打印一次明文后继续运行 |
| `--max-session-kbps <kbps>` | `20000` | 单会话中继带宽上限（`0` 表示不限速） |
| `--workers <n>` | 按 CPU 核数 | 中继工作线程数（Linux 自动启用 `SO_REUSEPORT` + `CBPF` + `recvmmsg`） |
| `--public-ip <ipv4>` | 自动 | NAT 后云服务器可显式通告公网 IPv4 |
| `--stats-interval <sec>` | `30` | 统计日志输出间隔秒数（`0` 关闭周期统计） |
| `--duration <sec>` | `0` | 运行指定秒数后退出（`0` 常驻运行，主要用于测试） |

---

## 6. 升级替换服务端

覆盖新版本二进制时建议先停服再替换，数据目录 `data/` 保持不动即可保留原 `server.key` 与设备表：

```bash
systemctl stop playfast-server
cp /path/to/new/playfast-server /root/playfast-server-linux-aarch64/playfast-server
chmod +x /root/playfast-server-linux-aarch64/playfast-server
systemctl start playfast-server
```

---

## 7. 客户端对接

- **在设置中填写**：打开桌面端「设置 → 网络」，填写服务器地址（如 `<服务器IP>:36881`）和对应的 `server.key`。
- **编译期内置（设置页隐藏为空）**：构建客户端时传入 CMake 参数：
  ```bash
  cmake --preset dev-release \
    -DPF_DEFAULT_SERVER_ADDRESS="<服务器IP>:36881" \
    -DPF_DEFAULT_SERVER_KEY="pfk_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
  cmake --build --preset dev-release
  ```

---

## 8. 常见问题排查

1. **检查 UDP 端口是否正在监听**
   ```bash
   ss -ulnp | grep 36881
   ```
   正常应能看到 `playfast-server` 绑定在 `0.0.0.0:36881`（多核下会有多个 `SO_REUSEPORT` 监听项）。

2. **客户端一直提示“等待中转服务连接”或“中转服务器不可用”**
   - 核对云安全组和系统防火墙是否放行了 **UDP** 协议（不是 TCP）。
   - 查看服务端日志 `journalctl -u playfast-server -n 50` 中的 `silent_auth_drops` 计数：若持续增长，通常表示客户端与服务端 `data/server.key` 不一致（可对比两端的 `key_id` 确认）。
   - 若服务器位于内网 NAT 之后（如部分云主机网卡只有私网 IP），可在 `ExecStart` 中追加 `--public-ip <公网IPv4>`。
