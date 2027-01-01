#!/usr/bin/env bash
# Playfast Server 一键部署 / 升级 / 卸载脚本（支持 x86_64 与 aarch64 静态二进制）
#
# 用法 1（解压发布包后离线安装）：
#   sudo bash ./install-server.sh [--port 36881] [--public-ip 1.2.3.4]
#
# 用法 2（在线一键部署并自动校验 manifest.json SHA-256）：
#   curl -fsSL https://github.com/justmiho/playfast/releases/latest/download/install-server.sh | sudo bash -s -- --port 36881

set -euo pipefail

PORT="36881"
HTTP_BIND="127.0.0.1"
HTTP_PORT="36882"
PUBLIC_IP=""
ADMIN_PASSWORD="${PF_ADMIN_PASSWORD:-}"
MAX_SESSION_KBPS=""
WORKERS=""
LIGHT_MODE="0"
VERSION="latest"
REPO="justmiho/playfast"
BASE_URL=""
DATA_DIR="/var/lib/playfast-server"
BIN_PATH="/usr/local/bin/playfast-server"
ENV_DIR="/etc/playfast-server"
ENV_FILE="/etc/playfast-server/server.env"
SERVICE_NAME="playfast-server"
UNINSTALL="0"

usage() {
    cat <<'EOF'
Playfast Server 一键部署脚本

可选参数：
  -p, --port <1..65535>        UDP 信令与 4B 中继端口（默认：36881）
  --http-port <1..65535>       本地 HTTP 网页与 API 端口，供 Caddy/Nginx 反代（默认：36882）
  --http-bind <ipv4>           HTTP 网页与 API 绑定地址（默认：127.0.0.1）
  --public-ip <ipv4>           显式指定服务器公网 IPv4（写入中继凭据）
  --admin-password <password>  指定初始 admin 管理员密码（留空则首次启动随机生成并打印在日志）
  --max-session-kbps <kbps>    默认单会话中继带宽上限（默认：20000，0=不限速）
  --workers <n>                Linux SO_REUSEPORT+CBPF 中继工作线程数
  --light                      小内存轻量配置（1024 槽位 / 4 MiB 套接字缓冲）
  --data-dir <dir>             持久化数据目录（默认：/var/lib/playfast-server）
  --version <ver|latest>       在线下载版本号（默认：latest）
  --repo <owner/name>          GitHub 仓库名（默认：justmiho/playfast）
  --base-url <url>             自定义镜像/发布包目录 URL（包含 manifest.json 与 tar.gz）
  --uninstall                  停止并卸载服务（默认保留 /var/lib/playfast-server 数据目录）
  -h, --help                   显示帮助
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        -p|--port) PORT="$2"; shift 2 ;;
        --http-port|--https-port) HTTP_PORT="$2"; shift 2 ;;
        --http-bind|--admin-bind) HTTP_BIND="$2"; shift 2 ;;
        --public-ip) PUBLIC_IP="$2"; shift 2 ;;
        --admin-password) ADMIN_PASSWORD="$2"; shift 2 ;;
        --max-session-kbps) MAX_SESSION_KBPS="$2"; shift 2 ;;
        --workers) WORKERS="$2"; shift 2 ;;
        --light) LIGHT_MODE="1"; shift ;;
        --data-dir) DATA_DIR="$2"; shift 2 ;;
        --version) VERSION="$2"; shift 2 ;;
        --repo) REPO="$2"; shift 2 ;;
        --base-url) BASE_URL="${2%/}"; shift 2 ;;
        --uninstall) UNINSTALL="1"; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "[ERROR] 未知参数: $1" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ "$(id -u)" -ne 0 ]]; then
    echo "[ERROR] 请使用 root 或 sudo 运行此脚本。" >&2
    exit 1
fi

if [[ "$UNINSTALL" == "1" ]]; then
    echo "==> 正在停止并卸载 ${SERVICE_NAME} ..."
    if command -v systemctl >/dev/null 2>&1; then
        systemctl stop "${SERVICE_NAME}" >/dev/null 2>&1 || true
        systemctl disable "${SERVICE_NAME}" >/dev/null 2>&1 || true
        rm -f "/etc/systemd/system/${SERVICE_NAME}.service"
        systemctl daemon-reload || true
    elif command -v rc-service >/dev/null 2>&1; then
        rc-service "${SERVICE_NAME}" stop >/dev/null 2>&1 || true
        rc-update del "${SERVICE_NAME}" default >/dev/null 2>&1 || true
        rm -f "/etc/init.d/${SERVICE_NAME}"
    fi
    rm -f "${BIN_PATH}" /etc/sysctl.d/99-playfast-server.conf
    echo "==> 已卸载 ${SERVICE_NAME}（持久化数据与证书仍保留在 ${DATA_DIR}）。"
    exit 0
fi

RAW_ARCH="$(uname -m)"
case "$RAW_ARCH" in
    x86_64|amd64) ARCH="x86_64" ;;
    aarch64|arm64) ARCH="aarch64" ;;
    *)
        echo "[ERROR] 当前仅提供 linux-x86_64 与 linux-aarch64 预编译包，检测到架构: ${RAW_ARCH}" >&2
        exit 1
        ;;
esac

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]:-.}")" 2>/dev/null && pwd || pwd)"
TMP_DIR="$(mktemp -d)"
cleanup() { rm -rf "${TMP_DIR}"; }
trap cleanup EXIT

SOURCE_BIN=""
if [[ -x "${SCRIPT_DIR}/playfast-server" ]]; then
    SOURCE_BIN="${SCRIPT_DIR}/playfast-server"
    echo "==> 检测到当前目录离线二进制: ${SOURCE_BIN}"
else
    LOCAL_TAR="$(find "${SCRIPT_DIR}" -maxdepth 1 -name "playfast-server-*linux-${ARCH}.tar.gz" -o -name "playfast-server-linux-${ARCH}.tar.gz" 2>/dev/null | head -n 1 || true)"
    if [[ -n "${LOCAL_TAR}" && -f "${LOCAL_TAR}" ]]; then
        echo "==> 检测到本地离线归档: ${LOCAL_TAR}"
        tar -xzf "${LOCAL_TAR}" -C "${TMP_DIR}"
        SOURCE_BIN="$(find "${TMP_DIR}" -name "playfast-server" -type f | head -n 1 || true)"
    fi
fi

if [[ -z "${SOURCE_BIN}" ]]; then
    if ! command -v curl >/dev/null 2>&1; then
        echo "[ERROR] 在线下载需要安装 curl，或将 playfast-server 放在脚本同目录离线运行。" >&2
        exit 1
    fi
    if [[ -z "${BASE_URL}" ]]; then
        if [[ "${VERSION}" == "latest" ]]; then
            BASE_URL="https://github.com/${REPO}/releases/latest/download"
        else
            TAG="${VERSION#v}"
            BASE_URL="https://github.com/${REPO}/releases/download/v${TAG}"
        fi
    fi

    PKG_KEY="server-linux-${ARCH}"
    MANIFEST_PATH="${TMP_DIR}/manifest.json"
    TAR_FILE=""
    EXPECTED_SHA=""

    echo "==> 正在获取发布清单 ${BASE_URL}/manifest.json ..."
    if curl -fsSL --connect-timeout 10 --max-time 30 "${BASE_URL}/manifest.json" -o "${MANIFEST_PATH}"; then
        # 提取 server-linux-<arch> 对应的 file 与 sha256
        SECTION="$(tr -d '\n\r' < "${MANIFEST_PATH}" | sed -n "s/.*\"${PKG_KEY}\"[[:space:]]*:[[:space:]]*{\([^}]*\)}.*/\1/p")"
        if [[ -n "${SECTION}" ]]; then
            TAR_FILE="$(printf '%s' "${SECTION}" | sed -n 's/.*"file"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p')"
            EXPECTED_SHA="$(printf '%s' "${SECTION}" | sed -n 's/.*"sha256"[[:space:]]*:[[:space:]]*"\([0-9a-fA-F]\{64\}\)".*/\1/p' | tr 'A-F' 'a-f')"
        fi
    fi

    if [[ -z "${TAR_FILE}" ]]; then
        if [[ "${VERSION}" != "latest" ]]; then
            TAR_FILE="playfast-server-${VERSION#v}-linux-${ARCH}.tar.gz"
        else
            echo "[ERROR] 无法从 ${BASE_URL}/manifest.json 解析 ${PKG_KEY} 包信息，请通过 --version 或离线包安装。" >&2
            exit 1
        fi
    fi

    DL_TAR="${TMP_DIR}/${TAR_FILE}"
    echo "==> 正在下载 ${BASE_URL}/${TAR_FILE} ..."
    curl -fL --connect-timeout 10 --max-time 300 "${BASE_URL}/${TAR_FILE}" -o "${DL_TAR}"

    if [[ -n "${EXPECTED_SHA}" ]]; then
        ACTUAL_SHA="$(sha256sum "${DL_TAR}" | awk '{print tolower($1)}')"
        if [[ "${ACTUAL_SHA}" != "${EXPECTED_SHA}" ]]; then
            echo "[ERROR] SHA-256 校验不匹配！期望 ${EXPECTED_SHA}，实际 ${ACTUAL_SHA}" >&2
            exit 1
        fi
        echo "==> SHA-256 校验通过 (${ACTUAL_SHA:0:16}...)"
    fi

    tar -xzf "${DL_TAR}" -C "${TMP_DIR}"
    SOURCE_BIN="$(find "${TMP_DIR}" -name "playfast-server" -type f | head -n 1 || true)"
fi

if [[ -z "${SOURCE_BIN}" || ! -f "${SOURCE_BIN}" ]]; then
    echo "[ERROR] 未找到 playfast-server 可执行文件。" >&2
    exit 1
fi

chmod 0755 "${SOURCE_BIN}"
if ! "${SOURCE_BIN}" --help >/dev/null 2>&1; then
    echo "[ERROR] playfast-server 可执行文件自检失败（请确认内核与架构 ${ARCH} 匹配）。" >&2
    exit 1
fi

if ! id -u playfast >/dev/null 2>&1; then
    if command -v useradd >/dev/null 2>&1; then
        useradd --system --no-create-home --home-dir "${DATA_DIR}" --shell /usr/sbin/nologin playfast 2>/dev/null \
            || useradd -r -M -d "${DATA_DIR}" -s /sbin/nologin playfast
    elif command -v adduser >/dev/null 2>&1; then
        addgroup -S playfast 2>/dev/null || true
        adduser -S -D -H -h "${DATA_DIR}" -G playfast playfast
    fi
fi

install -m 0755 "${SOURCE_BIN}" "${BIN_PATH}"
mkdir -p "${DATA_DIR}" "${ENV_DIR}"
chown -R playfast:playfast "${DATA_DIR}"
chmod 0700 "${DATA_DIR}"
chmod 0750 "${ENV_DIR}"

# 调优高并发 4B UDP 中继内核接收/发送缓冲区上限（32 MiB）
if [[ -d /etc/sysctl.d ]]; then
    cat > /etc/sysctl.d/99-playfast-server.conf <<'EOF'
net.core.rmem_max = 33554432
net.core.wmem_max = 33554432
net.core.rmem_default = 4194304
net.core.wmem_default = 4194304
EOF
    sysctl --system >/dev/null 2>&1 || true
fi

if [[ -z "${PUBLIC_IP}" ]] && command -v curl >/dev/null 2>&1; then
    DETECTED_IP="$(curl -4 -fsSL --connect-timeout 3 --max-time 5 https://api.ipify.org 2>/dev/null || true)"
    if [[ "${DETECTED_IP}" =~ ^([0-9]{1,3}\.){3}[0-9]{1,3}$ ]]; then
        PUBLIC_IP="${DETECTED_IP}"
    fi
fi

ARGS=("--port" "${PORT}" "--http-bind" "${HTTP_BIND}" "--http-port" "${HTTP_PORT}" "--data-dir" "${DATA_DIR}")
[[ -n "${PUBLIC_IP}" ]] && ARGS+=("--public-ip" "${PUBLIC_IP}")
[[ -n "${MAX_SESSION_KBPS}" ]] && ARGS+=("--max-session-kbps" "${MAX_SESSION_KBPS}")
[[ -n "${WORKERS}" ]] && ARGS+=("--workers" "${WORKERS}")
[[ "${LIGHT_MODE}" == "1" ]] && ARGS+=("--light")

{
    echo "# Playfast Server 运行配置（权限 0600）"
    echo "PF_ARGS=\"${ARGS[*]}\""
    if [[ -n "${ADMIN_PASSWORD}" ]]; then
        printf 'PF_ADMIN_PASSWORD=%q\n' "${ADMIN_PASSWORD}"
    fi
} > "${ENV_FILE}"
chmod 0600 "${ENV_FILE}"

if command -v systemctl >/dev/null 2>&1 && [[ -d /run/systemd/system ]]; then
    cat > "/etc/systemd/system/${SERVICE_NAME}.service" <<EOF
[Unit]
Description=Playfast Signaling, 4B UDP Relay & HTTP Account Portal Backend
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
User=playfast
Group=playfast
WorkingDirectory=${DATA_DIR}
EnvironmentFile=-${ENV_FILE}
ExecStart=/bin/sh -c 'exec ${BIN_PATH} \$PF_ARGS'
Restart=always
RestartSec=2
LimitNOFILE=1048576
NoNewPrivileges=true
AmbientCapabilities=CAP_NET_BIND_SERVICE

[Install]
WantedBy=multi-user.target
EOF
    systemctl daemon-reload
    systemctl enable "${SERVICE_NAME}" >/dev/null
    systemctl restart "${SERVICE_NAME}"
    sleep 1.5
    systemctl --no-pager --full status "${SERVICE_NAME}" | head -n 14 || true
elif command -v rc-service >/dev/null 2>&1; then
    cat > "/etc/init.d/${SERVICE_NAME}" <<EOF
#!/sbin/openrc-run
name="Playfast Server"
command="${BIN_PATH}"
command_args="${ARGS[*]}"
command_user="playfast:playfast"
command_background=true
pidfile="/run/${SERVICE_NAME}.pid"
depend() { need net; }
EOF
    chmod 0755 "/etc/init.d/${SERVICE_NAME}"
    rc-update add "${SERVICE_NAME}" default >/dev/null 2>&1 || true
    rc-service "${SERVICE_NAME}" restart
    sleep 1.5
else
    echo "[WARN] 未检测到 systemd 或 OpenRC，二进制已安装至 ${BIN_PATH}，请使用进程守护管理器启动："
    echo "       ${BIN_PATH} ${ARGS[*]}"
fi

echo ""
echo "================================================================"
echo " Playfast Server 部署完成！"
echo "----------------------------------------------------------------"
echo " 本地 HTTP 后端监听     : http://${HTTP_BIND}:${HTTP_PORT}/"
echo " Caddy 反代配置示例     : pf.example.com { reverse_proxy 127.0.0.1:${HTTP_PORT} }"
echo " 防火墙需放行端口       : UDP ${PORT}（信令与中继） + TCP 443（Caddy HTTPS）"
echo " 数据存储目录           : ${DATA_DIR}"
echo " 查看初始 admin 密码    : journalctl -u ${SERVICE_NAME} -n 50 --no-pager"
echo " 重置 admin 管理员密码  : sudo -u playfast ${BIN_PATH} --data-dir ${DATA_DIR} --reset-admin-password"
echo "================================================================"
