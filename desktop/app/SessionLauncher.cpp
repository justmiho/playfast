#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <iphlpapi.h>
#  include <windows.h>
#  include <shellapi.h>
#endif

#include "SessionLauncher.h"
#include "ServerSettings.h"
#include "playfast/client_common.h"
#include "../launcher/session_exit.h"

#include "playfast/core.h"

static_assert(pf::client::kSessionErrInvalidArgument == PF_ERR_INVALID_ARGUMENT
                  && pf::client::kSessionErrOutOfMemory == PF_ERR_OUT_OF_MEMORY
                  && pf::client::kSessionErrInternal == PF_ERR_INTERNAL
                  && pf::client::kSessionErrUnsupported == PF_ERR_UNSUPPORTED
                  && pf::client::kSessionErrNotFound == PF_ERR_NOT_FOUND
                  && pf::client::kSessionErrDevice == PF_ERR_DEVICE
                  && pf::client::kSessionErrConnection == PF_ERR_CONNECTION
                  && pf::client::kSessionErrAuth == PF_ERR_AUTH
                  && pf::client::kSessionErrBusy == PF_ERR_BUSY,
              "client_common session error codes must match playfast/core.h");
static_assert(pf::client::kInputBlockNone == PF_INPUT_BLOCK_NONE
                  && pf::client::kInputBlockLocalUser == PF_INPUT_BLOCK_LOCAL_USER
                  && pf::client::kInputBlockViewOnly == PF_INPUT_BLOCK_VIEW_ONLY
                  && pf::client::kInputBlockElevated == PF_INPUT_BLOCK_ELEVATED
                  && pf::client::kInputBlockDesktopInaccessible == PF_INPUT_BLOCK_DESKTOP_INACCESSIBLE,
              "client_common input block reason codes must match playfast/core.h");

#if defined(PF_HAS_WIN_SERVICE)
#  include "service_ipc.h"
#endif
#if defined(_WIN32)
#  include "../../core/src/win/firewall_util.h"
#endif

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#if !defined(_WIN32)
#  include <QHostAddress>
#  include <QNetworkInterface>
#endif
#include <QMetaObject>
#include <QPlatformSurfaceEvent>
#include <QPointer>
#include <QSet>
#include <QTimeZone>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScreen>
#include <QSettings>
#include <QStyleHints>
#include <QSysInfo>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

namespace {

// 切换到 UDP 中继时：旧会话进程退出后稍等片刻再重连，给被控端处理 QUIC CONNECTION_CLOSE 并释放占用的时间；
// 若仍被拒（被控端尚未察觉旧连接断开而回复 busy），按固定间隔有限次重试。
constexpr int kRelaySwitchSettleMs = 400;
constexpr int kRelaySwitchRetryMs = 1500;
constexpr int kRelaySwitchBusyRetries = 6;

bool isValidDirectIpTarget(const QString &target)
{
    return pf::client::is_valid_direct_ip_target(target.toStdString());
}

QString normalizeThemeMode(const QString &raw)
{
    const QString trimmed = raw.trimmed().toLower();
    if (trimmed == QStringLiteral("light") || trimmed == QStringLiteral("dark")
        || trimmed == QStringLiteral("system")) {
        return trimmed;
    }
    return QStringLiteral("system");
}

void applyThemeMode(const QString &mode)
{
    if (auto *hints = QGuiApplication::styleHints()) {
        if (mode == QStringLiteral("dark")) {
            hints->setColorScheme(Qt::ColorScheme::Dark);
        } else if (mode == QStringLiteral("light")) {
            hints->setColorScheme(Qt::ColorScheme::Light);
        } else {
            hints->unsetColorScheme();
        }
    }
}

bool isValidDirectAuthEvent(const QByteArray &event)
{
    return pf::client::parse_authenticated_event(std::string_view(event.constData(), static_cast<size_t>(event.size())))
        .has_value();
}

QString extractAuthDeviceId(const QByteArray &event)
{
    const auto peer =
        pf::client::parse_authenticated_event(std::string_view(event.constData(), static_cast<size_t>(event.size())));
    return peer ? QString::fromStdString(peer->device_id) : QString();
}

QString codecCliName(int codec)
{
    switch (codec) {
    case PF_CODEC_H264:
        return QStringLiteral("h264");
    case PF_CODEC_HEVC:
        return QStringLiteral("hevc");
    case PF_CODEC_AV1:
        return QStringLiteral("av1");
    default:
        return {};
    }
}

QString extractAuthHostName(const QByteArray &event)
{
    const auto peer =
        pf::client::parse_authenticated_event(std::string_view(event.constData(), static_cast<size_t>(event.size())));
    return peer ? QString::fromStdString(peer->host_name) : QString();
}

QString extractAuthPlatform(const QByteArray &event)
{
    const auto peer =
        pf::client::parse_authenticated_event(std::string_view(event.constData(), static_cast<size_t>(event.size())));
    return peer ? QString::fromStdString(peer->platform) : QString();
}

QString formatTargetDisplay(const QString &target, const DeviceHistory &history)
{
    if (const auto *device = history.find(target); device != nullptr && !device->hostName.isEmpty()) {
        return device->hostName;
    }
    static const QRegularExpression allDigits(QStringLiteral("\\A[0-9]+\\z"));
    if (allDigits.match(target).hasMatch()) {
        return QString::fromStdString(pf::client::format_device_id(target.toStdString()));
    }
    return target;
}

// 评估局域网 IPv4 地址的展示优先级：优先真实局域网网卡，虚拟/容器网卡排后。
int interfacePriorityByFields(const QString &nameLower, bool isEthernet, bool isWifi, bool isVirtual, quint32 ipHostOrder)
{
    int score = 0;
    if (nameLower.contains(QStringLiteral("vethernet")) || nameLower.contains(QStringLiteral("wsl"))
        || nameLower.contains(QStringLiteral("hyper-v")) || nameLower.contains(QStringLiteral("vmware"))
        || nameLower.contains(QStringLiteral("virtualbox")) || nameLower.contains(QStringLiteral("docker"))
        || nameLower.contains(QStringLiteral("tailscale")) || nameLower.contains(QStringLiteral("zerotier"))
        || nameLower.contains(QStringLiteral("loopback")) || nameLower.contains(QStringLiteral("bluetooth"))) {
        score += 100;
    }

    if (isEthernet) {
        score -= 20;
    } else if (isWifi) {
        score -= 15;
    } else if (isVirtual) {
        score += 50;
    }

    const bool rfc1918 = ((ipHostOrder & 0xFFFF0000u) == 0xC0A80000u)    // 192.168.0.0/16
        || ((ipHostOrder & 0xFF000000u) == 0x0A000000u)                  // 10.0.0.0/8
        || ((ipHostOrder & 0xFFF00000u) == 0xAC100000u);                 // 172.16.0.0/12
    if (!rfc1918) {
        score += 10;
    }
    return score;
}

#if !defined(_WIN32)
int interfacePriority(const QNetworkInterface &iface, const QHostAddress &addr)
{
    const QString name = (iface.humanReadableName() + QLatin1Char(' ') + iface.name()).toLower();
    const QNetworkInterface::InterfaceType type = iface.type();
    return interfacePriorityByFields(name, type == QNetworkInterface::Ethernet, type == QNetworkInterface::Wifi,
                                     type == QNetworkInterface::Virtual, addr.toIPv4Address());
}
#endif

QString translateHostError(int code, const QString &raw)
{
    if (raw.contains(QStringLiteral("WSA error 10048"))) {
        static const QRegularExpression endpoint(QStringLiteral("bind\\([^)]*:(\\d+)\\)"));
        const auto port = endpoint.match(raw).captured(1);
        return port.isEmpty() ? SessionLauncher::tr("UDP 端口已被占用，请关闭占用端口的程序后重试")
                              : SessionLauncher::tr("UDP 端口 %1 已被占用，请关闭占用端口的程序后重试").arg(port);
    }
    if (raw.contains(QStringLiteral("WSA error 10049"))) {
        return SessionLauncher::tr("绑定失败：本机没有该 IP 地址，请检查网卡配置");
    }
    if (raw.contains(QStringLiteral("WSA error 10013"))) {
        return SessionLauncher::tr("UDP 端口被保留或无权使用，请检查系统端口配置");
    }
    switch (code) {
    case PF_ERR_UNSUPPORTED:
        return SessionLauncher::tr("本机缺少可用的硬件编码器（playfast 仅使用硬件编解码）");
    case PF_ERR_NOT_FOUND:
        return SessionLauncher::tr("未检测到可采集的显示输出");
    case PF_ERR_DEVICE:
        return raw.isEmpty() || raw == QStringLiteral("device error")
            ? SessionLauncher::tr("被控端启动或采集失败（请检查 UDP 端口是否被占用或驱动状态）")
            : SessionLauncher::tr("被控端启动或采集失败：%1").arg(raw);
    default:
        return raw.isEmpty() ? SessionLauncher::tr("本机被控端启动失败") : raw;
    }
}

QHash<QString, QString> parseKeyValues(const QStringList &tokens, int startIndex)
{
    QHash<QString, QString> kv;
    for (int i = startIndex; i < tokens.size(); ++i) {
        const qsizetype eq = tokens[i].indexOf(QLatin1Char('='));
        if (eq > 0) {
            kv.insert(tokens[i].left(eq), tokens[i].mid(eq + 1));
        }
    }
    return kv;
}

QString formatVideoCodecName(int codec)
{
    switch (codec) {
    case PF_CODEC_H264:
        return QStringLiteral("H.264");
    case PF_CODEC_HEVC:
        return QStringLiteral("HEVC");
    case PF_CODEC_AV1:
        return QStringLiteral("AV1");
    default:
        return QStringLiteral("--");
    }
}

quint32 formatBitFor(int codec, bool chroma444)
{
    quint32 bit = 0;
    switch (codec) {
    case PF_CODEC_H264:
        bit = PF_FORMAT_BIT_H264;
        break;
    case PF_CODEC_HEVC:
        bit = PF_FORMAT_BIT_HEVC;
        break;
    case PF_CODEC_AV1:
        bit = PF_FORMAT_BIT_AV1;
        break;
    default:
        return 0;
    }
    return chroma444 ? (bit << 3) : bit;
}

#if defined(PF_HAS_WIN_SERVICE)
QString serviceStateToString(pf::svc::ServiceInstallState s)
{
    switch (s) {
    case pf::svc::ServiceInstallState::not_installed:
        return QStringLiteral("not_installed");
    case pf::svc::ServiceInstallState::stopped:
        return QStringLiteral("stopped");
    case pf::svc::ServiceInstallState::running:
        return QStringLiteral("running");
    case pf::svc::ServiceInstallState::start_pending:
        return QStringLiteral("start_pending");
    case pf::svc::ServiceInstallState::stop_pending:
        return QStringLiteral("stop_pending");
    case pf::svc::ServiceInstallState::unknown:
    default:
        return QStringLiteral("unknown");
    }
}

QString buildServiceStreamSummary(const pf::svc::ServiceStatusSnapshot &snap)
{
    QStringList parts;
    if (!snap.codec.empty() && snap.codec != "none") {
        parts.push_back(QString::fromUtf8(snap.codec.c_str()));
    }
    if (snap.fps >= 0.05) {
        parts.push_back(QStringLiteral("%1 fps").arg(snap.fps, 0, 'f', 1));
    }
    if (snap.kbps > 0.0) {
        parts.push_back(QStringLiteral("%1 Mbps").arg(snap.kbps / 1000.0, 0, 'f', 1));
    }
    if (snap.display_count > 1) {
        parts.push_back(SessionLauncher::tr("屏 %1/%2").arg(snap.active_display_index + 1u).arg(snap.display_count));
    }
    if (!snap.inject_input) {
        parts.push_back(SessionLauncher::tr("仅观看"));
    } else if (snap.local_input_blocked) {
        const int sec = std::max(1, static_cast<int>((snap.local_input_remaining_ms + 999u) / 1000u));
        parts.push_back(SessionLauncher::tr("本地键鼠优先（剩 %1s）").arg(sec));
    } else {
        parts.push_back(SessionLauncher::tr("键鼠已启用"));
    }
    parts.push_back(snap.enable_audio ? SessionLauncher::tr("音频已共享") : SessionLauncher::tr("静音"));
    parts.push_back(snap.enable_clipboard ? SessionLauncher::tr("剪贴板同步") : SessionLauncher::tr("无剪贴板"));
    return parts.join(QStringLiteral(" · "));
}

bool detectInstalledBuild()
{
    const QString exeDir = QCoreApplication::applicationDirPath();
    if (exeDir.isEmpty()) {
        return false;
    }
    const QDir dir(exeDir);
    // 兼容原生安装器写入的 .playfast_manifest 与传统 installed.marker
    if (QFileInfo::exists(dir.filePath(QStringLiteral(".playfast_manifest")))
        || QFileInfo::exists(dir.filePath(QStringLiteral("installed.marker")))) {
        return true;
    }
    const QString curDir = QDir::cleanPath(QDir::fromNativeSeparators(exeDir));
    for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\playfast", 0,
                          KEY_READ | KEY_WOW64_64KEY, &key)
            == ERROR_SUCCESS) {
            wchar_t buf[MAX_PATH * 2]{};
            DWORD type = 0;
            DWORD size = sizeof(buf);
            const LONG rc =
                RegQueryValueExW(key, L"InstallLocation", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &size);
            RegCloseKey(key);
            if (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
                const QString regDir = QDir::cleanPath(QDir::fromNativeSeparators(QString::fromWCharArray(buf)));
                if (!regDir.isEmpty() && regDir.compare(curDir, Qt::CaseInsensitive) == 0) {
                    return true;
                }
            }
        }
    }
    return false;
}
#endif

#if defined(_WIN32)
class CaptureExclusionFilter final : public QObject
{
public:
    explicit CaptureExclusionFilter(QWindow *target)
        : QObject(target)
        , m_window(target)
    {
        if (m_window) {
            m_window->installEventFilter(this);
        }
    }

    void setExcluded(bool excluded)
    {
        const HWND cur = currentHwnd();
        if (m_applied && m_excluded == excluded && cur != nullptr && m_appliedHwnd == cur) {
            enforceTopmostIfRequested(cur);
            return;
        }
        m_excluded = excluded;
        apply();
    }

    void apply()
    {
        const HWND hwnd = currentHwnd();
        if (hwnd == nullptr) {
            return;
        }
        if (!m_applied || m_excluded != m_appliedExcluded || hwnd != m_appliedHwnd) {
            if (SetWindowDisplayAffinity(hwnd, m_excluded ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE) != FALSE) {
                m_applied = true;
                m_appliedExcluded = m_excluded;
                m_appliedHwnd = hwnd;
            }
        }
        enforceTopmostIfRequested(hwnd);
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == m_window && event != nullptr) {
            if (event->type() == QEvent::PlatformSurface) {
                const auto *pse = static_cast<QPlatformSurfaceEvent *>(event);
                if (pse->surfaceEventType() == QPlatformSurfaceEvent::SurfaceCreated) {
                    apply();
                }
            } else if (event->type() == QEvent::Show) {
                apply();
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    HWND currentHwnd() const
    {
        if (!m_window) {
            return nullptr;
        }
        const auto wid = m_window->winId();
        return wid != 0 ? reinterpret_cast<HWND>(wid) : nullptr;
    }

    void enforceTopmostIfRequested(HWND hwnd) const
    {
        if (hwnd != nullptr && m_window && m_window->isVisible()
            && (m_window->flags() & Qt::WindowStaysOnTopHint)) {
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }

    QPointer<QWindow> m_window;
    bool m_excluded = false;
    bool m_applied = false;
    bool m_appliedExcluded = false;
    HWND m_appliedHwnd = nullptr;
};

bool isAgentCompanionQWindow(const QWindow *w)
{
    for (const QWindow *cur = w; cur != nullptr; cur = cur->transientParent()) {
        const QString name = cur->objectName();
        if (name == QStringLiteral("agentFloatingWindow")
            || name == QStringLiteral("agentCaptionWindow")
            || name == QStringLiteral("agentOverlayWindow")
            || name == QStringLiteral("agentHistoryWindow")) {
            return true;
        }
    }
    return false;
}

bool isQWindowOwnedByMain(const QWindow *w, const QWindow *mainWin)
{
    if (w == nullptr || mainWin == nullptr) {
        return false;
    }
    for (const QWindow *cur = w; cur != nullptr; cur = cur->transientParent()) {
        if (cur == mainWin) {
            return true;
        }
    }
    return false;
}

bool isDesktopShellHwnd(HWND hwnd)
{
    if (hwnd == nullptr) {
        return true;
    }
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) <= 0) {
        return false;
    }
    return std::wcscmp(cls, L"Shell_TrayWnd") == 0
        || std::wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0
        || std::wcscmp(cls, L"Progman") == 0
        || std::wcscmp(cls, L"WorkerW") == 0;
}

QByteArray percentEncodePathToken(const QByteArray &utf8)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    QByteArray out;
    out.reserve(utf8.size() + 16);
    for (unsigned char c : utf8) {
        if (c > 0x20u && c < 0x7Fu && c != '%') {
            out.append(static_cast<char>(c));
        } else {
            out.append('%');
            out.append(kHex[c >> 4]);
            out.append(kHex[c & 0x0Fu]);
        }
    }
    return out;
}

bool isWin32HwndOwnedByPlayfast(HWND hwnd)
{
    if (hwnd == nullptr) {
        return false;
    }
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (root == nullptr) {
        root = hwnd;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(root, &pid);
    if (pid == GetCurrentProcessId()) {
        return true;
    }
    if (pid == 0) {
        return false;
    }
    HANDLE hproc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hproc == nullptr) {
        return false;
    }
    wchar_t pathBuf[MAX_PATH * 2]{};
    DWORD len = static_cast<DWORD>(std::size(pathBuf));
    const BOOL ok = QueryFullProcessImageNameW(hproc, 0, pathBuf, &len);
    CloseHandle(hproc);
    if (!ok || len == 0) {
        return false;
    }
    const QString exeName = QFileInfo(QString::fromWCharArray(pathBuf, static_cast<int>(len))).fileName();
    return exeName.compare(QStringLiteral("playfast.exe"), Qt::CaseInsensitive) == 0;
}
#endif

} // namespace

SessionLauncher::SessionLauncher(QObject *parent)
    : QObject(parent)
    , m_agent(new AgentController(this, false))
    , m_localAgent(new AgentController(this, true))
    , m_localAgentBridge(new LocalAgentBridge(this))
    , m_alive(std::make_shared<std::atomic<bool>>(true))
    , m_postMutex(std::make_shared<std::mutex>())
{
    m_agent->setSendCallback([this](const QByteArray &line) {
        if (m_activeSessionProcess == nullptr || !m_activeSessionEmbedded
            || m_activeSessionProcess->state() != QProcess::Running) {
            return false;
        }
        m_activeSessionProcess->write(line);
        return true;
    });
    m_localAgent->setSendCallback([this](const QByteArray &line) {
        if (m_localAgentBridge == nullptr) {
            return false;
        }
        return m_localAgentBridge->sendLine(line);
    });
    connect(m_localAgentBridge, &LocalAgentBridge::tunnelMessage, this,
            [this](quint32 kind, const QByteArray &jsonUtf8) {
                if (m_localAgent != nullptr) {
                    m_localAgent->onTunnelMessage(kind, jsonUtf8);
                }
            });
    connect(m_localAgentBridge, &LocalAgentBridge::micError, this, [this]() {
        if (m_localAgent != nullptr) {
            m_localAgent->onMicError();
        }
    });
    connect(m_agent, &AgentController::settingsPersisted, this, [this]() {
        if (m_localAgent != nullptr) {
            m_localAgent->reloadSettingsFromDisk();
            emit localAgentOverlayRectChanged();
        }
    });
    connect(m_localAgent, &AgentController::settingsPersisted, this, [this]() {
        if (m_agent != nullptr) {
            m_agent->reloadSettingsFromDisk();
        }
        emit localAgentOverlayRectChanged();
    });
    connect(m_localAgent, &AgentController::settingsChanged, this, &SessionLauncher::localAgentOverlayRectChanged);
    connect(m_agent, &AgentController::stateChanged, this, [this]() {
        emit activeAgentChanged();
    });
    connect(this, &SessionLauncher::hostStatusChanged, this, [this]() {
        const bool inboundConnected = (m_hostState == QStringLiteral("connected"));
        if (inboundConnected != m_lastHostInboundConnected) {
            syncUnifiedAgentState();
        }
    });
    m_remoteTransferToastTimer = new QTimer(this);
    m_remoteTransferToastTimer->setSingleShot(true);
    m_remoteTransferToastTimer->setInterval(4000);
    connect(m_remoteTransferToastTimer, &QTimer::timeout, this, [this]() {
        if (!m_remoteTransferActive && !m_remoteTransferStatusText.isEmpty()) {
            m_remoteTransferStatusText.clear();
            emit remoteTransferChanged();
        }
    });
    m_foregroundPollTimer = new QTimer(this);
    m_foregroundPollTimer->setInterval(100);
    connect(m_foregroundPollTimer, &QTimer::timeout, this, &SessionLauncher::pollDesktopFocusAndTopmost);
    m_remoteUnlockTimeoutTimer = new QTimer(this);
    m_remoteUnlockTimeoutTimer->setSingleShot(true);
    m_remoteUnlockTimeoutTimer->setInterval(12000);
    connect(m_remoteUnlockTimeoutTimer, &QTimer::timeout, this, [this]() {
        if (!m_remoteUnlockBusy) {
            return;
        }
        m_remoteUnlockBusy = false;
        m_remoteUnlockError = true;
        m_remoteUnlockStatusText = tr("解锁请求超时，请检查被控端版本或网络连接后重试");
        emit remoteUnlockChanged();
    });
    m_hostPort = PF_DEFAULT_PORT;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        m_history.load(settings);
        if (!ServerSettings::loadAccount(settings, m_account)) {
            QTimer::singleShot(0, this, [this] {
                emit identityError(tr("服务器登录会话已损坏或无法解密，请重新登录服务器账号"));
            });
        }
        m_themeMode = normalizeThemeMode(settings.value(QStringLiteral("ui/themeMode")).toString());
        m_hostEnabled = settings.value(QStringLiteral("host/enabled"), true).toBool();
        m_allowRemoteInput = settings.value(QStringLiteral("host/allowRemoteInput"), true).toBool();
        m_shareAudio = settings.value(QStringLiteral("host/shareAudio"), true).toBool();
        m_shareClipboard = settings.value(QStringLiteral("host/shareClipboard"), true).toBool();
        m_localInputPreempt = settings.value(QStringLiteral("host/localInputPreempt"), false).toBool();
        m_grabSystemKeysByDefault = settings.value(QStringLiteral("remote/grabSystemKeys"), true).toBool();
        m_defaultResolutionMode = QString::fromStdString(pf::client::normalize_resolution_mode(
            settings.value(QStringLiteral("remote/resolutionMode"), QStringLiteral("native")).toString().toStdString()));
        m_defaultBitrateMode = QString::fromStdString(pf::client::normalize_bitrate_mode(
            settings.value(QStringLiteral("remote/bitrateMode"), QStringLiteral("auto")).toString().toStdString()));
        m_defaultBitrateKbps = static_cast<int>(pf::client::clamp_stream_bitrate_kbps(
            settings.value(QStringLiteral("remote/bitrateKbps"), 20000).toUInt()));
        m_remoteResolutionMode = m_defaultResolutionMode;
        m_remoteBitrateMode = m_defaultBitrateMode;
        m_remoteBitrateKbps = m_defaultBitrateKbps;
        m_remoteSystemKeysGrabbed = m_grabSystemKeysByDefault;
        m_agentBarEnabled = settings.value(QStringLiteral("agent/barEnabled"), false).toBool();
        m_agentBarHasCustomPos = settings.value(QStringLiteral("agent/barHasCustomPos"), false).toBool();
        m_agentBarPosX = settings.value(QStringLiteral("agent/barPosX"), 0).toInt();
        m_agentBarPosY = settings.value(QStringLiteral("agent/barPosY"), 0).toInt();
        m_agentBarCompactOrb = settings.value(QStringLiteral("agent/barCompactOrb"), false).toBool();
        m_serviceOnboardingDismissed = settings.value(QStringLiteral("service/onboardingDismissed"), false).toBool();
        m_serviceOnboardingCompleted = settings.value(QStringLiteral("service/onboardingCompleted"), false).toBool();
    }
#if defined(PF_HAS_WIN_SERVICE)
    m_installedBuild = detectInstalledBuild();
#endif
    m_packages = new PackageManager(m_installedBuild, this);
    connect(m_packages, &PackageManager::stateChanged, this, [this] {
        if (agentSupported() && m_agentBarEnabled && !agentInRemoteMode()
            && (m_packages->aiCoreInstalled() || m_packages->voicePackInstalled())) {
            syncUnifiedAgentState();
        }
    });
    connect(m_packages, &PackageManager::appUpdateChanged, this, &SessionLauncher::updateCheckChanged);
    connect(m_packages, &PackageManager::appUpdateQuitRequested, this, [this] {
        stopActiveSessionProcess(false);
        stopLocalHost();
        emit quitRequested();
        QTimer::singleShot(120, qApp, &QCoreApplication::quit);
    });
    applyThemeMode(m_themeMode);
    reloadIdentity();
    refreshLocalAddresses();

    m_relayTimeoutTimer = new QTimer(this);
    m_relayTimeoutTimer->setSingleShot(true);
    m_relayTimeoutTimer->setInterval(pf::client::kRelayUnavailableTimeoutMs);
    connect(m_relayTimeoutTimer, &QTimer::timeout, this, [this] {
        if (!m_relayTimedOut && hasServerConfig() && !m_signalingOnline) {
            m_relayTimedOut = true;
            emit relayStatusChanged();
        }
    });
    m_remoteSessionNoticeTimer = new QTimer(this);
    m_remoteSessionNoticeTimer->setSingleShot(true);
    connect(m_remoteSessionNoticeTimer, &QTimer::timeout, this, &SessionLauncher::clearRemoteSessionNotice);
    m_remoteNetworkNoticeTimer = new QTimer(this);
    m_remoteNetworkNoticeTimer->setSingleShot(true);
    connect(m_remoteNetworkNoticeTimer, &QTimer::timeout, this, [this] {
        if (!m_remoteNetworkNotice.isEmpty()) {
            m_remoteNetworkNotice.clear();
            emit remoteNetworkNoticeChanged();
        }
    });
    connect(this, &SessionLauncher::recentDevicesChanged, this, &SessionLauncher::filteredDevicesChanged);
    connect(this, &SessionLauncher::deviceSearchQueryChanged, this, &SessionLauncher::filteredDevicesChanged);
    connect(this, &SessionLauncher::hostStatusChanged, this, &SessionLauncher::syncRelayTimeoutWatchdog);
    connect(this, &SessionLauncher::serverConfigChanged, this, [this] {
        if (m_relayTimedOut) {
            m_relayTimedOut = false;
        }
        syncRelayTimeoutWatchdog();
    });
    syncRelayTimeoutWatchdog();

#if defined(_WIN32)
    struct IpNotifyContext {
        SessionLauncher *self = nullptr;
        std::shared_ptr<std::atomic<bool>> alive;
        std::shared_ptr<std::mutex> postMutex;
    };
    auto *ipCtx = new IpNotifyContext{this, m_alive, m_postMutex};
    HANDLE notifyHandle = nullptr;
    const auto ipCallback = [](PVOID callerContext, PMIB_IPINTERFACE_ROW, MIB_NOTIFICATION_TYPE) {
        auto *ctx = static_cast<IpNotifyContext *>(callerContext);
        if (!ctx || !ctx->postMutex || !ctx->alive) {
            return;
        }
        const std::lock_guard<std::mutex> lock(*ctx->postMutex);
        if (!ctx->alive->load(std::memory_order_acquire) || ctx->self == nullptr) {
            return;
        }
        SessionLauncher *self = ctx->self;
        QMetaObject::invokeMethod(
            self,
            [self] {
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                if (now - self->m_lastIpChangeNotifyMs < 1500) {
                    return;
                }
                self->m_lastIpChangeNotifyMs = now;
                self->refreshLocalAddresses();
                if (self->m_hasActiveSession && self->m_remoteSessionConnected) {
                    self->showRemoteNetworkNotice(tr("网络已切换，正在保持加密会话…"), 3500);
                }
            },
            Qt::QueuedConnection);
    };
    if (NotifyIpInterfaceChange(AF_UNSPEC, ipCallback, ipCtx, FALSE, &notifyHandle) == NO_ERROR) {
        m_ipChangeHandle = notifyHandle;
        connect(this, &QObject::destroyed, this, [ipCtx] { delete ipCtx; });
    } else {
        delete ipCtx;
    }
#endif

    // 等 QML 引擎完成属性绑定后再初始化被控端（若 SYSTEM 服务在线则直接对接，否则启动用户态 host）。
    QTimer::singleShot(0, this, [this] {
#if defined(PF_HAS_WIN_SERVICE)
        const auto scm = pf::svc::query_windows_service_state();
        m_serviceInstallState = serviceStateToString(scm);
        m_serviceInitialProbeDone = true;
        pf::svc::ServiceStatusSnapshot snap{};
        std::string ipc_err;
        if ((scm == pf::svc::ServiceInstallState::running || scm == pf::svc::ServiceInstallState::start_pending)
            && pf::svc::ipc_query_status(pf::svc::kServicePipeNameW, snap, 300, ipc_err)) {
            m_serviceManaged = true;
            markServiceOnboardingCompleted();
            m_hostEnabled = snap.enabled;
            m_allowRemoteInput = snap.inject_input;
            m_shareAudio = snap.enable_audio;
            m_shareClipboard = snap.enable_clipboard;
            {
                QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                if (!settings.value(QStringLiteral("host/localHoldDefaultZeroV1"), false).toBool()) {
                    settings.setValue(QStringLiteral("host/localHoldDefaultZeroV1"), true);
                    if (snap.local_hold_ms == 5000u && !m_localInputPreempt) {
                        pf::svc::ServiceStatusSnapshot migrated{};
                        std::string mig_err;
                        if (pf::svc::ipc_set_config(pf::svc::kServicePipeNameW, snap.enabled, snap.inject_input,
                                                    snap.enable_audio, snap.enable_clipboard, migrated, 2000, mig_err, 0u)) {
                            snap = migrated;
                        }
                    }
                }
            }
            m_localInputPreempt = (snap.local_hold_ms > 0u);
            emit hostConfigChanged();
            m_hostPort = snap.port != 0 ? snap.port : PF_DEFAULT_PORT;
            m_hostDesktopName = QString::fromUtf8(snap.desktop_name.c_str());
            m_signalingOnline = snap.signaling_online;
            if (!snap.device_id.empty()) {
                m_localDeviceId = QString::fromUtf8(snap.device_id.c_str());
                m_localAccessCode = QString::fromUtf8(snap.access_code.c_str());
                m_localCertFingerprint = QString::fromUtf8(snap.cert_fingerprint.c_str());
                const QString upperCode = m_localAccessCode.toUpper();
                if (!upperCode.isEmpty() && upperCode != m_localAccessCode) {
                    saveLocalIdentity({}, upperCode);
                } else {
                    emit identityChanged();
                }
            }
            if (!snap.enabled) {
                setHostState(QStringLiteral("stopped"));
            } else if (!snap.error_text.empty() && !snap.host_ready) {
                setHostState(QStringLiteral("error"), translateHostError(0, QString::fromUtf8(snap.error_text.c_str())));
            } else if (snap.connected) {
                m_hostState = QStringLiteral("connected");
                m_hostPeer = QString::fromUtf8(snap.peer.c_str());
                m_hostStreamSummary = buildServiceStreamSummary(snap);
                m_hostError.clear();
                emit hostStatusChanged();
            } else if (snap.host_ready) {
                setHostState(QStringLiteral("ready"));
            } else {
                setHostState(QStringLiteral("starting"));
            }
            emit hostConfigChanged();
            emit serviceStateChanged();
        } else {
            emit serviceStateChanged();
            if (m_hostEnabled) {
                startLocalHost();
            }
        }

        startServicePollWorker();
        m_servicePollTimer = new QTimer(this);
        m_servicePollTimer->setInterval(1200);
        connect(m_servicePollTimer, &QTimer::timeout, this, &SessionLauncher::pollSystemServiceAsync);
        updateServicePollInterval();
        m_servicePollTimer->start();
#else
        if (m_hostEnabled) {
            startLocalHost();
        }
#endif
        if (m_localAgentBridge != nullptr) {
            m_localAgentBridge->setPreferServicePipe(m_serviceManaged);
        }
        syncUnifiedAgentState();
        if (m_account.isLoggedIn()) {
            startAccountWatchLoop(true);
        }
    });
}

SessionLauncher::~SessionLauncher()
{
    stopAccountWatchLoop();
#if defined(_WIN32)
    if (m_ipChangeHandle != nullptr) {
        CancelMibChangeNotify2(static_cast<HANDLE>(m_ipChangeHandle));
        m_ipChangeHandle = nullptr;
    }
#endif
    if (m_localAgentBridge != nullptr) {
        m_localAgentBridge->stop();
    }
    {
        const std::lock_guard<std::mutex> lock(*m_postMutex);
        m_alive->store(false, std::memory_order_release);
    }
    if (m_servicePollTimer != nullptr) {
        m_servicePollTimer->stop();
    }
#if defined(PF_HAS_WIN_SERVICE)
    stopServicePollWorker();
#endif
    stopLocalHost();

    // 主界面退出时带走所有控制会话：先通过 stdin 通知优雅退出，超时再强制结束。
    m_activeSessionProcess = nullptr;
    m_activeSessionUserClosed.reset();
    const QList<QProcess *> sessions = m_sessionProcesses;
    m_sessionProcesses.clear();
    for (QProcess *process : sessions) {
        process->disconnect(this);
        if (process->state() != QProcess::NotRunning) {
            process->write("QUIT\n");
            process->closeWriteChannel();
        }
    }
    for (QProcess *process : sessions) {
        if (process->state() != QProcess::NotRunning && !process->waitForFinished(1500)) {
            process->terminate();
            if (!process->waitForFinished(1000)) {
                process->kill();
                process->waitForFinished(500);
            }
        }
    }
}

void SessionLauncher::setHostWindow(QQuickWindow *window)
{
    if (m_hostWindow == window) {
        return;
    }
    if (m_hostWindow != nullptr) {
        disconnect(m_hostWindow, &QWindow::screenChanged, this, nullptr);
    }
    if (m_trackedScreen != nullptr) {
        disconnect(m_trackedScreen, &QScreen::geometryChanged, this, nullptr);
        disconnect(m_trackedScreen, &QScreen::physicalDotsPerInchChanged, this, nullptr);
        m_trackedScreen = nullptr;
    }
    m_hostWindow = window;
    auto bindScreen = [this](QScreen *s) {
        if (m_trackedScreen != nullptr) {
            disconnect(m_trackedScreen, &QScreen::geometryChanged, this, nullptr);
            disconnect(m_trackedScreen, &QScreen::physicalDotsPerInchChanged, this, nullptr);
        }
        m_trackedScreen = s;
        if (m_trackedScreen != nullptr) {
            connect(m_trackedScreen, &QScreen::geometryChanged, this, [this] {
                emit hostWindowChanged();
                emit localAgentOverlayRectChanged();
            });
            connect(m_trackedScreen, &QScreen::physicalDotsPerInchChanged, this, [this] {
                emit hostWindowChanged();
            });
        }
    };
    if (m_hostWindow != nullptr) {
        bindScreen(m_hostWindow->screen());
        connect(m_hostWindow, &QWindow::screenChanged, this, [this, bindScreen](QScreen *nextScreen) {
            bindScreen(nextScreen);
            emit hostWindowChanged();
            emit localAgentOverlayRectChanged();
        });
    }
    m_hostWindowExcludedApplied = false;
    syncMainWindowCaptureExclusion();
    emit hostWindowChanged();
    emit localAgentOverlayRectChanged();
}

void SessionLauncher::setRemoteViewportVisible(bool visible)
{
    if (m_remoteViewportVisible == visible) {
        return;
    }
    m_remoteViewportVisible = visible;
    if (!visible) {
        m_remoteContextFocused = false;
    } else {
        m_remoteContextFocused = (m_hostWindow == nullptr || m_hostWindow->isActive());
        pollDesktopFocusAndTopmost();
    }
    syncEmbeddedVisibility();
    syncUnifiedAgentState();
    emit remoteSessionChanged();
}

void SessionLauncher::updateRemoteViewportRect(qreal x, qreal y, qreal width, qreal height)
{
    if (width < 1.0 || height < 1.0) {
        return;
    }
    const qreal dpr = m_hostWindow ? std::max<qreal>(1.0, m_hostWindow->devicePixelRatio()) : 1.0;
    const QRect nextRect(
        static_cast<int>(std::lround(x * dpr)),
        static_cast<int>(std::lround(y * dpr)),
        std::max(1, static_cast<int>(std::lround(width * dpr))),
        std::max(1, static_cast<int>(std::lround(height * dpr))));
    if (m_hasRemoteViewportRect && m_remoteViewportRect == nextRect) {
        return;
    }
    m_remoteViewportRect = nextRect;
    m_hasRemoteViewportRect = true;
    sendEmbeddedRect();
}

void SessionLauncher::focusRemoteSession()
{
    if (m_activeSessionChildShown) {
        sendEmbeddedCommand("FOCUS\n");
    }
}

void SessionLauncher::closeRemoteSession()
{
    stopActiveSessionProcess(true);
}

QString SessionLauncher::remoteResolutionText() const
{
    if (m_remoteVideoWidth <= 0 || m_remoteVideoHeight <= 0) {
        return QStringLiteral("--");
    }
    return QStringLiteral("%1×%2").arg(m_remoteVideoWidth).arg(m_remoteVideoHeight);
}

int SessionLauncher::localScreenPhysicalWidth() const
{
    QScreen *screen = m_hostWindow ? m_hostWindow->screen() : nullptr;
    if (screen == nullptr) {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen == nullptr) {
        return 0;
    }
    const qreal dpr = std::max<qreal>(1.0, screen->devicePixelRatio());
    return static_cast<int>(std::lround(static_cast<qreal>(screen->size().width()) * dpr));
}

int SessionLauncher::localScreenPhysicalHeight() const
{
    QScreen *screen = m_hostWindow ? m_hostWindow->screen() : nullptr;
    if (screen == nullptr) {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen == nullptr) {
        return 0;
    }
    const qreal dpr = std::max<qreal>(1.0, screen->devicePixelRatio());
    return static_cast<int>(std::lround(static_cast<qreal>(screen->size().height()) * dpr));
}

QString SessionLauncher::remoteLatencyText() const
{
    if (m_remoteLatencyMs < 0.0) {
        return QStringLiteral("--");
    }
    if (m_remoteLatencyMs < 10.0) {
        return QStringLiteral("%1 ms").arg(m_remoteLatencyMs, 0, 'f', 1);
    }
    return QStringLiteral("%1 ms").arg(static_cast<qlonglong>(std::lround(m_remoteLatencyMs)));
}

QString SessionLauncher::remoteActiveDisplayLabel() const
{
    if (m_remoteDisplayCount <= 0 || m_remoteActiveDisplayIndex < 0) {
        return QStringLiteral("--");
    }
    return tr("显示器 %1").arg(m_remoteActiveDisplayIndex + 1);
}

bool SessionLauncher::remoteCurrentCodecSupports444() const
{
    const quint32 bit444 = formatBitFor(m_remoteActiveCodec, true);
    if (bit444 == 0) {
        return false;
    }
    if (m_remoteCommonFormatMask != 0) {
        return (m_remoteCommonFormatMask & bit444) != 0;
    }
    return m_remoteActiveChroma444;
}

bool SessionLauncher::remoteCurrentCodecSupports420() const
{
    const quint32 bit420 = formatBitFor(m_remoteActiveCodec, false);
    if (bit420 == 0) {
        return false;
    }
    if (m_remoteCommonFormatMask != 0) {
        return (m_remoteCommonFormatMask & bit420) != 0;
    }
    return !m_remoteActiveChroma444;
}

QString SessionLauncher::remoteActiveFormatLabel() const
{
    return formatVideoCodecName(m_remoteActiveCodec);
}

void SessionLauncher::selectRemoteDisplay(int displayIndex)
{
    if (displayIndex < 0 || displayIndex >= static_cast<int>(PF_MAX_DISPLAYS)) {
        return;
    }
    sendEmbeddedCommand(QStringLiteral("SELECT_DISPLAY %1\n").arg(displayIndex).toLatin1());
}

void SessionLauncher::selectRemoteFormat(int codec, bool chroma444)
{
    const quint32 bit = formatBitFor(codec, chroma444);
    if (bit == 0) {
        return;
    }
    if (m_remoteCommonFormatMask != 0 && (m_remoteCommonFormatMask & bit) == 0) {
        return;
    }
    m_hasPendingFormatSwitch = true;
    m_pendingFormatSwitchCodec = codec;
    m_pendingFormatSwitchChroma444 = chroma444;
    m_pendingFormatSwitchDeadlineMs = QDateTime::currentMSecsSinceEpoch() + 3000;
    persistRemoteDeviceFormat(codec, chroma444);
    sendEmbeddedCommand(QStringLiteral("SELECT_FORMAT %1 %2\n").arg(codec).arg(chroma444 ? 1 : 0).toLatin1());
}

void SessionLauncher::setRemoteResolutionMode(const QString &mode)
{
    const QString norm = QString::fromStdString(pf::client::normalize_resolution_mode(mode.toStdString()));
    const bool activeChanged = (m_remoteResolutionMode != norm);
    m_remoteResolutionMode = norm;
    if (m_defaultResolutionMode != norm) {
        m_defaultResolutionMode = norm;
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("remote/resolutionMode"), norm);
        emit sessionOptionsChanged();
    }
    if (activeChanged) {
        emit remoteStreamConfigChanged();
    }
    if (m_hasActiveSession) {
        sendEmbeddedCommand(QStringLiteral("SET_RES_MODE %1\n").arg(norm).toLatin1());
        if (norm == QStringLiteral("match_device")) {
            m_matchDeviceAppliedForSession = true;
            applyMatchDeviceDisplayMode();
        }
    }
}

void SessionLauncher::applyMatchDeviceDisplayMode()
{
    if (!m_hasActiveSession) {
        return;
    }
    const int targetW = localScreenPhysicalWidth();
    const int targetH = localScreenPhysicalHeight();
    if (targetW <= 0 || targetH <= 0) {
        return;
    }
    int chosenW = targetW;
    int chosenH = targetH;
    int chosenHz = 0;
    if (!m_remoteDisplayModes.isEmpty()) {
        bool exactFound = false;
        double bestAspectDiff = 1e18;
        long long bestAreaDiff = (1LL << 60);
        const double targetAspect = static_cast<double>(targetW) / static_cast<double>(targetH);
        const long long targetArea = static_cast<long long>(targetW) * static_cast<long long>(targetH);
        for (const QVariant &v : m_remoteDisplayModes) {
            const QVariantMap m = v.toMap();
            const int mw = m.value(QStringLiteral("width")).toInt();
            const int mh = m.value(QStringLiteral("height")).toInt();
            const int mhz = m.value(QStringLiteral("refreshHz")).toInt();
            if (mw <= 0 || mh <= 0) {
                continue;
            }
            if (mw == targetW && mh == targetH) {
                chosenW = mw;
                chosenH = mh;
                chosenHz = std::max(0, mhz);
                exactFound = true;
                break;
            }
            const double aspect = static_cast<double>(mw) / static_cast<double>(mh);
            double adiff = std::abs(aspect - targetAspect);
            if (adiff < 0.035) {
                adiff = 0.0;
            }
            const long long area = static_cast<long long>(mw) * static_cast<long long>(mh);
            const long long areaDiff = std::llabs(area - targetArea);
            if (adiff < bestAspectDiff || (adiff == bestAspectDiff && areaDiff < bestAreaDiff)) {
                bestAspectDiff = adiff;
                bestAreaDiff = areaDiff;
                chosenW = mw;
                chosenH = mh;
                chosenHz = std::max(0, mhz);
            }
        }
        (void)exactFound;
    }
    setRemoteDisplayMode(chosenW, chosenH, chosenHz);
}

void SessionLauncher::setRemoteDisplayMode(int width, int height, int refreshHz)
{
    if (!m_hasActiveSession || width < 0 || height < 0 || refreshHz < 0 || ((width == 0) != (height == 0))) {
        return;
    }
    sendEmbeddedCommand(QStringLiteral("SET_DISPLAY_MODE %1 %2 %3\n").arg(width).arg(height).arg(refreshHz).toLatin1());
}

void SessionLauncher::restoreRemoteDisplayMode()
{
    if (!m_hasActiveSession) {
        return;
    }
    m_matchDeviceAppliedForSession = false;
    if (m_remoteResolutionMode == QStringLiteral("match_device")) {
        m_remoteResolutionMode = QStringLiteral("native");
        if (m_defaultResolutionMode == QStringLiteral("match_device")) {
            m_defaultResolutionMode = QStringLiteral("native");
            QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
            settings.setValue(QStringLiteral("remote/resolutionMode"), m_defaultResolutionMode);
            emit sessionOptionsChanged();
        }
        emit remoteStreamConfigChanged();
        sendEmbeddedCommand("SET_RES_MODE native\n");
    }
    sendEmbeddedCommand("SET_DISPLAY_MODE 0 0 0\n");
}

void SessionLauncher::applySessionBitrateOnly(int clampedKbps, bool fixedMode)
{
    const QString nextMode = fixedMode ? QStringLiteral("fixed") : QStringLiteral("auto");
    const bool activeChanged = (m_remoteBitrateKbps != clampedKbps || m_remoteBitrateMode != nextMode);
    m_remoteBitrateKbps = clampedKbps;
    m_remoteBitrateMode = nextMode;
    if (activeChanged) {
        emit remoteStreamConfigChanged();
    }
    if (m_hasActiveSession) {
        sendEmbeddedCommand(QStringLiteral("SET_BITRATE %1 %2\n").arg(clampedKbps).arg(fixedMode ? 1 : 0).toLatin1());
    }
}

void SessionLauncher::setRemoteBitrate(int bitrateKbps, bool fixedMode)
{
    const int clamped = static_cast<int>(
        pf::client::clamp_stream_bitrate_kbps(bitrateKbps > 0 ? static_cast<uint32_t>(bitrateKbps) : 0u));
    const QString nextMode = fixedMode ? QStringLiteral("fixed") : QStringLiteral("auto");
    bool defaultChanged = false;
    if (m_defaultBitrateKbps != clamped || m_defaultBitrateMode != nextMode) {
        m_defaultBitrateKbps = clamped;
        m_defaultBitrateMode = nextMode;
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("remote/bitrateKbps"), clamped);
        settings.setValue(QStringLiteral("remote/bitrateMode"), nextMode);
        defaultChanged = true;
    }
    if (defaultChanged) {
        emit sessionOptionsChanged();
    }
    applySessionBitrateOnly(clamped, fixedMode);
}

bool SessionLauncher::remoteHasUnlockSecret() const
{
    if (m_remoteSessionDeviceId.isEmpty() || m_activeSessionFingerprint.isEmpty()) {
        return false;
    }
    const auto *dev = m_history.find(m_remoteSessionDeviceId);
    return dev != nullptr && dev->fingerprint == m_activeSessionFingerprint && dev->hasUnlockSecret();
}

bool SessionLauncher::remoteAutoUnlockEnabled() const
{
    if (m_remoteSessionDeviceId.isEmpty()) {
        return true;
    }
    const auto *dev = m_history.find(m_remoteSessionDeviceId);
    return dev != nullptr ? dev->autoUnlock : true;
}

QString SessionLauncher::remoteUnlockKind() const
{
    if (m_remoteSessionDeviceId.isEmpty()) {
        return QStringLiteral("password");
    }
    const auto *dev = m_history.find(m_remoteSessionDeviceId);
    return dev != nullptr ? dev->unlockKind : QStringLiteral("password");
}

bool SessionLauncher::saveDeviceUnlockCredential(const QString &deviceId, const QString &plainSecret,
                                                 const QString &unlockKind, bool autoUnlock)
{
    for (const auto &ad : m_accountDevices) {
        if (QString::fromStdString(ad.device_id) == deviceId) {
            m_history.ensureAccountDeviceShell(deviceId, QString::fromStdString(ad.host_name),
                                               QString::fromStdString(ad.os_platform),
                                               QString::fromStdString(ad.cert_fp_hex));
            break;
        }
    }
    if (!m_history.setUnlockCredential(deviceId, plainSecret, unlockKind, autoUnlock)) {
        return false;
    }
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_history.save(settings);
    settings.sync();
    emit recentDevicesChanged();
    if (deviceId == m_remoteSessionDeviceId) {
        emit remoteUnlockChanged();
    }
    return true;
}

bool SessionLauncher::clearDeviceUnlockCredential(const QString &deviceId)
{
    if (!m_history.clearUnlockCredential(deviceId)) {
        return false;
    }
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_history.save(settings);
    settings.sync();
    emit recentDevicesChanged();
    if (deviceId == m_remoteSessionDeviceId) {
        emit remoteUnlockChanged();
    }
    return true;
}

void SessionLauncher::sendUnlockPayload(const QString &plainSecret, const QString &unlockKind, bool sendSas)
{
    if (!m_hasActiveSession || !m_activeSessionEmbedded) {
        return;
    }
    QByteArray utf8 = plainSecret.toUtf8();
    const int kindVal = (DeviceHistory::normalizeUnlockKind(unlockKind) == QStringLiteral("pin")) ? 1 : 0;
    QByteArray hex = utf8.isEmpty() ? QByteArrayLiteral("-") : utf8.toHex();
    QByteArray cmd = QByteArrayLiteral("UNLOCK ") + QByteArray::number(kindVal) + ' '
        + (sendSas ? '1' : '0') + ' ' + hex + '\n';
    sendEmbeddedCommand(cmd);
    if (!utf8.isEmpty()) std::fill(utf8.begin(), utf8.end(), '\0');
    if (!hex.isEmpty()) std::fill(hex.begin(), hex.end(), '\0');
    if (!cmd.isEmpty()) std::fill(cmd.begin(), cmd.end(), '\0');
}

void SessionLauncher::unlockRemoteNow(bool sendSas)
{
    if (!m_hasActiveSession || !m_activeSessionEmbedded || !m_remoteLocked || !m_remoteCanUnlock || m_remoteUnlockBusy) {
        return;
    }
    if (m_remoteSessionDeviceId.isEmpty() || m_activeSessionFingerprint.isEmpty()) {
        return;
    }
    const auto *dev = m_history.find(m_remoteSessionDeviceId);
    if (dev == nullptr || dev->fingerprint != m_activeSessionFingerprint || !dev->hasUnlockSecret()) {
        return;
    }
    QString secret = dev->unlockSecret();
    if (secret.isEmpty()) {
        m_remoteUnlockError = true;
        m_remoteUnlockStatusText = tr("无法读取本地加密解锁凭据，请重新设置");
        emit remoteUnlockChanged();
        return;
    }
    m_remoteUnlockBusy = true;
    m_remoteUnlockError = false;
    m_remoteUnlockStatusText = tr("正在使用本地凭据解锁远端…");
    if (m_remoteUnlockTimeoutTimer != nullptr) {
        m_remoteUnlockTimeoutTimer->start();
    }
    emit remoteUnlockChanged();
    sendUnlockPayload(secret, dev->unlockKind, sendSas);
    secret.fill(QChar(0));
}

bool SessionLauncher::unlockRemoteWithSecret(const QString &plainSecret, const QString &unlockKind,
                                             bool saveToDevice, bool autoUnlock, bool sendSas)
{
    QByteArray utf8 = plainSecret.toUtf8();
    const bool validSecret =
        pf::client::is_valid_unlock_secret(std::string_view(utf8.constData(), static_cast<size_t>(utf8.size())));
    const qsizetype utf8Size = utf8.size();
    if (!utf8.isEmpty()) {
        std::fill(utf8.begin(), utf8.end(), '\0');
    }
    if (!validSecret) {
        m_remoteUnlockError = true;
        if (utf8Size == 0) {
            m_remoteUnlockStatusText = tr("请输入解锁密码或 PIN 码");
        } else if (utf8Size > 128) {
            m_remoteUnlockStatusText = tr("解锁密码长度不能超过 128 字节（UTF-8）");
        } else {
            m_remoteUnlockStatusText = tr("解锁密码包含不支持的控制字符，请重新输入");
        }
        emit remoteUnlockChanged();
        return false;
    }

    const QString normKind = DeviceHistory::normalizeUnlockKind(unlockKind);
    if (saveToDevice && !m_remoteSessionDeviceId.isEmpty()) {
        saveDeviceUnlockCredential(m_remoteSessionDeviceId, plainSecret, normKind, autoUnlock);
    }
    if (!m_hasActiveSession || !m_remoteLocked || !m_remoteCanUnlock) {
        m_remoteUnlockError = true;
        m_remoteUnlockStatusText = tr("当前会话未处于可解锁的锁屏状态");
        emit remoteUnlockChanged();
        return false;
    }
    if (m_remoteUnlockBusy) {
        m_remoteUnlockError = true;
        m_remoteUnlockStatusText = tr("正在解锁中，请稍候…");
        emit remoteUnlockChanged();
        return false;
    }
    m_autoUnlockAttemptedForLockCycle = true;
    m_remoteUnlockBusy = true;
    m_remoteUnlockError = false;
    m_remoteUnlockStatusText = tr("正在解锁远端…");
    if (m_remoteUnlockTimeoutTimer != nullptr) {
        m_remoteUnlockTimeoutTimer->start();
    }
    emit remoteUnlockChanged();
    sendUnlockPayload(plainSecret, normKind, sendSas);
    return true;
}

void SessionLauncher::sendRemoteCtrlAltDel()
{
    if (!m_hasActiveSession || !m_remoteCanUnlock) {
        return;
    }
    sendUnlockPayload(QString(), QStringLiteral("password"), true);
}

void SessionLauncher::maybeAutoUnlockRemote()
{
    if (!m_hasActiveSession || !m_remoteSessionConnected || !m_remoteLocked || !m_remoteCanUnlock
        || m_remoteUnlockBusy || m_autoUnlockAttemptedForLockCycle) {
        return;
    }
    if (m_remoteSessionDeviceId.isEmpty() || m_activeSessionFingerprint.isEmpty()) {
        return;
    }
    const auto *dev = m_history.find(m_remoteSessionDeviceId);
    if (dev == nullptr || dev->fingerprint != m_activeSessionFingerprint || !dev->hasUnlockSecret() || !dev->autoUnlock) {
        return;
    }
    // 单次锁屏周期内仅自动尝试 1 次，防止密码变更时反复错码导致 Windows 账号被锁定。
    m_autoUnlockAttemptedForLockCycle = true;
    unlockRemoteNow(false);
}

void SessionLauncher::setRemoteAudioMuted(bool muted)
{
    if (!m_hasActiveSession) {
        return;
    }
    if (m_remoteAudioMuted != muted) {
        m_remoteAudioMuted = muted;
        emit remoteSessionChanged();
    }
    sendEmbeddedCommand(muted ? QByteArrayLiteral("SET_MUTE 1\n") : QByteArrayLiteral("SET_MUTE 0\n"));
}

void SessionLauncher::toggleRemoteAudioMute()
{
    setRemoteAudioMuted(!m_remoteAudioMuted);
}

void SessionLauncher::setRemoteSystemKeysGrabbed(bool grabbed)
{
    if (!m_hasActiveSession) {
        return;
    }
    if (m_remoteSystemKeysGrabbed != grabbed) {
        m_remoteSystemKeysGrabbed = grabbed;
        emit remoteSessionChanged();
    }
    sendEmbeddedCommand(grabbed ? QByteArrayLiteral("SET_KEY_GRAB 1\n") : QByteArrayLiteral("SET_KEY_GRAB 0\n"));
}

void SessionLauncher::toggleRemoteSystemKeysGrab()
{
    setRemoteSystemKeysGrabbed(!m_remoteSystemKeysGrabbed);
}

void SessionLauncher::setRemotePrivacyScreen(bool enabled)
{
    if (!m_hasActiveSession || !m_remotePrivacySupported) {
        return;
    }
    if (m_remotePrivacyEnabled != enabled) {
        m_remotePrivacyEnabled = enabled;
        emit remoteSessionChanged();
    }
    sendEmbeddedCommand(enabled ? QByteArrayLiteral("SET_PRIVACY 1\n") : QByteArrayLiteral("SET_PRIVACY 0\n"));
}

void SessionLauncher::toggleRemotePrivacyScreen()
{
    setRemotePrivacyScreen(!m_remotePrivacyEnabled);
}

void SessionLauncher::sendRemoteDroppedUrls(const QList<QUrl> &urls)
{
    if (!m_hasActiveSession || urls.isEmpty()) {
        return;
    }
#if defined(_WIN32)
    QByteArray cmd("DROP_FILES");
    int count = 0;
    for (const QUrl &u : urls) {
        if (!u.isLocalFile()) {
            continue;
        }
        const QString localPath = QDir::toNativeSeparators(u.toLocalFile());
        if (localPath.isEmpty()) {
            continue;
        }
        cmd.append(' ');
        cmd.append(percentEncodePathToken(localPath.toUtf8()));
        if (++count >= 512) {
            break;
        }
    }
    if (count > 0) {
        cmd.append('\n');
        sendEmbeddedCommand(cmd);
    }
#else
    Q_UNUSED(urls);
#endif
}

void SessionLauncher::toggleRemoteRelativeMouse()
{
    if (!m_hasActiveSession) {
        return;
    }
    sendEmbeddedCommand(QByteArrayLiteral("TOGGLE_REL_MOUSE\n"));
}

bool SessionLauncher::hasServerConfig() const
{
    return m_account.isLoggedIn();
}

QString SessionLauncher::serverAddress() const
{
    if (!m_account.httpsAddress.isEmpty()) {
        return m_account.httpsAddress;
    }
    return ServerSettings::builtinAddress();
}

int SessionLauncher::accountOnlineDeviceCount() const
{
    int n = 0;
    const std::string selfId = m_localDeviceId.toStdString();
    for (const auto &d : m_accountDevices) {
        if (d.device_id != selfId && d.online) {
            ++n;
        }
    }
    return n;
}

int SessionLauncher::accountTotalDeviceCount() const
{
    int n = 0;
    const std::string selfId = m_localDeviceId.toStdString();
    for (const auto &d : m_accountDevices) {
        if (d.device_id != selfId) {
            ++n;
        }
    }
    return n;
}

QVariantList SessionLauncher::recentDevices() const
{
    QVariantList merged;
    QSet<QString> seenAccountIds;
    const std::string selfId = m_localDeviceId.toStdString();

    for (const auto &ad : m_accountDevices) {
        if (ad.device_id == selfId) {
            continue;
        }
        const QString devId = QString::fromStdString(ad.device_id);
        seenAccountIds.insert(devId);

        QVariantMap item;
        item.insert(QStringLiteral("deviceId"), devId);
        item.insert(QStringLiteral("hostName"),
                    ad.host_name.empty() ? tr("远程设备") : QString::fromStdString(ad.host_name));
        item.insert(QStringLiteral("platform"),
                    DeviceHistory::normalizePlatform(QString::fromStdString(ad.os_platform)));
        item.insert(QStringLiteral("lastConnected"),
                    ad.last_seen_epoch_sec > 0
                        ? QDateTime::fromSecsSinceEpoch(static_cast<qint64>(ad.last_seen_epoch_sec), QTimeZone::UTC)
                              .toLocalTime()
                        : QDateTime::currentDateTime());
        item.insert(QStringLiteral("sameAccount"), true);
        item.insert(QStringLiteral("online"), ad.online);
        item.insert(QStringLiteral("busy"), ad.busy);
        item.insert(QStringLiteral("oneClickReady"), !ad.unsealed_owner_secret.empty());

        if (const auto *hist = m_history.find(devId); hist != nullptr) {
            item.insert(QStringLiteral("hasUnlockSecret"), hist->hasUnlockSecret());
            item.insert(QStringLiteral("unlockKind"), hist->unlockKind);
            item.insert(QStringLiteral("autoUnlock"), hist->autoUnlock);
        } else {
            item.insert(QStringLiteral("hasUnlockSecret"), false);
            item.insert(QStringLiteral("unlockKind"), QStringLiteral("password"));
            item.insert(QStringLiteral("autoUnlock"), true);
        }
        merged.push_back(item);
    }

    const QVariantList histList = m_history.model();
    for (const QVariant &v : histList) {
        QVariantMap m = v.toMap();
        const QString devId = m.value(QStringLiteral("deviceId")).toString();
        if (seenAccountIds.contains(devId)) {
            continue;
        }
        // 过滤仅用于暂存同账号解锁配置的空历史壳（未保存过 8 位配对码也无直连 IP）
        if (const auto *hd = m_history.find(devId);
            hd != nullptr && hd->pairingCode().isEmpty() && hd->lastDirectAddress.isEmpty()) {
            continue;
        }
        m.insert(QStringLiteral("sameAccount"), false);
        m.insert(QStringLiteral("online"), false);
        m.insert(QStringLiteral("busy"), false);
        merged.push_back(m);
    }
    return merged;
}

QString SessionLauncher::connectionStage() const
{
    return QString::fromStdString(
        pf::client::compute_connection_stage(m_hasActiveSession, m_remoteSessionConnected, m_remoteFrameReady));
}

QString SessionLauncher::relayStatus() const
{
    return QString::fromStdString(
        pf::client::compute_relay_status(hasServerConfig(), m_signalingOnline, m_relayTimedOut));
}

bool SessionLauncher::relayUnavailable() const
{
    return relayStatus() == QStringLiteral("unavailable");
}

void SessionLauncher::syncRelayTimeoutWatchdog()
{
    const bool configured = hasServerConfig();
    const bool hostActive = (m_hostState == QStringLiteral("starting") || m_hostState == QStringLiteral("ready")
                             || m_hostState == QStringLiteral("connected"));
    if (!configured || m_signalingOnline || !hostActive) {
        if (m_relayTimeoutTimer != nullptr) {
            m_relayTimeoutTimer->stop();
        }
        m_relayTimedOut = false;
    } else if (!m_relayTimedOut && m_relayTimeoutTimer != nullptr && !m_relayTimeoutTimer->isActive()) {
        m_relayTimeoutTimer->start();
    }
    emit relayStatusChanged();
}

void SessionLauncher::setDeviceSearchQuery(const QString &query)
{
    if (m_deviceSearchQuery == query) {
        return;
    }
    m_deviceSearchQuery = query;
    emit deviceSearchQueryChanged();
}

bool SessionLauncher::deviceMatchesQuery(const QString &deviceId, const QString &hostName, const QString &query) const
{
    return pf::client::device_matches_query(deviceId.toStdString(), hostName.toStdString(), query.toStdString());
}

QVariantList SessionLauncher::filteredAccountDevices() const
{
    QVariantList out;
    const QVariantList all = recentDevices();
    for (const QVariant &v : all) {
        const QVariantMap m = v.toMap();
        if (!m.value(QStringLiteral("sameAccount")).toBool()) {
            continue;
        }
        if (deviceMatchesQuery(m.value(QStringLiteral("deviceId")).toString(),
                               m.value(QStringLiteral("hostName")).toString(), m_deviceSearchQuery)) {
            out.push_back(m);
        }
    }
    return out;
}

QVariantList SessionLauncher::filteredRecentDevices() const
{
    QVariantList out;
    const QVariantList all = recentDevices();
    for (const QVariant &v : all) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("sameAccount")).toBool()) {
            continue;
        }
        if (deviceMatchesQuery(m.value(QStringLiteral("deviceId")).toString(),
                               m.value(QStringLiteral("hostName")).toString(), m_deviceSearchQuery)) {
            out.push_back(m);
        }
    }
    return out;
}

void SessionLauncher::clearLastSessionError()
{
    if (m_lastSessionErrorDeviceId.isEmpty() && m_lastSessionErrorCategory.isEmpty()
        && m_lastSessionErrorMessage.isEmpty()) {
        return;
    }
    m_lastSessionErrorDeviceId.clear();
    m_lastSessionErrorCategory.clear();
    m_lastSessionErrorMessage.clear();
    emit lastSessionErrorChanged();
}

void SessionLauncher::setLastSessionError(const QString &deviceId, const QString &category, const QString &message)
{
    m_lastSessionErrorDeviceId = deviceId;
    m_lastSessionErrorCategory = category;
    m_lastSessionErrorMessage = message;
    emit lastSessionErrorChanged();
}

void SessionLauncher::dismissPairExpired()
{
    if (m_pairExpiredDeviceId.isEmpty()) {
        return;
    }
    m_pairExpiredDeviceId.clear();
    emit pairExpiredChanged();
}

void SessionLauncher::setPairExpiredDevice(const QString &deviceId)
{
    if (m_pairExpiredDeviceId == deviceId) {
        return;
    }
    m_pairExpiredDeviceId = deviceId;
    emit pairExpiredChanged();
}

void SessionLauncher::updateDevicePairingCodeAndReconnect(const QString &deviceId, const QString &newCode)
{
    const QString trimmedId = deviceId.trimmed();
    const QString trimmedCode = newCode.trimmed().toUpper();
    if (!DeviceHistory::validId(trimmedId) || !DeviceHistory::validCode(trimmedCode)) {
        const QString msg = tr("请输入有效的八位配对码");
        setLastSessionError(trimmedId, QStringLiteral("invalid_argument"), msg);
        emit sessionError(trimmedId, msg);
        return;
    }
    dismissPairExpired();
    const auto *device = m_history.find(trimmedId);
    const QString fp = device ? device->fingerprint : QString();
    const auto route = m_history.resolveReconnectRoute(trimmedId, hasServerConfig());
    if (route.kind == pf::client::ReconnectRouteKind::DirectIp) {
        startSession(QString::fromStdString(route.target), trimmedCode, QString::fromStdString(route.cert_fingerprint));
        return;
    }
    startSession(trimmedId, trimmedCode, fp);
}

void SessionLauncher::clearLastDisconnect()
{
    if (m_lastDisconnectDeviceId.isEmpty() && m_lastDisconnectReason.isEmpty()) {
        return;
    }
    m_lastDisconnectDeviceId.clear();
    m_lastDisconnectReason.clear();
    emit lastDisconnectChanged();
}

void SessionLauncher::setLastDisconnect(const QString &deviceId, const QString &reason)
{
    m_lastDisconnectDeviceId = deviceId;
    m_lastDisconnectReason = reason;
    emit lastDisconnectChanged();
}

void SessionLauncher::clearRemoteSessionNotice()
{
    if (m_remoteSessionNoticeTimer != nullptr) {
        m_remoteSessionNoticeTimer->stop();
    }
    if (!m_remoteSessionNotice.isEmpty()) {
        m_remoteSessionNotice.clear();
        emit remoteSessionNoticeChanged();
    }
}

void SessionLauncher::showRemoteSessionNotice(const QString &text, int ttlMs)
{
    m_remoteSessionNotice = text;
    emit remoteSessionNoticeChanged();
    if (m_remoteSessionNoticeTimer != nullptr) {
        if (ttlMs > 0 && !text.isEmpty()) {
            m_remoteSessionNoticeTimer->start(ttlMs);
        } else {
            m_remoteSessionNoticeTimer->stop();
        }
    }
}

void SessionLauncher::showRemoteNetworkNotice(const QString &text, int ttlMs)
{
    m_remoteNetworkNotice = text;
    emit remoteNetworkNoticeChanged();
    if (m_remoteNetworkNoticeTimer != nullptr) {
        if (ttlMs > 0 && !text.isEmpty()) {
            m_remoteNetworkNoticeTimer->start(ttlMs);
        } else {
            m_remoteNetworkNoticeTimer->stop();
        }
    }
}

void SessionLauncher::parseRemoteInputBlockedLine(const QByteArray &payload)
{
    bool blocked = false;
    uint32_t reason = 0;
    uint32_t remainingMs = 0;
    const QList<QByteArray> parts = payload.trimmed().split(' ');
    for (const QByteArray &token : parts) {
        const qsizetype eq = token.indexOf('=');
        if (eq <= 0) {
            continue;
        }
        const QByteArray k = token.left(eq);
        const QByteArray v = token.mid(eq + 1);
        if (k == "blocked") {
            blocked = (v.toInt() != 0);
        } else if (k == "reason") {
            reason = static_cast<uint32_t>(std::max(0, v.toInt()));
        } else if (k == "remaining_ms") {
            remainingMs = static_cast<uint32_t>(std::max(0, v.toInt()));
        }
    }
    const QString text = QString::fromStdString(pf::client::format_input_block_message(blocked, reason, remainingMs));
    if (m_remoteInputBlocked == blocked && m_remoteInputBlockReason == static_cast<int>(reason)
        && m_remoteInputBlockRemainingMs == static_cast<int>(remainingMs) && m_remoteInputBlockText == text) {
        return;
    }
    m_remoteInputBlocked = blocked;
    m_remoteInputBlockReason = static_cast<int>(reason);
    m_remoteInputBlockRemainingMs = static_cast<int>(remainingMs);
    m_remoteInputBlockText = text;
    emit remoteInputBlockChanged();
}

bool SessionLauncher::remoteCanForceRelay() const
{
    return m_hasActiveSession && m_remoteSessionConnected && !m_remoteSessionDirectIp && !m_activeSessionForceRelay
        && !m_remoteConnectionSwitching && m_remoteConnectionMode == PF_CONN_DIRECT
        && m_activeSessionProcess != nullptr && !m_remoteSessionTarget.isEmpty() && !m_activeSessionCode.isEmpty()
        && hasServerConfig();
}

bool SessionLauncher::remoteCanRestoreDirect() const
{
    return m_hasActiveSession && m_remoteSessionConnected && !m_remoteSessionDirectIp && m_remoteSwitchedFromP2p
        && !m_remoteConnectionSwitching && m_remoteConnectionMode == PF_CONN_RELAY
        && m_activeSessionProcess != nullptr && !m_remoteSessionTarget.isEmpty() && !m_activeSessionCode.isEmpty()
        && hasServerConfig();
}

void SessionLauncher::forceRemoteRelay()
{
    if (!remoteCanForceRelay()) {
        return;
    }
    switchRemoteConnectionPath(PathOverride::ForceRelay);
}

void SessionLauncher::restoreRemoteDirect()
{
    if (!remoteCanRestoreDirect()) {
        return;
    }
    switchRemoteConnectionPath(PathOverride::PreferDirect);
}

void SessionLauncher::switchRemoteConnectionPath(PathOverride pathOverride)
{
    if (pathOverride == PathOverride::Default || m_activeSessionProcess == nullptr) {
        return;
    }
    QProcess *oldProcess = m_activeSessionProcess;
    const bool embedded = m_activeSessionEmbedded;
    const QString target = m_remoteSessionTarget;
    const QString code = m_activeSessionCode;
    const QString fingerprint = m_activeSessionFingerprint;
    const quint64 generation = m_sessionGeneration;
    const bool toRelay = (pathOverride == PathOverride::ForceRelay);

    // 把旧进程从活跃会话上脱离：标记为主动关闭（其 finished 不再报错、不再清理会话），
    // 但保留远程页、标签与全屏状态，等它退出后再按目标通路重连同一设备。
    if (m_activeSessionUserClosed) {
        *m_activeSessionUserClosed = true;
    }
    m_activeSessionProcess = nullptr;
    m_activeSessionUserClosed.reset();
    m_activeSessionEmbedded = false;
    m_activeSessionChildShown = false;
    m_activeSessionForceRelay = toRelay;
    m_remoteSwitchedFromP2p = toRelay;
    m_remoteConnectionMode = PF_CONN_NONE;
    m_remoteConnectionSwitching = true;
    m_remoteConnectionSwitchTarget = toRelay ? PF_CONN_RELAY : PF_CONN_DIRECT;
    m_remoteSessionConnected = false;
    m_remoteFrameReady = false;
    m_remoteMouseLocked = false;
    m_remoteSessionStatus = toRelay ? tr("正在切换到 UDP 中继…") : tr("正在切回 P2P 直连…");
    m_remoteSessionStats.clear();
    m_remoteLatencyMs = -1.0;
    m_remoteRttMs = -1.0;
    emit remoteTelemetryChanged();
    emit remoteConnectionChanged();
    emit remoteSessionChanged();

    const auto launchSwitched = [this, target, code, fingerprint, generation, pathOverride] {
        if (generation != m_sessionGeneration || !m_remoteConnectionSwitching || m_activeSessionProcess != nullptr) {
            return;
        }
        startSession(target, code, fingerprint, false, pathOverride, kRelaySwitchBusyRetries);
    };
    if (oldProcess->state() == QProcess::NotRunning) {
        QTimer::singleShot(0, this, launchSwitched);
        return;
    }
    connect(oldProcess, &QProcess::finished, this,
            [this, launchSwitched] { QTimer::singleShot(kRelaySwitchSettleMs, this, launchSwitched); });
    if (embedded) {
        oldProcess->write("HIDE\nQUIT\n");
        oldProcess->closeWriteChannel();
    } else {
        oldProcess->terminate();
    }
    QPointer<QProcess> procGuard(oldProcess);
    QTimer::singleShot(2500, this, [procGuard] {
        if (procGuard && procGuard->state() != QProcess::NotRunning) {
            procGuard->kill();
        }
    });
}

void SessionLauncher::persistRemoteDeviceFormat(int codec, bool chroma444)
{
    if (m_remoteSessionDeviceId.isEmpty()) {
        return;
    }
    const QString codecName = codecCliName(codec);
    if (codecName.isEmpty()) {
        return;
    }
    if (m_history.setPreferredFormat(m_remoteSessionDeviceId, codecName, chroma444)) {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        m_history.save(settings);
        settings.sync();
    }
}

void SessionLauncher::resizeWindowToRemoteOneToOne(qreal topChromeHeight, qreal sideInset, qreal bottomInset)
{
    if (m_hostWindow.isNull() || remotePhysicalWidth() <= 0 || remotePhysicalHeight() <= 0) {
        return;
    }
    const auto vis = m_hostWindow->visibility();
    if (vis == QWindow::FullScreen || vis == QWindow::Maximized) {
        m_hostWindow->showNormal();
        QTimer::singleShot(0, this, [this, topChromeHeight, sideInset, bottomInset] {
            applyOneToOneWindowGeometry(topChromeHeight, sideInset, bottomInset);
        });
        return;
    }
    applyOneToOneWindowGeometry(topChromeHeight, sideInset, bottomInset);
}

void SessionLauncher::applyOneToOneWindowGeometry(qreal topChromeHeight, qreal sideInset, qreal bottomInset)
{
    const int targetRemoteW = remotePhysicalWidth();
    const int targetRemoteH = remotePhysicalHeight();
    if (m_hostWindow.isNull() || targetRemoteW <= 0 || targetRemoteH <= 0) {
        return;
    }
    const qreal dpr = std::max<qreal>(1.0, m_hostWindow->devicePixelRatio());
    const int viewportW = std::max(1, static_cast<int>(std::lround(static_cast<qreal>(targetRemoteW) / dpr)));
    const int viewportH = std::max(1, static_cast<int>(std::lround(static_cast<qreal>(targetRemoteH) / dpr)));
    const int minW = std::max(1, m_hostWindow->minimumWidth());
    const int minH = std::max(1, m_hostWindow->minimumHeight());
    int targetW = std::max(minW, viewportW + static_cast<int>(std::lround(std::max<qreal>(0.0, sideInset) * 2.0)));
    int targetH = std::max(minH, viewportH + static_cast<int>(std::lround(std::max<qreal>(0.0, topChromeHeight)
                                                                          + std::max<qreal>(0.0, bottomInset))));

    QScreen *screen = m_hostWindow->screen();
    if (screen == nullptr) {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen != nullptr) {
        const QRect avail = screen->availableGeometry();
        if (avail.width() > 0 && avail.height() > 0) {
            targetW = std::min(targetW, std::max(minW, avail.width()));
            targetH = std::min(targetH, std::max(minH, avail.height()));
            const int maxX = std::max(avail.left(), avail.left() + avail.width() - targetW);
            const int maxY = std::max(avail.top(), avail.top() + avail.height() - targetH);
            const int nextX = std::clamp(m_hostWindow->x(), avail.left(), maxX);
            const int nextY = std::clamp(m_hostWindow->y(), avail.top(), maxY);
            m_hostWindow->setGeometry(nextX, nextY, targetW, targetH);
            return;
        }
    }
    m_hostWindow->resize(targetW, targetH);
}

void SessionLauncher::rebuildAvailableFormats()
{
    struct Candidate {
        int codec;
        quint32 bit420;
        quint32 bit444;
    };
    static constexpr Candidate kOrder[] = {
        {PF_CODEC_AV1, PF_FORMAT_BIT_AV1, PF_FORMAT_BIT_AV1_444},
        {PF_CODEC_HEVC, PF_FORMAT_BIT_HEVC, PF_FORMAT_BIT_HEVC_444},
        {PF_CODEC_H264, PF_FORMAT_BIT_H264, PF_FORMAT_BIT_H264_444},
    };

    quint32 effectiveMask = m_remoteCommonFormatMask;
    if (effectiveMask == 0 && m_remoteActiveCodec != 0) {
        effectiveMask = formatBitFor(m_remoteActiveCodec, m_remoteActiveChroma444);
    }

    QVariantList list;
    for (const Candidate &c : kOrder) {
        const bool supports420 = (effectiveMask & c.bit420) != 0;
        const bool supports444 = (effectiveMask & c.bit444) != 0;
        if (!supports420 && !supports444) {
            continue;
        }
        QVariantMap item;
        item.insert(QStringLiteral("codec"), c.codec);
        item.insert(QStringLiteral("label"), formatVideoCodecName(c.codec));
        item.insert(QStringLiteral("supports420"), supports420);
        item.insert(QStringLiteral("supports444"), supports444);
        list.push_back(item);
    }
    m_remoteAvailableFormats = list;
}

void SessionLauncher::parseRemoteDisplaysLine(const QByteArray &payload)
{
    const QStringList tokens = QString::fromUtf8(payload).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (tokens.size() < 2) {
        return;
    }
    bool okActive = false;
    bool okCount = false;
    const int activeIdx = tokens[0].toInt(&okActive);
    const int count = tokens[1].toInt(&okCount);
    if (!okActive || !okCount || count < 0 || count > static_cast<int>(PF_MAX_DISPLAYS)) {
        return;
    }

    QVariantList nextDisplays;
    int activeW = 0;
    int activeH = 0;
    for (int i = 2; i < tokens.size(); ++i) {
        const QStringList parts = tokens[i].split(QLatin1Char(','));
        if (parts.size() < 5) {
            continue;
        }
        bool okIdx = false;
        bool okW = false;
        bool okH = false;
        const int idx = parts[0].toInt(&okIdx);
        const int w = parts[1].toInt(&okW);
        const int h = parts[2].toInt(&okH);
        const bool primary = parts[3] == QStringLiteral("1");
        if (!okIdx || !okW || !okH || idx < 0) {
            continue;
        }
        const QString rawName = parts[4] == QStringLiteral("-")
            ? QString()
            : QUrl::fromPercentEncoding(parts[4].toUtf8());
        QVariantMap entry;
        entry.insert(QStringLiteral("index"), idx);
        entry.insert(QStringLiteral("number"), idx + 1);
        entry.insert(QStringLiteral("width"), w);
        entry.insert(QStringLiteral("height"), h);
        entry.insert(QStringLiteral("primary"), primary);
        entry.insert(QStringLiteral("name"), rawName);
        entry.insert(QStringLiteral("label"), tr("显示器 %1").arg(idx + 1));
        entry.insert(QStringLiteral("resolution"),
                     (w > 0 && h > 0) ? QStringLiteral("%1×%2").arg(w).arg(h) : QString());
        nextDisplays.push_back(entry);
        if (idx == activeIdx) {
            activeW = w;
            activeH = h;
        }
    }

    const int effectiveCount = std::max(count, static_cast<int>(nextDisplays.size()));
    const bool physicalChanged =
        (activeW > 0 && activeH > 0 && (m_remotePhysicalWidth != activeW || m_remotePhysicalHeight != activeH));
    const bool displaysChanged = (m_remoteDisplays != nextDisplays)
        || (m_remoteActiveDisplayIndex != activeIdx)
        || (m_remoteDisplayCount != effectiveCount)
        || physicalChanged;
    if (activeW > 0 && activeH > 0) {
        m_remotePhysicalWidth = activeW;
        m_remotePhysicalHeight = activeH;
    }
    if (displaysChanged) {
        m_remoteDisplays = nextDisplays;
        m_remoteActiveDisplayIndex = activeIdx;
        m_remoteDisplayCount = effectiveCount;
        emit remoteDisplaysChanged();
    }
    if (m_remoteVideoWidth == 0 && m_remoteVideoHeight == 0 && activeW > 0 && activeH > 0) {
        m_remoteVideoWidth = activeW;
        m_remoteVideoHeight = activeH;
        emit remoteTelemetryChanged();
    }
}

void SessionLauncher::parseRemoteDisplayModesLine(const QByteArray &payload)
{
    const QStringList tokens = QString::fromUtf8(payload).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (tokens.size() < 4) {
        return;
    }
    const bool modified = (tokens[0] == QStringLiteral("1"));
    bool okOw = false;
    bool okOh = false;
    bool okCnt = false;
    const int origW = tokens[1].toInt(&okOw);
    const int origH = tokens[2].toInt(&okOh);
    const int count = tokens[3].toInt(&okCnt);
    if (!okOw || !okOh || !okCnt || count < 0 || count > static_cast<int>(PF_MAX_DISPLAY_MODES)) {
        return;
    }
    QVariantList nextModes;
    nextModes.reserve(count);
    for (int i = 4; i < tokens.size(); ++i) {
        const QStringList fields = tokens[i].split(QLatin1Char(','));
        if (fields.size() < 3) {
            continue;
        }
        bool okW = false;
        bool okH = false;
        bool okHz = false;
        const int w = fields[0].toInt(&okW);
        const int h = fields[1].toInt(&okH);
        const int hz = fields[2].toInt(&okHz);
        if (!okW || !okH || !okHz || w <= 0 || h <= 0) {
            continue;
        }
        QVariantMap item;
        item.insert(QStringLiteral("width"), w);
        item.insert(QStringLiteral("height"), h);
        item.insert(QStringLiteral("refreshHz"), hz);
        item.insert(QStringLiteral("label"),
                    hz > 0 ? QStringLiteral("%1×%2 · %3Hz").arg(w).arg(h).arg(hz)
                           : QStringLiteral("%1×%2").arg(w).arg(h));
        nextModes.push_back(item);
    }
    if (nextModes != m_remoteDisplayModes || modified != m_remoteDisplayModeModified
        || origW != m_remoteOriginalPhysicalWidth || origH != m_remoteOriginalPhysicalHeight) {
        m_remoteDisplayModes = nextModes;
        m_remoteDisplayModeModified = modified;
        m_remoteOriginalPhysicalWidth = origW;
        m_remoteOriginalPhysicalHeight = origH;
        emit remoteDisplayModesChanged();
    }
    if (m_hasActiveSession && m_remoteResolutionMode == QStringLiteral("match_device")
        && !modified && !m_matchDeviceAppliedForSession && !m_remoteDisplayModes.isEmpty()) {
        m_matchDeviceAppliedForSession = true;
        applyMatchDeviceDisplayMode();
    }
}

void SessionLauncher::parseRemoteLockStateLine(const QByteArray &payload)
{
    const QStringList tokens = QString::fromUtf8(payload).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const QHash<QString, QString> kv = parseKeyValues(tokens, 0);
    if (!kv.contains(QStringLiteral("locked"))) {
        return;
    }
    const bool locked = (kv.value(QStringLiteral("locked")) == QStringLiteral("1"));
    const bool canUnlock = (kv.value(QStringLiteral("can_unlock")) == QStringLiteral("1"));
    const bool changed = (locked != m_remoteLocked || canUnlock != m_remoteCanUnlock);
    m_remoteLocked = locked;
    m_remoteCanUnlock = canUnlock;
    if (!locked) {
        if (m_remoteUnlockTimeoutTimer != nullptr) {
            m_remoteUnlockTimeoutTimer->stop();
        }
        m_autoUnlockAttemptedForLockCycle = false;
        m_remoteUnlockBusy = false;
        m_remoteUnlockError = false;
        m_remoteUnlockStatusText.clear();
    }
    if (changed || !locked) {
        emit remoteUnlockChanged();
    }
    if (locked && canUnlock) {
        maybeAutoUnlockRemote();
    }
}

void SessionLauncher::parseRemoteUnlockResultLine(const QByteArray &payload)
{
    const QStringList tokens = QString::fromUtf8(payload).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const QHash<QString, QString> kv = parseKeyValues(tokens, 0);
    bool okStatus = false;
    const int st = kv.value(QStringLiteral("status")).toInt(&okStatus);
    if (!okStatus) {
        return;
    }
    m_remoteUnlockBusy = false;
    if (m_remoteUnlockTimeoutTimer != nullptr) {
        m_remoteUnlockTimeoutTimer->stop();
    }
    switch (st) {
    case PF_UNLOCK_STATUS_OK:
        m_remoteUnlockError = false;
        m_remoteUnlockStatusText.clear();
        break;
    case PF_UNLOCK_STATUS_NOT_LOCKED:
        m_remoteLocked = false;
        m_autoUnlockAttemptedForLockCycle = false;
        m_remoteUnlockError = false;
        m_remoteUnlockStatusText.clear();
        break;
    case PF_UNLOCK_STATUS_UNSUPPORTED:
        m_remoteUnlockError = true;
        m_remoteUnlockStatusText = tr("被控端未运行系统服务，无法解锁锁屏桌面");
        break;
    case PF_UNLOCK_STATUS_BUSY:
        m_remoteUnlockBusy = true;
        m_remoteUnlockError = false;
        m_remoteUnlockStatusText = tr("正在解锁远端…");
        if (m_remoteUnlockTimeoutTimer != nullptr) {
            m_remoteUnlockTimeoutTimer->start();
        }
        break;
    case PF_UNLOCK_STATUS_FAILED:
    default:
        m_remoteUnlockError = true;
        m_remoteUnlockStatusText = tr("解锁未完成，请核对已保存的密码/PIN 或手动点击密码框后重试");
        break;
    }
    emit remoteUnlockChanged();
}

void SessionLauncher::parseRemoteToolbarLine(const QByteArray &payload)
{
    const QStringList tokens = QString::fromUtf8(payload).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (tokens.isEmpty()) {
        return;
    }
    const QHash<QString, QString> kv = parseKeyValues(tokens, 0);

    bool telemetryChanged = false;
    if (kv.contains(QStringLiteral("res"))) {
        const QStringList dims = kv.value(QStringLiteral("res")).split(QLatin1Char('x'));
        if (dims.size() == 2) {
            bool okW = false;
            bool okH = false;
            const int w = dims[0].toInt(&okW);
            const int h = dims[1].toInt(&okH);
            if (okW && okH && w > 0 && h > 0 && (w != m_remoteVideoWidth || h != m_remoteVideoHeight)) {
                m_remoteVideoWidth = w;
                m_remoteVideoHeight = h;
                telemetryChanged = true;
            }
        }
    }
    if (kv.contains(QStringLiteral("lat"))) {
        bool okLat = false;
        const double lat = kv.value(QStringLiteral("lat")).toDouble(&okLat);
        if (okLat && std::abs(lat - m_remoteLatencyMs) >= 0.05) {
            m_remoteLatencyMs = lat;
            telemetryChanged = true;
        }
    }
    if (kv.contains(QStringLiteral("rtt"))) {
        bool okRtt = false;
        const double rtt = kv.value(QStringLiteral("rtt")).toDouble(&okRtt);
        if (okRtt && std::abs(rtt - m_remoteRttMs) >= 0.05) {
            m_remoteRttMs = rtt;
            telemetryChanged = true;
        }
    }
    if (kv.contains(QStringLiteral("target_kbps"))) {
        bool okTk = false;
        const int tk = kv.value(QStringLiteral("target_kbps")).toInt(&okTk);
        if (okTk && tk >= 0 && tk != m_remoteTargetBitrateKbps) {
            m_remoteTargetBitrateKbps = tk;
            telemetryChanged = true;
        }
    }
    if (kv.contains(QStringLiteral("rx_kbps"))) {
        bool okRk = false;
        const int rk = kv.value(QStringLiteral("rx_kbps")).toInt(&okRk);
        if (okRk && rk >= 0 && rk != m_remoteRxBitrateKbps) {
            m_remoteRxBitrateKbps = rk;
            telemetryChanged = true;
        }
    }
    if (telemetryChanged) {
        emit remoteTelemetryChanged();
    }
    if (kv.contains(QStringLiteral("abr_disabled"))) {
        const QString modeStr = kv.value(QStringLiteral("abr_disabled")) == QStringLiteral("1")
            ? QStringLiteral("fixed")
            : QStringLiteral("auto");
        if (modeStr != m_remoteBitrateMode) {
            m_remoteBitrateMode = modeStr;
            emit remoteStreamConfigChanged();
        }
    }

    bool formatChanged = false;
    bool activeFormatChanged = false;
    bool maskChanged = false;
    if (kv.contains(QStringLiteral("codec"))) {
        bool okCodec = false;
        const int codec = kv.value(QStringLiteral("codec")).toInt(&okCodec);
        if (okCodec && codec != m_remoteActiveCodec) {
            m_remoteActiveCodec = codec;
            activeFormatChanged = true;
            formatChanged = true;
        }
    }
    if (kv.contains(QStringLiteral("chroma444"))) {
        const bool c444 = kv.value(QStringLiteral("chroma444")) == QStringLiteral("1");
        if (c444 != m_remoteActiveChroma444) {
            m_remoteActiveChroma444 = c444;
            activeFormatChanged = true;
            formatChanged = true;
        }
    }
    if (kv.contains(QStringLiteral("mask"))) {
        bool okMask = false;
        const quint32 mask = kv.value(QStringLiteral("mask")).toUInt(&okMask);
        if (okMask && mask != m_remoteCommonFormatMask) {
            m_remoteCommonFormatMask = mask;
            maskChanged = true;
            formatChanged = true;
        }
    }
    if (maskChanged || (m_remoteAvailableFormats.isEmpty() && m_remoteActiveCodec != 0)) {
        rebuildAvailableFormats();
    }
    if (m_remoteActiveCodec != 0) {
        if (m_hasPendingFormatSwitch) {
            if (m_remoteActiveCodec == m_pendingFormatSwitchCodec
                && m_remoteActiveChroma444 == m_pendingFormatSwitchChroma444) {
                m_hasPendingFormatSwitch = false;
            } else if (QDateTime::currentMSecsSinceEpoch() >= m_pendingFormatSwitchDeadlineMs) {
                m_hasPendingFormatSwitch = false;
                if (!m_remoteSessionDirectIp) {
                    persistRemoteDeviceFormat(m_remoteActiveCodec, m_remoteActiveChroma444);
                }
            }
        } else if (activeFormatChanged && !m_remoteSessionDirectIp) {
            persistRemoteDeviceFormat(m_remoteActiveCodec, m_remoteActiveChroma444);
        }
    }
    if (formatChanged) {
        emit remoteFormatChanged();
    }

    if (kv.contains(QStringLiteral("conn"))) {
        bool okConn = false;
        const int conn = kv.value(QStringLiteral("conn")).toInt(&okConn);
        if (okConn && conn >= PF_CONN_NONE && conn <= PF_CONN_RELAY) {
            bool connectionChanged = false;
            if (conn != m_remoteConnectionMode) {
                m_remoteConnectionMode = conn;
                connectionChanged = true;
            }
            if (m_remoteConnectionSwitching && m_remoteSessionConnected
                && (conn == PF_CONN_DIRECT || conn == PF_CONN_RELAY)) {
                m_remoteConnectionSwitching = false;
                m_remoteConnectionSwitchTarget = PF_CONN_NONE;
                connectionChanged = true;
            }
            if (connectionChanged) {
                emit remoteConnectionChanged();
            }
        }
    }

    if (kv.contains(QStringLiteral("disp")) && kv.contains(QStringLiteral("disp_count"))) {
        bool okDisp = false;
        bool okCnt = false;
        const int disp = kv.value(QStringLiteral("disp")).toInt(&okDisp);
        const int cnt = kv.value(QStringLiteral("disp_count")).toInt(&okCnt);
        if (okDisp && okCnt && cnt > 0
            && (disp != m_remoteActiveDisplayIndex || cnt != m_remoteDisplayCount)) {
            m_remoteActiveDisplayIndex = disp;
            m_remoteDisplayCount = cnt;
            for (const QVariant &v : m_remoteDisplays) {
                const QVariantMap entry = v.toMap();
                if (entry.value(QStringLiteral("index")).toInt() == disp) {
                    const int pw = entry.value(QStringLiteral("width")).toInt();
                    const int ph = entry.value(QStringLiteral("height")).toInt();
                    if (pw > 0 && ph > 0) {
                        m_remotePhysicalWidth = pw;
                        m_remotePhysicalHeight = ph;
                    }
                    break;
                }
            }
            emit remoteDisplaysChanged();
        }
    }

    bool sessionControlsChanged = false;
    if (kv.contains(QStringLiteral("audio"))) {
        const bool audioOn = kv.value(QStringLiteral("audio")) == QStringLiteral("1");
        if (audioOn != m_remoteAudioActive) {
            m_remoteAudioActive = audioOn;
            sessionControlsChanged = true;
        }
    }
    if (kv.contains(QStringLiteral("mute"))) {
        const bool muteOn = kv.value(QStringLiteral("mute")) == QStringLiteral("1");
        if (muteOn != m_remoteAudioMuted) {
            m_remoteAudioMuted = muteOn;
            sessionControlsChanged = true;
        }
    }
    if (kv.contains(QStringLiteral("grab"))) {
        const bool grabOn = kv.value(QStringLiteral("grab")) == QStringLiteral("1");
        if (grabOn != m_remoteSystemKeysGrabbed) {
            m_remoteSystemKeysGrabbed = grabOn;
            sessionControlsChanged = true;
        }
    }
    if (kv.contains(QStringLiteral("priv_sup"))) {
        const bool privSup = kv.value(QStringLiteral("priv_sup")) == QStringLiteral("1");
        if (privSup != m_remotePrivacySupported) {
            m_remotePrivacySupported = privSup;
            sessionControlsChanged = true;
        }
    }
    if (kv.contains(QStringLiteral("priv_on"))) {
        const bool privOn = m_remotePrivacySupported && (kv.value(QStringLiteral("priv_on")) == QStringLiteral("1"));
        if (privOn != m_remotePrivacyEnabled) {
            m_remotePrivacyEnabled = privOn;
            sessionControlsChanged = true;
        }
    }
    if (sessionControlsChanged) {
        emit remoteSessionChanged();
    }

    if (kv.contains(QStringLiteral("xfer_act"))) {
        const bool xferAct = kv.value(QStringLiteral("xfer_act")) == QStringLiteral("1");
        const int xferPct = std::clamp(kv.value(QStringLiteral("xfer_pct")).toInt(), 0, 1000);
        const int xferDone = std::max(0, kv.value(QStringLiteral("xfer_done")).toInt());
        const int xferTot = std::max(0, kv.value(QStringLiteral("xfer_tot")).toInt());
        const uint xferSeq = kv.value(QStringLiteral("xfer_seq")).toUInt();
        bool transferChanged = false;
        if (xferAct != m_remoteTransferActive || xferPct != m_remoteTransferProgressPermille
            || xferDone != m_remoteTransferFilesDone || xferTot != m_remoteTransferFilesTotal) {
            m_remoteTransferActive = xferAct;
            m_remoteTransferProgressPermille = xferPct;
            m_remoteTransferFilesDone = xferDone;
            m_remoteTransferFilesTotal = xferTot;
            transferChanged = true;
        }
        if (xferAct) {
            if (m_remoteTransferToastTimer != nullptr) {
                m_remoteTransferToastTimer->stop();
            }
            const QString nextText = xferTot > 1
                ? tr("正在传文件 %1/%2 (%3%)").arg(xferDone).arg(xferTot).arg(xferPct / 10)
                : tr("正在传文件 %1%").arg(xferPct / 10);
            if (nextText != m_remoteTransferStatusText) {
                m_remoteTransferStatusText = nextText;
                transferChanged = true;
            }
        } else if (xferSeq != 0 && xferSeq != m_lastRemoteTransferSeq) {
            m_lastRemoteTransferSeq = xferSeq;
            m_remoteTransferStatusText = tr("已传至远端 Downloads\\Playfast（可 Ctrl+V）");
            transferChanged = true;
            if (m_remoteTransferToastTimer != nullptr) {
                m_remoteTransferToastTimer->start();
            }
        }
        if (transferChanged) {
            emit remoteTransferChanged();
        }
    }
}

void SessionLauncher::stopActiveSessionProcess(bool emitClosed)
{
    QProcess *process = m_activeSessionProcess;
    const bool embedded = m_activeSessionEmbedded;
    if (m_activeSessionUserClosed) {
        *m_activeSessionUserClosed = true;
    }
    const bool hadSession = m_hasActiveSession || process != nullptr;
    clearActiveSessionState(emitClosed && hadSession);

    if (process == nullptr) {
        return;
    }
    if (process->state() == QProcess::Running) {
        if (embedded) {
            process->write("QUIT\n");
            process->closeWriteChannel();
        } else {
            process->terminate();
        }
    }
    QPointer<QProcess> procGuard(process);
    QTimer::singleShot(2500, this, [procGuard] {
        if (procGuard && procGuard->state() != QProcess::NotRunning) {
            procGuard->kill();
        }
    });
}

bool SessionLauncher::agentSupported() const
{
#if defined(PF_AGENT_UI)
    return true;
#else
    return false;
#endif
}

QObject *SessionLauncher::agent() const
{
    return agentInRemoteMode() ? static_cast<QObject *>(m_agent) : static_cast<QObject *>(m_localAgent);
}

bool SessionLauncher::agentSuppressedByRemoteControl() const
{
    return m_hostState == QStringLiteral("connected");
}

bool SessionLauncher::agentBarShouldShow() const
{
    if (!agentSupported() || !m_agentBarEnabled || agentSuppressedByRemoteControl()) {
        return false;
    }
    if (agentInRemoteMode()) {
        return m_agent != nullptr && m_agent->hostAvailable();
    }
    return true;
}

bool SessionLauncher::agentInRemoteMode() const
{
    return m_hasActiveSession && m_remoteViewportVisible && !m_windowHiddenInTray && !m_windowMinimized
        && m_remoteContextFocused;
}

QString SessionLauncher::activeAgentTargetLabel() const
{
    if (!agentInRemoteMode()) {
        return tr("本机");
    }
    if (!m_remoteSessionLabel.isEmpty()) {
        return m_remoteSessionLabel;
    }
    if (!m_remoteSessionTarget.isEmpty()) {
        return m_remoteSessionTarget;
    }
    return tr("远端电脑");
}

QRect SessionLauncher::localAgentOverlayRect() const
{
    const QList<QScreen *> screens = QGuiApplication::screens();
    QScreen *picked = nullptr;
    if (m_localAgent != nullptr && !screens.isEmpty()) {
        const QString target = m_localAgent->displayTarget().trimmed();
        if (!target.isEmpty() && target.compare(QStringLiteral("auto"), Qt::CaseInsensitive) != 0) {
            bool okIdx = false;
            const int oneBased = target.toInt(&okIdx);
            if (okIdx && oneBased >= 1 && oneBased <= screens.size()) {
                picked = screens.at(oneBased - 1);
            } else {
                for (QScreen *s : screens) {
                    if (s != nullptr && s->name().compare(target, Qt::CaseInsensitive) == 0) {
                        picked = s;
                        break;
                    }
                }
            }
        }
    }
    if (picked == nullptr) {
        picked = QGuiApplication::primaryScreen();
    }
    if (picked == nullptr && !screens.isEmpty()) {
        picked = screens.first();
    }
    return picked != nullptr ? picked->geometry() : QRect(0, 0, 1920, 1080);
}

void SessionLauncher::setAgentBarEnabled(bool enabled)
{
    if (enabled && agentSuppressedByRemoteControl()) {
        emit activeAgentChanged();
        return;
    }
    if (m_agentBarEnabled == enabled) {
        return;
    }
    if (enabled && !agentInRemoteMode()) {
        rememberPreviousForegroundWindow();
    }
    m_agentBarEnabled = enabled;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("agent/barEnabled"), m_agentBarEnabled);
    }
    syncUnifiedAgentState();
}

void SessionLauncher::toggleAgentBar()
{
    if (!agentSupported() || agentSuppressedByRemoteControl()) {
        return;
    }
    setAgentBarEnabled(!m_agentBarEnabled);
}

void SessionLauncher::setWindowMinimized(bool minimized)
{
    if (m_windowMinimized == minimized) {
        return;
    }
    m_windowMinimized = minimized;
    if (minimized) {
        m_remoteContextFocused = false;
    }
    syncUnifiedAgentState();
}

void SessionLauncher::setWindowCaptureExcluded(QWindow *window, bool excluded)
{
#if defined(_WIN32)
    if (window == nullptr) {
        return;
    }
    static constexpr char kFilterName[] = "__pfCaptureExclusionFilter";
    auto *filter = static_cast<CaptureExclusionFilter *>(
        window->findChild<QObject *>(QLatin1String(kFilterName), Qt::FindDirectChildrenOnly));
    if (filter == nullptr) {
        filter = new CaptureExclusionFilter(window);
        filter->setObjectName(QLatin1String(kFilterName));
    }
    filter->setExcluded(excluded);
#else
    Q_UNUSED(window);
    Q_UNUSED(excluded);
#endif
}

void SessionLauncher::rememberPreviousForegroundWindow()
{
#if defined(_WIN32)
    HWND fg = GetForegroundWindow();
    HWND root = (fg != nullptr) ? GetAncestor(fg, GA_ROOT) : nullptr;
    if (root == nullptr) {
        root = fg;
    }
    if (root != nullptr && !isWin32HwndOwnedByPlayfast(root) && !isDesktopShellHwnd(root)) {
        m_prevExternalForegroundHwnd = reinterpret_cast<quintptr>(root);
    }
#endif
}

void SessionLauncher::restorePreviousForegroundWindow()
{
#if defined(_WIN32)
    HWND target = reinterpret_cast<HWND>(m_prevExternalForegroundHwnd);
    if (target != nullptr && IsWindow(target) && IsWindowVisible(target) && !IsIconic(target)
        && !isWin32HwndOwnedByPlayfast(target)) {
        SetForegroundWindow(target);
    }
#endif
}

void SessionLauncher::saveAgentBarPosition(int pillX, int pillY)
{
    const bool changed = (!m_agentBarHasCustomPos || m_agentBarPosX != pillX || m_agentBarPosY != pillY);
    m_agentBarHasCustomPos = true;
    m_agentBarPosX = pillX;
    m_agentBarPosY = pillY;
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    settings.setValue(QStringLiteral("agent/barHasCustomPos"), true);
    settings.setValue(QStringLiteral("agent/barPosX"), pillX);
    settings.setValue(QStringLiteral("agent/barPosY"), pillY);
    if (changed) {
        emit agentBarPosChanged();
    }
}

void SessionLauncher::resetAgentBarPosition()
{
    if (!m_agentBarHasCustomPos && m_agentBarPosX == 0 && m_agentBarPosY == 0) {
        return;
    }
    m_agentBarHasCustomPos = false;
    m_agentBarPosX = 0;
    m_agentBarPosY = 0;
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    settings.setValue(QStringLiteral("agent/barHasCustomPos"), false);
    settings.remove(QStringLiteral("agent/barPosX"));
    settings.remove(QStringLiteral("agent/barPosY"));
    emit agentBarPosChanged();
}

void SessionLauncher::setAgentBarCompactOrb(bool compact)
{
    if (m_agentBarCompactOrb == compact) {
        return;
    }
    m_agentBarCompactOrb = compact;
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    settings.setValue(QStringLiteral("agent/barCompactOrb"), m_agentBarCompactOrb);
    emit agentBarPosChanged();
}

QRect SessionLauncher::screenBoundsForPoint(int x, int y) const
{
    const QList<QScreen *> screens = QGuiApplication::screens();
    const QPoint pt(x, y);
    for (QScreen *s : screens) {
        if (s != nullptr && s->geometry().contains(pt)) {
            return s->geometry();
        }
    }
    QScreen *primary = QGuiApplication::primaryScreen();
    if (primary != nullptr) {
        return primary->geometry();
    }
    if (!screens.isEmpty() && screens.first() != nullptr) {
        return screens.first()->geometry();
    }
    return QRect(0, 0, 1920, 1080);
}

QPoint SessionLauncher::clampAgentBarPosition(int pillX, int pillY, int barWidth, int barHeight) const
{
    const int w = std::max(1, barWidth);
    const int h = std::max(1, barHeight);
    const QRect bounds = screenBoundsForPoint(pillX + w / 2, pillY + h / 2);
    constexpr int kMargin = 8;
    const int minX = bounds.x() + kMargin;
    const int maxX = std::max(minX, bounds.x() + bounds.width() - w - kMargin);
    const int minY = bounds.y() + kMargin;
    const int maxY = std::max(minY, bounds.y() + bounds.height() - h - kMargin);
    return QPoint(std::clamp(pillX, minX, maxX), std::clamp(pillY, minY, maxY));
}

QString SessionLauncher::localPlaybookFilePath() const
{
    QString base = qEnvironmentVariable("LOCALAPPDATA").trimmed();
    if (base.isEmpty()) {
        base = QDir::homePath() + QStringLiteral("/AppData/Local");
    }
    return QDir::toNativeSeparators(QDir(base).filePath(QStringLiteral("Playfast/agent_playbook.json")));
}

bool SessionLauncher::openLocalPlaybookFile() const
{
    const QString filePath = localPlaybookFilePath();
    const QFileInfo fi(filePath);
    QDir dir(fi.absolutePath());
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        return false;
    }
    if (!fi.exists()) {
        QFile f(filePath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write("{\n  \"schema\": 1,\n  \"updated_at\": 0,\n  \"entries\": []\n}\n");
            f.close();
        }
    }
#if defined(_WIN32)
    const std::wstring wpath = filePath.toStdWString();
    const HINSTANCE res = ShellExecuteW(nullptr, L"open", wpath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(res) > 32) {
        return true;
    }
    const std::wstring quotedArg = L"\"" + wpath + L"\"";
    const HINSTANCE fb = ShellExecuteW(nullptr, L"open", L"notepad.exe", quotedArg.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(fb) > 32;
#else
    return QDesktopServices::openUrl(QUrl::fromLocalFile(filePath));
#endif
}

void SessionLauncher::pollDesktopFocusAndTopmost()
{
#if defined(_WIN32)
    if (!agentSupported()) {
        return;
    }
    HWND fg = GetForegroundWindow();
    const bool fgChanged = (fg != reinterpret_cast<HWND>(m_lastPolledForegroundHwnd));
    m_lastPolledForegroundHwnd = reinterpret_cast<quintptr>(fg);
    HWND rootFg = (fg != nullptr) ? GetAncestor(fg, GA_ROOT) : nullptr;
    if (rootFg == nullptr) {
        rootFg = fg;
    }

    const QWindowList topWindows = QGuiApplication::topLevelWindows();
    bool fgIsAgentCompanion = false;
    bool fgIsPlayfastMainOrOwned = false;
    const HWND mainHwnd = (m_hostWindow != nullptr && m_hostWindow->winId() != 0)
        ? reinterpret_cast<HWND>(m_hostWindow->winId())
        : nullptr;
    if (rootFg != nullptr && rootFg == mainHwnd) {
        fgIsPlayfastMainOrOwned = true;
    }

    for (QWindow *w : topWindows) {
        if (w == nullptr) {
            continue;
        }
        const HWND wh = (w->winId() != 0) ? reinterpret_cast<HWND>(w->winId()) : nullptr;
        if (isAgentCompanionQWindow(w)) {
            if (wh != nullptr && (wh == rootFg || wh == fg)) {
                fgIsAgentCompanion = true;
            }
            if (wh != nullptr && w->isVisible() && (w->flags() & Qt::WindowStaysOnTopHint)) {
                const LONG_PTR exStyle = GetWindowLongPtrW(wh, GWL_EXSTYLE);
                if (fgChanged || (exStyle & WS_EX_TOPMOST) == 0) {
                    SetWindowPos(wh, HWND_TOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                }
            }
        } else if (wh != nullptr && wh == rootFg && isQWindowOwnedByMain(w, m_hostWindow)) {
            fgIsPlayfastMainOrOwned = true;
        }
    }

    if (rootFg != nullptr && !fgIsAgentCompanion && !fgIsPlayfastMainOrOwned && !isWin32HwndOwnedByPlayfast(rootFg)) {
        if (IsWindowVisible(rootFg) && !IsIconic(rootFg) && !isDesktopShellHwnd(rootFg)) {
            m_prevExternalForegroundHwnd = reinterpret_cast<quintptr>(rootFg);
        }
    }

    bool nextRemoteFocused = m_remoteContextFocused;
    if (!m_hasActiveSession || !m_remoteViewportVisible || m_windowHiddenInTray || m_windowMinimized) {
        nextRemoteFocused = false;
    } else if (fgIsAgentCompanion) {
        // 点击悬浮条或历史窗输入指令时，锁定进入前的本机/远端目标上下文不跳变。
        nextRemoteFocused = m_remoteContextFocused;
    } else if (fgIsPlayfastMainOrOwned) {
        nextRemoteFocused = true;
    } else if (rootFg != nullptr) {
        nextRemoteFocused = false;
    }

    if (nextRemoteFocused != m_remoteContextFocused) {
        m_remoteContextFocused = nextRemoteFocused;
        syncUnifiedAgentState();
    }
#endif
}

void SessionLauncher::syncMainWindowCaptureExclusion()
{
#if defined(_WIN32)
    if (m_hostWindow == nullptr) {
        return;
    }
    // AgentFloatingWindow already excludes its own HWND from capture; never black out the main window
    // when this PC acts as a controlled host while the local AI bar is enabled.
    const bool needExclude = m_captureExcluded;
    if (needExclude == m_hostWindowExcludedApplied) {
        return;
    }
    setWindowCaptureExcluded(m_hostWindow, needExclude);
    m_hostWindowExcludedApplied = needExclude;
#endif
}

void SessionLauncher::syncUnifiedAgentState()
{
    if (!agentSupported()) {
        return;
    }
    if (m_localAgentBridge != nullptr) {
        m_localAgentBridge->setPreferServicePipe(m_serviceManaged);
    }

    const bool nextRemote = agentInRemoteMode();
    const bool inboundHostConnected = (m_hostState == QStringLiteral("connected"));
    const bool switchedToRemote = (!m_lastAgentInRemoteMode && nextRemote);
    const bool switchedToLocal = (m_lastAgentInRemoteMode && !nextRemote);
    m_lastAgentInRemoteMode = nextRemote;
    m_lastHostInboundConnected = inboundHostConnected;

    if (m_foregroundPollTimer != nullptr) {
        const bool needPoll = !inboundHostConnected && (m_agentBarEnabled || m_hasActiveSession);
        if (needPoll && !m_foregroundPollTimer->isActive()) {
            m_foregroundPollTimer->start();
        } else if (!needPoll && m_foregroundPollTimer->isActive()) {
            m_foregroundPollTimer->stop();
        }
    }

    auto stopLocalAgentAndBridge = [this]() {
        if (m_localAgent != nullptr) {
            if (m_localAgent->liveOn()) {
                m_localAgent->setLive(false);
            }
            m_localAgent->stopTask(true);
            m_localAgent->setBarVisible(false);
            if (m_localAgentConnected) {
                m_localAgent->onRemoteDisconnected();
                m_localAgentConnected = false;
            }
            m_localAgent->refreshLocalPlaybookCountFromDisk();
        }
        if (m_localAgentBridge != nullptr) {
            m_localAgentBridge->stop();
        }
    };

    if (switchedToRemote) {
        // 一旦连接远端或切回远控窗口，立刻停止本机 AI 任务与本机麦克风，防止本机串台误操作。
        if (m_localAgent != nullptr) {
            if (m_localAgent->liveOn()) {
                m_localAgent->setLive(false);
            }
            m_localAgent->stopTask(true);
            m_localAgent->setBarVisible(false);
        }
        if (m_localAgentBridge != nullptr) {
            m_localAgentBridge->stopMicrophone();
        }
    } else if (switchedToLocal) {
        // 最小化远控窗口切回本机时，远端运行中的任务可继续在远端后台跑完，仅释放远端语音麦克风。
        if (m_agent != nullptr) {
            if (m_agent->liveOn()) {
                m_agent->setLive(false);
            }
            m_agent->setBarVisible(false);
        }
    }

    if (inboundHostConnected) {
        // Tier 1 最高优先级：本机正在被远程控制时，强制隐藏悬浮条并停止本机/远控悬浮条交互与麦克风。
        stopLocalAgentAndBridge();
        if (m_agent != nullptr) {
            if (m_agent->liveOn()) {
                m_agent->setLive(false);
            }
            m_agent->setBarVisible(false);
        }
    } else if (nextRemote) {
        if (m_agent != nullptr) {
            m_agent->setBarVisible(m_agentBarEnabled && m_agent->hostAvailable());
        }
    } else {
        // 本机正被远控端接管时，自动隐藏本机 AI 悬浮条并释放本机 Python 桥接与麦克风：
        //   1) 防止远控点击画面误触本机 AI 悬浮条或开启本机麦克风；
        //   2) 避免同时常驻本机 + 远控两份 Python 进程争抢资源及并发写同一 runs/desktop 日志。
        const bool localAgentAllowed = m_agentBarEnabled && !inboundHostConnected;
        if (localAgentAllowed) {
            if (m_localAgent != nullptr && !m_localAgentConnected) {
                m_localAgentConnected = true;
                m_localAgent->onRemoteConnected();
            }
            if (m_localAgentBridge != nullptr) {
                m_localAgentBridge->ensureConnected();
            }
            if (m_localAgent != nullptr) {
                m_localAgent->setBarVisible(true);
            }
        } else {
            stopLocalAgentAndBridge();
        }
    }

    syncMainWindowCaptureExclusion();
    emit activeAgentChanged();
}

void SessionLauncher::clearActiveSessionState(bool emitClosed)
{
    if (m_agent) {
        m_agent->onRemoteDisconnected();
    }
    m_captureExcluded = false;
    syncMainWindowCaptureExclusion();
    m_activeSessionProcess = nullptr;
    m_activeSessionUserClosed.reset();
    m_activeSessionEmbedded = false;
    m_activeSessionChildShown = false;
    const bool changed = m_hasActiveSession || m_remoteSessionConnected || m_remoteFrameReady || m_remoteMouseLocked
        || !m_remoteSessionTarget.isEmpty() || !m_remoteSessionLabel.isEmpty()
        || !m_remoteSessionPlatform.isEmpty()
        || !m_remoteSessionStatus.isEmpty() || !m_remoteSessionStats.isEmpty();
    const bool telemetryChanged = (m_remoteVideoWidth != 0 || m_remoteVideoHeight != 0
                                   || m_remoteLatencyMs >= 0.0 || m_remoteRttMs >= 0.0
                                   || m_remoteTargetBitrateKbps != 0 || m_remoteRxBitrateKbps != 0);
    const bool displaysChanged = (!m_remoteDisplays.isEmpty() || m_remoteActiveDisplayIndex != -1
                                  || m_remoteDisplayCount != 0 || m_remotePhysicalWidth != 0
                                  || m_remotePhysicalHeight != 0);
    const bool displayModesChanged = (!m_remoteDisplayModes.isEmpty() || m_remoteDisplayModeModified
                                      || m_remoteOriginalPhysicalWidth != 0 || m_remoteOriginalPhysicalHeight != 0);
    const bool formatChanged = (m_remoteActiveCodec != 0 || m_remoteActiveChroma444
                                || m_remoteCommonFormatMask != 0 || !m_remoteAvailableFormats.isEmpty());
    const bool connectionChanged = (m_remoteConnectionMode != 0 || m_remoteConnectionSwitching
                                    || m_remoteConnectionSwitchTarget != 0 || m_remoteSwitchedFromP2p
                                    || m_activeSessionForceRelay || m_hasActiveSession);
    ++m_sessionGeneration;
    m_remoteConnectionMode = 0;
    m_remoteConnectionSwitching = false;
    m_remoteConnectionSwitchTarget = 0;
    m_remoteSwitchedFromP2p = false;
    m_activeSessionForceRelay = false;
    m_activeSessionCode.clear();
    m_activeSessionFingerprint.clear();
    m_hasActiveSession = false;
    m_remoteSessionConnected = false;
    m_remoteFrameReady = false;
    m_remoteMouseLocked = false;
    m_remoteAudioActive = true;
    m_remoteAudioMuted = false;
    m_remoteSystemKeysGrabbed = m_grabSystemKeysByDefault;
    m_remotePrivacySupported = false;
    m_remotePrivacyEnabled = false;
    const bool hadTransfer = (m_remoteTransferActive || m_remoteTransferProgressPermille != 0
                              || !m_remoteTransferStatusText.isEmpty());
    const bool hadInputBlock = (m_remoteInputBlocked || m_remoteInputBlockReason != 0
                                || m_remoteInputBlockRemainingMs != 0 || !m_remoteInputBlockText.isEmpty());
    m_remoteInputBlocked = false;
    m_remoteInputBlockReason = 0;
    m_remoteInputBlockRemainingMs = 0;
    m_remoteInputBlockText.clear();
    clearRemoteSessionNotice();
    if (m_remoteNetworkNoticeTimer != nullptr) {
        m_remoteNetworkNoticeTimer->stop();
    }
    const bool hadNetNotice = !m_remoteNetworkNotice.isEmpty();
    m_remoteNetworkNotice.clear();
    m_remoteTransferActive = false;
    m_remoteTransferProgressPermille = 0;
    m_remoteTransferFilesDone = 0;
    m_remoteTransferFilesTotal = 0;
    m_lastRemoteTransferSeq = 0;
    m_remoteTransferStatusText.clear();
    if (m_remoteTransferToastTimer != nullptr) {
        m_remoteTransferToastTimer->stop();
    }
    m_remoteContextFocused = false;
    m_remoteSessionTarget.clear();
    m_remoteSessionDeviceId.clear();
    m_remoteSessionDirectIp = false;
    m_remoteSessionLabel.clear();
    m_remoteSessionPlatform.clear();
    m_remoteSessionStatus.clear();
    m_remoteSessionStats.clear();
    m_remoteVideoWidth = 0;
    m_remoteVideoHeight = 0;
    m_remotePhysicalWidth = 0;
    m_remotePhysicalHeight = 0;
    m_remoteTargetBitrateKbps = 0;
    m_remoteRxBitrateKbps = 0;
    m_remoteDisplayModes.clear();
    m_remoteDisplayModeModified = false;
    m_matchDeviceAppliedForSession = false;
    m_remoteOriginalPhysicalWidth = 0;
    m_remoteOriginalPhysicalHeight = 0;
    if (m_remoteUnlockTimeoutTimer != nullptr) {
        m_remoteUnlockTimeoutTimer->stop();
    }
    m_remoteLocked = false;
    m_remoteCanUnlock = false;
    m_remoteUnlockBusy = false;
    m_remoteUnlockError = false;
    m_autoUnlockAttemptedForLockCycle = false;
    m_remoteUnlockStatusText.clear();
    m_remoteResolutionMode = m_defaultResolutionMode;
    m_remoteBitrateMode = m_defaultBitrateMode;
    m_remoteBitrateKbps = m_defaultBitrateKbps;
    m_remoteLatencyMs = -1.0;
    m_remoteRttMs = -1.0;
    m_remoteDisplays.clear();
    m_remoteActiveDisplayIndex = -1;
    m_remoteDisplayCount = 0;
    m_remoteActiveCodec = 0;
    m_remoteActiveChroma444 = false;
    m_hasPendingFormatSwitch = false;
    m_pendingFormatSwitchCodec = 0;
    m_pendingFormatSwitchChroma444 = false;
    m_pendingFormatSwitchDeadlineMs = 0;
    m_remoteCommonFormatMask = 0;
    m_remoteAvailableFormats.clear();
    if (telemetryChanged) {
        emit remoteTelemetryChanged();
    }
    if (displaysChanged) {
        emit remoteDisplaysChanged();
    }
    if (displayModesChanged) {
        emit remoteDisplayModesChanged();
    }
    emit remoteUnlockChanged();
    emit remoteStreamConfigChanged();
    if (formatChanged) {
        emit remoteFormatChanged();
    }
    if (connectionChanged) {
        emit remoteConnectionChanged();
    }
    if (hadTransfer) {
        emit remoteTransferChanged();
    }
    if (hadInputBlock) {
        emit remoteInputBlockChanged();
    }
    if (hadNetNotice) {
        emit remoteNetworkNoticeChanged();
    }
    if (changed) {
        emit remoteSessionChanged();
    }
    if (emitClosed) {
        emit remoteSessionClosed();
    }
    syncUnifiedAgentState();
}

void SessionLauncher::sendEmbeddedCommand(const QByteArray &line)
{
    if (m_activeSessionProcess == nullptr || !m_activeSessionEmbedded
        || m_activeSessionProcess->state() != QProcess::Running) {
        return;
    }
    m_activeSessionProcess->write(line);
}

void SessionLauncher::sendEmbeddedRect()
{
    if (!m_hasRemoteViewportRect) {
        return;
    }
    const QByteArray cmd = QStringLiteral("RECT %1 %2 %3 %4\n")
                               .arg(m_remoteViewportRect.x())
                               .arg(m_remoteViewportRect.y())
                               .arg(m_remoteViewportRect.width())
                               .arg(m_remoteViewportRect.height())
                               .toLatin1();
    sendEmbeddedCommand(cmd);
}

void SessionLauncher::syncEmbeddedVisibility()
{
    if (m_activeSessionProcess == nullptr || !m_activeSessionEmbedded
        || m_activeSessionProcess->state() != QProcess::Running) {
        return;
    }
    const bool shouldShow = m_remoteViewportVisible && m_remoteFrameReady;
    if (shouldShow == m_activeSessionChildShown) {
        return;
    }
    if (shouldShow) {
        sendEmbeddedRect();
        sendEmbeddedCommand("SHOW\n");
        m_activeSessionChildShown = true;
    } else {
        sendEmbeddedCommand("HIDE\n");
        m_activeSessionChildShown = false;
    }
}

QString SessionLauncher::coreVersion() const
{
    return QString::fromUtf8(pf_version_string());
}

QString SessionLauncher::qtVersion() const
{
    return QString::fromLatin1(qVersion());
}

bool SessionLauncher::updateCheckBusy() const
{
    return m_packages && m_packages->appUpdateCheckBusy();
}

QString SessionLauncher::updateCheckStatus() const
{
    return m_packages ? m_packages->appUpdateStatus() : QString();
}

bool SessionLauncher::updateAvailable() const
{
    return m_packages && m_packages->appUpdateAvailable();
}

bool SessionLauncher::updateDownloading() const
{
    return m_packages && m_packages->appUpdateDownloading();
}

bool SessionLauncher::updateError() const
{
    return m_packages && m_packages->appUpdateError();
}

double SessionLauncher::updateProgress() const
{
    return m_packages ? m_packages->appUpdateProgress() : 0.0;
}

QString SessionLauncher::updateAvailableVersion() const
{
    return m_packages ? m_packages->appUpdateVersion() : QString();
}

void SessionLauncher::checkForUpdates()
{
    if (m_packages) {
        m_packages->checkForAppUpdates(coreVersion());
    }
}

void SessionLauncher::startUpdate()
{
    if (m_packages) {
        m_packages->startAppUpdate();
    }
}

void SessionLauncher::cancelUpdate()
{
    if (m_packages) {
        m_packages->cancelAppUpdate();
    }
}

void SessionLauncher::openExternalUrl(const QString &url) const
{
    const QUrl parsed(url.trimmed());
    if (parsed.isValid() && (parsed.scheme() == QStringLiteral("https") || parsed.scheme() == QStringLiteral("http"))) {
        QDesktopServices::openUrl(parsed);
    }
}

QString SessionLauncher::localDeviceName() const
{
    return QSysInfo::machineHostName();
}

bool SessionLauncher::serviceSupported() const
{
#if defined(PF_HAS_WIN_SERVICE)
    return true;
#else
    return false;
#endif
}

void SessionLauncher::reloadIdentity()
{
    pf_host_identity id{};
    if (pf_get_host_identity(nullptr, &id) == PF_OK) {
        m_localDeviceId = QString::fromUtf8(id.device_id);
        m_localAccessCode = QString::fromUtf8(id.access_code);
        m_localCertFingerprint = QString::fromUtf8(id.cert_fingerprint);
        const QString upperCode = m_localAccessCode.toUpper();
        if (!upperCode.isEmpty() && upperCode != m_localAccessCode) {
            const QByteArray upperUtf8 = upperCode.toUtf8();
            if (pf_set_host_identity(nullptr, nullptr, upperUtf8.constData()) == PF_OK) {
                m_localAccessCode = upperCode;
            }
        }
        emit identityChanged();
    }
}

void SessionLauncher::refreshLocalAddresses()
{
    struct Candidate {
        int priority = 0;
        QString address;
    };
    QList<Candidate> candidates;

#if defined(_WIN32)
    // 直接使用 Win32 GetAdaptersAddresses 枚举本机 IPv4 地址，免去为单个函数链接 Qt6Network.dll (1.68 MiB)。
    ULONG bufSize = 16384;
    std::vector<uint8_t> buffer(bufSize);
    ULONG ret = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3; ++attempt) {
        ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                   nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()), &bufSize);
        if (ret != ERROR_BUFFER_OVERFLOW) {
            break;
        }
        buffer.resize(bufSize);
    }
    if (ret == NO_ERROR) {
        for (const IP_ADAPTER_ADDRESSES *adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES *>(buffer.data());
             adapter != nullptr; adapter = adapter->Next) {
            if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
                continue;
            }
            const QString friendly =
                adapter->FriendlyName != nullptr ? QString::fromWCharArray(adapter->FriendlyName) : QString();
            const QString desc =
                adapter->Description != nullptr ? QString::fromWCharArray(adapter->Description) : QString();
            const QString nameLower = (friendly + QLatin1Char(' ') + desc).toLower();
            const bool isEthernet = (adapter->IfType == IF_TYPE_ETHERNET_CSMACD);
            const bool isWifi = (adapter->IfType == IF_TYPE_IEEE80211);
            const bool isVirtual = (adapter->IfType == IF_TYPE_TUNNEL || adapter->IfType == IF_TYPE_PROP_VIRTUAL);

            for (const IP_ADAPTER_UNICAST_ADDRESS *ua = adapter->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
                if (ua->Address.lpSockaddr == nullptr || ua->Address.lpSockaddr->sa_family != AF_INET) {
                    continue;
                }
                const auto *sin = reinterpret_cast<const sockaddr_in *>(ua->Address.lpSockaddr);
                const quint32 ip = ntohl(sin->sin_addr.s_addr);
                // 跳过 127.0.0.0/8 回环与 169.254.0.0/16 链路本地地址。
                if ((ip & 0xFF000000u) == 0x7F000000u || (ip & 0xFFFF0000u) == 0xA9FE0000u || ip == 0) {
                    continue;
                }
                char ipBuf[INET_ADDRSTRLEN] = {};
                if (inet_ntop(AF_INET, &sin->sin_addr, ipBuf, sizeof(ipBuf)) == nullptr) {
                    continue;
                }
                const QString text = QString::fromLatin1(ipBuf);
                const bool duplicate = std::any_of(candidates.cbegin(), candidates.cend(),
                                                   [&](const Candidate &c) { return c.address == text; });
                if (!duplicate) {
                    candidates.push_back(
                        {interfacePriorityByFields(nameLower, isEthernet, isWifi, isVirtual, ip), text});
                }
            }
        }
    }
#else
    const QList<QNetworkInterface> interfaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface &iface : interfaces) {
        const auto flags = iface.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning)
            || flags.testFlag(QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry &entry : iface.addressEntries()) {
            const QHostAddress ip = entry.ip();
            if (ip.protocol() != QAbstractSocket::IPv4Protocol || ip.isLoopback() || ip.isLinkLocal()) {
                continue;
            }
            const QString text = ip.toString();
            const bool duplicate = std::any_of(candidates.cbegin(), candidates.cend(),
                                               [&](const Candidate &c) { return c.address == text; });
            if (!duplicate) {
                candidates.push_back({interfacePriority(iface, ip), text});
            }
        }
    }
#endif

    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate &a, const Candidate &b) { return a.priority < b.priority; });

    QStringList addresses;
    addresses.reserve(candidates.size());
    for (const Candidate &c : candidates) {
        addresses.push_back(c.address);
    }

    if (addresses != m_localAddresses) {
        m_localAddresses = addresses;
        emit localAddressesChanged();
    }
}

void SessionLauncher::setHostEnabled(bool enabled)
{
    if (m_hostEnabled == enabled) {
        return;
    }
    m_hostEnabled = enabled;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("host/enabled"), enabled);
    }
    emit hostConfigChanged();

#if defined(PF_HAS_WIN_SERVICE)
    if (m_serviceManaged) {
        pushConfigToService(m_hostEnabled, m_allowRemoteInput, m_shareAudio, m_shareClipboard);
        return;
    }
#endif

    if (m_hostEnabled) {
        startLocalHost();
    } else {
        stopLocalHost();
        setHostState(QStringLiteral("stopped"));
    }
}

void SessionLauncher::setAllowRemoteInput(bool allow)
{
    if (m_allowRemoteInput == allow) {
        return;
    }
    m_allowRemoteInput = allow;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("host/allowRemoteInput"), allow);
    }
    emit hostConfigChanged();

#if defined(PF_HAS_WIN_SERVICE)
    if (m_serviceManaged) {
        pushConfigToService(m_hostEnabled, m_allowRemoteInput, m_shareAudio, m_shareClipboard);
        return;
    }
#endif

    if (m_hostEnabled) {
        restartLocalHost();
    }
}

void SessionLauncher::setShareAudio(bool share)
{
    if (m_shareAudio == share) {
        return;
    }
    m_shareAudio = share;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("host/shareAudio"), share);
    }
    emit hostConfigChanged();

#if defined(PF_HAS_WIN_SERVICE)
    if (m_serviceManaged) {
        pushConfigToService(m_hostEnabled, m_allowRemoteInput, m_shareAudio, m_shareClipboard);
        return;
    }
#endif

    if (m_hostEnabled) {
        restartLocalHost();
    }
}

void SessionLauncher::setShareClipboard(bool share)
{
    if (m_shareClipboard == share) {
        return;
    }
    m_shareClipboard = share;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("host/shareClipboard"), share);
    }
    emit hostConfigChanged();

#if defined(PF_HAS_WIN_SERVICE)
    if (m_serviceManaged) {
        pushConfigToService(m_hostEnabled, m_allowRemoteInput, m_shareAudio, m_shareClipboard);
        return;
    }
#endif

    if (m_hostEnabled) {
        restartLocalHost();
    }
}

void SessionLauncher::setLocalInputPreempt(bool preempt)
{
    if (m_localInputPreempt == preempt) {
        return;
    }
    m_localInputPreempt = preempt;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("host/localInputPreempt"), preempt);
        settings.setValue(QStringLiteral("host/localHoldDefaultZeroV1"), true);
    }
    emit hostConfigChanged();

#if defined(PF_HAS_WIN_SERVICE)
    if (m_serviceManaged) {
        pushConfigToService(m_hostEnabled, m_allowRemoteInput, m_shareAudio, m_shareClipboard);
        return;
    }
#endif

    if (m_hostEnabled) {
        restartLocalHost();
    }
}

void SessionLauncher::setGrabSystemKeysByDefault(bool grab)
{
    if (m_grabSystemKeysByDefault == grab) {
        return;
    }
    m_grabSystemKeysByDefault = grab;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("remote/grabSystemKeys"), grab);
    }
    emit sessionOptionsChanged();
    if (m_hasActiveSession) {
        setRemoteSystemKeysGrabbed(grab);
    }
}

void SessionLauncher::setDefaultResolutionMode(const QString &mode)
{
    const QString norm = QString::fromStdString(pf::client::normalize_resolution_mode(mode.toStdString()));
    if (m_defaultResolutionMode == norm && (!m_hasActiveSession || m_remoteResolutionMode == norm)) {
        return;
    }
    m_defaultResolutionMode = norm;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("remote/resolutionMode"), norm);
    }
    emit sessionOptionsChanged();
    if (m_hasActiveSession) {
        setRemoteResolutionMode(norm);
    } else if (m_remoteResolutionMode != norm) {
        m_remoteResolutionMode = norm;
        emit remoteStreamConfigChanged();
    }
}

void SessionLauncher::setDefaultBitrateMode(const QString &mode)
{
    const QString norm = QString::fromStdString(pf::client::normalize_bitrate_mode(mode.toStdString()));
    if (m_defaultBitrateMode == norm && (!m_hasActiveSession || m_remoteBitrateMode == norm)) {
        return;
    }
    m_defaultBitrateMode = norm;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("remote/bitrateMode"), norm);
    }
    emit sessionOptionsChanged();
    if (m_hasActiveSession) {
        applySessionBitrateOnly(m_remoteBitrateKbps, norm == QStringLiteral("fixed"));
    } else if (m_remoteBitrateMode != norm) {
        m_remoteBitrateMode = norm;
        emit remoteStreamConfigChanged();
    }
}

void SessionLauncher::setDefaultBitrateKbps(int kbps)
{
    const int clamped = static_cast<int>(
        pf::client::clamp_stream_bitrate_kbps(kbps > 0 ? static_cast<uint32_t>(kbps) : 0u));
    if (m_defaultBitrateKbps == clamped && (!m_hasActiveSession || m_remoteBitrateKbps == clamped)) {
        return;
    }
    m_defaultBitrateKbps = clamped;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        settings.setValue(QStringLiteral("remote/bitrateKbps"), clamped);
    }
    emit sessionOptionsChanged();
    if (m_hasActiveSession) {
        applySessionBitrateOnly(clamped, m_remoteBitrateMode == QStringLiteral("fixed"));
    } else if (m_remoteBitrateKbps != clamped) {
        m_remoteBitrateKbps = clamped;
        emit remoteStreamConfigChanged();
    }
}

void SessionLauncher::setPreferChroma444(bool prefer)
{
    if (m_preferChroma444 == prefer) {
        return;
    }
    m_preferChroma444 = prefer;
    emit sessionOptionsChanged();
}

void SessionLauncher::setForceRelay(bool force)
{
    if (m_forceRelay == force) {
        return;
    }
    m_forceRelay = force;
    emit sessionOptionsChanged();
}

void SessionLauncher::setThemeMode(const QString &mode)
{
    const QString normalized = normalizeThemeMode(mode);
    if (m_themeMode == normalized) {
        return;
    }
    m_themeMode = normalized;
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    settings.setValue(QStringLiteral("ui/themeMode"), m_themeMode);
    settings.sync();
    applyThemeMode(m_themeMode);
    emit themeModeChanged();
}

QString SessionLauncher::saveServerConfig(const QString &address, const QString &key)
{
    Q_UNUSED(key);
    const QString trimmed = address.trimmed();
    if (trimmed.isEmpty()) {
        ++m_serverProbeSeq;
        m_serverProbeBusy = false;
        m_serverProbeError.clear();
        m_probedServerAddress.clear();
        m_probedServerRegMode.clear();
        m_probedEmailVerify = false;
        if (m_account.isLoggedIn()) {
            logoutServerAccount();
        }
        m_account.httpsAddress.clear();
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        ServerSettings::clearAccount(settings);
        settings.remove(QStringLiteral("wan/serverAddress"));
        settings.sync();
        emit serverConfigChanged();
        emit serverProbeChanged();
        return {};
    }

    const auto parsed = pf::client::parse_server_bundle_input(trimmed.toStdString());
    if (!parsed.ok) {
        m_serverProbeBusy = false;
        m_serverProbeError = QString::fromStdString(parsed.error_message);
        emit serverProbeChanged();
        return m_serverProbeError;
    }

    const uint64_t seq = ++m_serverProbeSeq;
    m_serverProbeBusy = true;
    m_serverProbeError.clear();
    emit serverProbeChanged();

    const auto alive = m_alive;
    const auto postMutex = m_postMutex;
    const std::string srvStd = trimmed.toStdString();

    std::thread([this, alive, postMutex, seq, srvStd]() {
        auto info = pf::net::server_account_probe_public_info(srvStd);
        const std::lock_guard<std::mutex> postLock(*postMutex);
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        QMetaObject::invokeMethod(
            this,
            [this, seq, info = std::move(info)]() {
                if (seq != m_serverProbeSeq) {
                    return;
                }
                m_serverProbeBusy = false;
                if (info.ok) {
                    const QString newAddr = QString::fromStdString(info.https_address);
                    m_probedServerAddress = newAddr;
                    m_probedServerRegMode = QString::fromStdString(info.registration_mode);
                    m_probedEmailVerify = info.email_verification_enabled;
                    m_serverProbeError.clear();

                    if (m_account.isLoggedIn() && m_account.httpsAddress != newAddr) {
                        logoutServerAccount();
                    }
                    m_account.httpsAddress = newAddr;
                    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                    if (m_account.isLoggedIn()) {
                        ServerSettings::saveAccount(settings, m_account);
                    } else {
                        settings.setValue(QStringLiteral("wan/serverAddress"), newAddr);
                        settings.sync();
                    }
                    emit serverConfigChanged();
                } else {
                    m_serverProbeError = !info.error_message.empty()
                        ? QString::fromStdString(info.error_message)
                        : tr("无法连接该中转服务器，请检查地址与网络");
                }
                emit serverProbeChanged();
            },
            Qt::QueuedConnection);
    }).detach();
    return {};
}

QVariantMap SessionLauncher::parseServerBundle(const QString &rawInput) const
{
    const auto b = pf::client::parse_server_bundle_input(rawInput.toStdString());
    return {
        {QStringLiteral("ok"), b.ok},
        {QStringLiteral("useTls"), b.use_tls},
        {QStringLiteral("host"), QString::fromStdString(b.host)},
        {QStringLiteral("port"), static_cast<int>(b.port)},
        {QStringLiteral("normalizedAddress"), QString::fromStdString(b.normalized_address)},
        {QStringLiteral("inviteCode"), QString::fromStdString(b.invite_code)},
        {QStringLiteral("errorMessage"), QString::fromStdString(b.error_message)},
    };
}

void SessionLauncher::loginServerAccount(const QString &serverInput, const QString &username, const QString &password)
{
    authenticateServerAsync(serverInput, username, password, QString(), QString(), false);
}

void SessionLauncher::clearServerAuthError()
{
    if (!m_serverAuthError.isEmpty()) {
        m_serverAuthError.clear();
        emit serverConfigChanged();
    }
    if (!m_serverProbeError.isEmpty()) {
        m_serverProbeError.clear();
        emit serverProbeChanged();
    }
    if (!m_emailCodeNotice.isEmpty()) {
        m_emailCodeNotice.clear();
        emit emailCodeStateChanged();
    }
}

QString SessionLauncher::serverWebPortalUrl(const QString &serverInput) const
{
    const QString effective = serverInput.trimmed().isEmpty() ? serverAddress().trimmed() : serverInput.trimmed();
    if (effective.isEmpty()) {
        return QString();
    }
    return QString::fromStdString(pf::client::build_server_web_portal_url(effective.toStdString()));
}

void SessionLauncher::openServerWebPortal(const QString &serverInput) const
{
    const QString url = serverWebPortalUrl(serverInput);
    if (!url.isEmpty()) {
        openExternalUrl(url);
    }
}

void SessionLauncher::probeServerPublicInfo(const QString &serverInput)
{
    const QString trimmed = serverInput.trimmed();
    const auto parsed = pf::client::parse_server_bundle_input(trimmed.toStdString());
    if (!parsed.ok) {
        m_serverProbeBusy = false;
        m_probedServerRegMode.clear();
        m_probedServerAddress.clear();
        m_probedEmailVerify = false;
        m_serverProbeError = QString::fromStdString(parsed.error_message);
        emit serverProbeChanged();
        return;
    }
    const uint64_t seq = ++m_serverProbeSeq;
    m_serverProbeBusy = true;
    m_serverProbeError.clear();
    emit serverProbeChanged();

    const auto alive = m_alive;
    const auto postMutex = m_postMutex;
    const std::string srvStd = trimmed.toStdString();

    std::thread([this, alive, postMutex, seq, srvStd]() {
        auto info = pf::net::server_account_probe_public_info(srvStd);
        const std::lock_guard<std::mutex> postLock(*postMutex);
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        QMetaObject::invokeMethod(
            this,
            [this, seq, info = std::move(info)]() {
                if (seq != m_serverProbeSeq) {
                    return;
                }
                m_serverProbeBusy = false;
                if (info.ok) {
                    m_probedServerAddress = QString::fromStdString(info.https_address);
                    m_probedServerRegMode = QString::fromStdString(info.registration_mode);
                    m_probedEmailVerify = info.email_verification_enabled;
                    m_serverProbeError.clear();
                } else {
                    m_probedServerAddress.clear();
                    m_probedServerRegMode.clear();
                    m_probedEmailVerify = false;
                    m_serverProbeError = QString::fromStdString(info.error_message);
                }
                emit serverProbeChanged();
            },
            Qt::QueuedConnection);
    }).detach();
}

void SessionLauncher::sendServerEmailCode(const QString &serverInput, const QString &email, const QString &inviteCode)
{
    if (m_emailCodeSending || m_emailCodeCooldown > 0) {
        return;
    }
    const QString trimmedSrv = serverInput.trimmed();
    const auto parsed = pf::client::parse_server_bundle_input(trimmedSrv.toStdString());
    if (!parsed.ok) {
        m_serverAuthError = QString::fromStdString(parsed.error_message);
        emit serverConfigChanged();
        return;
    }
    std::string canonEmail;
    if (!pf::client::is_valid_account_email_input(email.toStdString(), canonEmail)) {
        m_serverAuthError = tr("请输入有效的邮箱地址");
        emit serverConfigChanged();
        return;
    }

    m_emailCodeSending = true;
    m_emailCodeNotice.clear();
    m_serverAuthError.clear();
    emit emailCodeStateChanged();
    emit serverConfigChanged();

    const auto alive = m_alive;
    const auto postMutex = m_postMutex;
    const std::string srvStd = trimmedSrv.toStdString();
    const std::string invStd = inviteCode.trimmed().toStdString();

    std::thread([this, alive, postMutex, srvStd, canonEmail, invStd]() {
        auto res = pf::net::server_account_send_email_code(srvStd, canonEmail, invStd);
        const std::lock_guard<std::mutex> postLock(*postMutex);
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        QMetaObject::invokeMethod(
            this,
            [this, res = std::move(res)]() {
                m_emailCodeSending = false;
                auto startCooldown = [this](int sec) {
                    m_emailCodeCooldown = std::max(1, sec);
                    if (m_emailCodeCooldownTimer == nullptr) {
                        m_emailCodeCooldownTimer = new QTimer(this);
                        m_emailCodeCooldownTimer->setInterval(1000);
                        connect(m_emailCodeCooldownTimer, &QTimer::timeout, this, [this]() {
                            if (m_emailCodeCooldown > 0) {
                                --m_emailCodeCooldown;
                                if (m_emailCodeCooldown <= 0) {
                                    m_emailCodeCooldownTimer->stop();
                                }
                                emit emailCodeStateChanged();
                            }
                        });
                    }
                    m_emailCodeCooldownTimer->start();
                };

                if (res.ok) {
                    m_emailCodeNotice = tr("验证码已发送至邮箱，5 分钟内有效");
                    startCooldown(static_cast<int>(res.cooldown_sec > 0 ? res.cooldown_sec : 60u));
                } else {
                    m_serverAuthError = QString::fromStdString(res.error_message);
                    if (res.error_code == "rate_limited" && res.cooldown_sec > 0) {
                        startCooldown(static_cast<int>(res.cooldown_sec));
                    }
                    emit serverConfigChanged();
                }
                emit emailCodeStateChanged();
            },
            Qt::QueuedConnection);
    }).detach();
}

void SessionLauncher::registerServerAccount(const QString &serverInput, const QString &username,
                                            const QString &password, const QString &inviteCode,
                                            const QString &emailCode)
{
    authenticateServerAsync(serverInput, username, password, inviteCode, emailCode, true);
}

void SessionLauncher::authenticateServerAsync(const QString &serverInput, const QString &username,
                                              const QString &password, const QString &inviteCode,
                                              const QString &emailCode, bool isRegister)
{
    if (m_serverAuthBusy) {
        return;
    }
    const QString trimmedSrv = serverInput.trimmed();
    const auto parsed = pf::client::parse_server_bundle_input(trimmedSrv.toStdString());
    if (!parsed.ok) {
        m_serverAuthError = QString::fromStdString(parsed.error_message);
        emit serverConfigChanged();
        return;
    }
    std::string canonUser;
    if (isRegister) {
        if (!pf::client::is_valid_account_email_input(username.toStdString(), canonUser)) {
            m_serverAuthError = tr("请输入有效的邮箱地址");
            emit serverConfigChanged();
            return;
        }
    } else if (!pf::client::is_valid_account_username_input(username.toStdString(), canonUser)) {
        m_serverAuthError = tr("请输入有效的邮箱或账号");
        emit serverConfigChanged();
        return;
    }
    if (!pf::client::is_valid_account_password_input(password.toUtf8().toStdString())) {
        m_serverAuthError = tr("密码长度需为 8~128 位字符");
        emit serverConfigChanged();
        return;
    }

    m_serverAuthBusy = true;
    m_serverAuthError.clear();
    emit serverConfigChanged();

    const auto alive = m_alive;
    const auto postMutex = m_postMutex;
    const std::string srvStd = trimmedSrv.toStdString();
    const std::string userStd = username.trimmed().toStdString();
    std::string passStd = password.toUtf8().toStdString();
    const std::string invStd = inviteCode.trimmed().toStdString();
    const std::string codeStd = emailCode.trimmed().toStdString();

    std::thread([this, alive, postMutex, srvStd, isRegister, userStd, passStd = std::move(passStd), invStd,
                 codeStd]() mutable {
        auto res = pf::net::server_account_authenticate(srvStd, isRegister, userStd, passStd, invStd, codeStd);
        pf::client::secure_wipe(passStd);

        const std::lock_guard<std::mutex> postLock(*postMutex);
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        QMetaObject::invokeMethod(
            this,
            [this, res = std::move(res)]() mutable {
                m_serverAuthBusy = false;
                if (!res.ok) {
                    if (!res.https_address.empty()) {
                        const QString normAddr = QString::fromStdString(res.https_address);
                        if (res.error_code == "email_code_required" || res.error_code == "invalid_email_code") {
                            m_probedServerAddress = normAddr;
                            m_probedEmailVerify = true;
                            emit serverProbeChanged();
                        } else if (res.error_code == "invite_required" || res.error_code == "invalid_invite_code") {
                            m_probedServerAddress = normAddr;
                            m_probedServerRegMode = QStringLiteral("invite_only");
                            emit serverProbeChanged();
                        } else if (res.error_code == "registration_closed") {
                            m_probedServerAddress = normAddr;
                            m_probedServerRegMode = QStringLiteral("closed");
                            emit serverProbeChanged();
                        }
                    }
                    m_serverAuthError = QString::fromStdString(res.error_message);
                    emit serverConfigChanged();
                    return;
                }

                stopAccountWatchLoop();
                m_account = {};
                m_account.serverHost = QString::fromStdString(res.server_host);
                m_account.httpsPort = res.https_port;
                m_account.udpPort = res.udp_port;
                m_account.httpsAddress = QString::fromStdString(res.https_address);
                m_account.udpServerAddress = QString::fromStdString(res.udp_server_address);
                m_account.username = QString::fromStdString(res.username);
                m_account.role = QString::fromStdString(res.role);
                m_account.sessionToken = QString::fromStdString(res.session_token);
                m_account.controllerSignalToken = QString::fromStdString(res.signal_token);
                m_account.accountE2eeKeyHex = QString::fromStdString(res.account_e2ee_key_hex);

                QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                ServerSettings::saveAccount(settings, m_account);

                m_serverAuthError.clear();
                m_emailCodeNotice.clear();
                m_accountDevices.clear();
                emit serverConfigChanged();
                emit emailCodeStateChanged();
                emit recentDevicesChanged();

                startAccountWatchLoop(false);
            },
            Qt::QueuedConnection);
    }).detach();
}

void SessionLauncher::logoutServerAccount()
{
    stopAccountWatchLoop();
    const std::string addrStd = m_account.httpsAddress.toStdString();
    const std::string sessStd = m_account.sessionToken.toStdString();
    const std::string unbindIdStd = m_localDeviceId.toStdString();
    const QString keepAddr = m_account.httpsAddress;

    if (!addrStd.empty() && !sessStd.empty()) {
        std::thread([addrStd, sessStd, unbindIdStd]() {
            pf::net::server_account_logout(addrStd, sessStd, unbindIdStd);
        }).detach();
    }

    m_account = {};
    m_account.httpsAddress = keepAddr;
    m_accountDevices.clear();
    m_serverAuthBusy = false;
    m_serverAuthError.clear();
    m_signalingOnline = false;

    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    ServerSettings::clearAccount(settings);
    if (!keepAddr.isEmpty()) {
        settings.setValue(QStringLiteral("wan/serverAddress"), keepAddr);
        settings.sync();
    }

#if defined(PF_HAS_WIN_SERVICE)
    if (m_serviceManaged) {
        pf::svc::ServiceStatusSnapshot snap{};
        std::string err;
        pf::svc::ipc_set_server(pf::svc::kServicePipeNameW, "", "", snap, 2000, err);
        pollSystemServiceAsync();
    }
#endif
    if (m_hostEnabled && !m_serviceManaged) {
        restartLocalHost();
    }
    emit serverConfigChanged();
    emit recentDevicesChanged();
    emit hostStatusChanged();
}

void SessionLauncher::deleteServerAccount(const QString &currentPassword)
{
    if (!m_account.isLoggedIn() || m_serverAuthBusy) {
        return;
    }
    if (m_account.role == QStringLiteral("admin") || m_account.username == QStringLiteral("admin")) {
        m_serverAuthError = tr("管理员账号不可自助注销");
        emit serverConfigChanged();
        return;
    }
    if (currentPassword.isEmpty()) {
        m_serverAuthError = tr("请输入当前密码");
        emit serverConfigChanged();
        return;
    }

    m_serverAuthBusy = true;
    m_serverAuthError.clear();
    emit serverConfigChanged();

    const auto alive = m_alive;
    const auto postMutex = m_postMutex;
    const std::string addrStd = m_account.httpsAddress.toStdString();
    const std::string sessStd = m_account.sessionToken.toStdString();
    const std::string userStd = m_account.username.toStdString();
    std::string pwStd = currentPassword.toStdString();
    const QString keepAddr = m_account.httpsAddress;

    std::thread([this, alive, postMutex, addrStd, sessStd, userStd, pwStd = std::move(pwStd), keepAddr]() mutable {
        const pf::net::ServerBasicActionResult res =
            pf::net::server_account_delete_self(addrStd, sessStd, userStd, pwStd);
        std::fill(pwStd.begin(), pwStd.end(), '\0');

        std::lock_guard<std::mutex> guard(*postMutex);
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        QMetaObject::invokeMethod(
            this,
            [this, res, keepAddr]() {
                if (!res.ok) {
                    m_serverAuthBusy = false;
                    m_serverAuthError = !res.error_message.empty()
                        ? QString::fromStdString(res.error_message)
                        : tr("注销账号失败，请检查当前密码");
                    emit serverConfigChanged();
                    return;
                }

                stopAccountWatchLoop();
                m_account = {};
                m_account.httpsAddress = keepAddr;
                m_accountDevices.clear();
                m_serverAuthBusy = false;
                m_serverAuthError.clear();
                m_signalingOnline = false;

                QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                ServerSettings::clearAccount(settings);
                if (!keepAddr.isEmpty()) {
                    settings.setValue(QStringLiteral("wan/serverAddress"), keepAddr);
                    settings.sync();
                }

#if defined(PF_HAS_WIN_SERVICE)
                if (m_serviceManaged) {
                    pf::svc::ServiceStatusSnapshot snap{};
                    std::string err;
                    pf::svc::ipc_set_server(pf::svc::kServicePipeNameW, "", "", snap, 2000, err);
                    pollSystemServiceAsync();
                }
#endif
                if (m_hostEnabled && !m_serviceManaged) {
                    restartLocalHost();
                }
                emit serverConfigChanged();
                emit recentDevicesChanged();
                emit hostStatusChanged();
            },
            Qt::QueuedConnection);
    }).detach();
}

void SessionLauncher::refreshAccountDevices()
{
    if (!m_account.isLoggedIn()) {
        return;
    }
    startAccountWatchLoop(false);
}

void SessionLauncher::stopAccountWatchLoop()
{
    if (m_accountWatchToken) {
        m_accountWatchToken->stop.store(true, std::memory_order_release);
        m_accountWatchToken.reset();
    }
}

void SessionLauncher::triggerHostAccountEnrollmentAsync()
{
    if (!m_account.isLoggedIn()) {
        return;
    }
    const auto alive = m_alive;
    const auto postMutex = m_postMutex;
    const std::string serverAddr = m_account.httpsAddress.toStdString();
    const std::string sessionTok = m_account.sessionToken.toStdString();
    const std::string username = m_account.username.toStdString();
    const std::string e2eeHex = m_account.accountE2eeKeyHex.toStdString();
    const std::string hostName = localDeviceName().toStdString();
    const bool useService = m_serviceManaged;

    std::thread([this, alive, postMutex, serverAddr, sessionTok, username, e2eeHex, hostName, useService]() {
        if (e2eeHex.empty()) {
            return;
        }
        const auto nowEpochMs = []() -> uint64_t {
            return static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count());
        };

        auto doSingleEnroll = [&](pf::net::ServerAccountEnrollOutput &outRes, std::string &localDevIdOut) -> bool {
            pf::net::ServerAccountEnrollInput in{};
            in.server_address = serverAddr;
            in.session_token = sessionTok;
            in.account_e2ee_key_hex = e2eeHex;
            in.host_name = hostName;
            in.timestamp_ms = nowEpochMs();

#if defined(PF_HAS_WIN_SERVICE)
            if (useService) {
                pf::svc::ServiceEnrollmentPrep prep{};
                std::string ipcErr;
                if (!pf::svc::ipc_prepare_enrollment(pf::svc::kServicePipeNameW, username, in.timestamp_ms, prep, 3000,
                                                     ipcErr)) {
                    return false;
                }
                in.device_id = prep.device_id;
                in.os_platform = "windows";
                in.cert_fp_hex = prep.cert_fingerprint;
                in.owner_secret = prep.owner_secret;
                in.pubkey_p256_hex = prep.pubkey_p256_hex;
                in.enrollment_sig_hex = prep.enrollment_sig_hex;
                localDevIdOut = prep.device_id;
                outRes = pf::net::server_account_enroll_host(in);
                pf::client::secure_wipe(in.owner_secret);
                return outRes.ok;
            }
#endif
            pf_host_identity hid{};
            char ownerSec[64]{};
            char pubHex[160]{};
            char sigHex[256]{};
            if (pf_get_host_identity(nullptr, &hid) != PF_OK
                || pf_get_host_owner_secret(nullptr, ownerSec, sizeof(ownerSec)) != PF_OK
                || pf_build_host_enrollment_proof(nullptr, username.c_str(), in.timestamp_ms, pubHex, sizeof(pubHex),
                                                  sigHex, sizeof(sigHex))
                    != PF_OK) {
                return false;
            }
            in.device_id = hid.device_id;
            in.os_platform = "windows";
            in.cert_fp_hex = hid.cert_fingerprint;
            in.owner_secret = ownerSec;
            std::memset(ownerSec, 0, sizeof(ownerSec));
            in.pubkey_p256_hex = pubHex;
            in.enrollment_sig_hex = sigHex;
            localDevIdOut = hid.device_id;
            outRes = pf::net::server_account_enroll_host(in);
            pf::client::secure_wipe(in.owner_secret);
            return outRes.ok;
        };

        pf::net::ServerAccountEnrollOutput eres{};
        std::string curId;
        if (!doSingleEnroll(eres, curId)) {
            return;
        }
        if (eres.id_reassigned && !eres.assigned_device_id.empty()) {
#if defined(PF_HAS_WIN_SERVICE)
            if (useService) {
                pf::svc::ServiceStatusSnapshot snap{};
                std::string ipcErr;
                pf::svc::ipc_set_identity(pf::svc::kServicePipeNameW, eres.assigned_device_id, "", snap, 3000, ipcErr);
            } else
#endif
            {
                pf_set_host_identity(nullptr, eres.assigned_device_id.c_str(), nullptr);
            }
            doSingleEnroll(eres, curId);
        }
        if (!eres.ok) {
            return;
        }

#if defined(PF_HAS_WIN_SERVICE)
        if (useService) {
            pf::svc::ServiceStatusSnapshot snap{};
            std::string ipcErr;
            pf::svc::ipc_set_server(pf::svc::kServicePipeNameW, eres.udp_server_address, eres.device_signal_token, snap,
                                    3000, ipcErr);
        }
#endif

        const std::lock_guard<std::mutex> postLock(*postMutex);
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        QMetaObject::invokeMethod(
            this,
            [this, eres = std::move(eres), useService]() {
                if (!m_account.isLoggedIn()) {
                    return;
                }
                const bool tokenChanged =
                    (m_account.hostDeviceSignalToken != QString::fromStdString(eres.device_signal_token))
                    || (m_account.udpServerAddress != QString::fromStdString(eres.udp_server_address));
                m_account.hostDeviceSignalToken = QString::fromStdString(eres.device_signal_token);
                m_account.udpServerAddress = QString::fromStdString(eres.udp_server_address);
                m_account.udpPort = eres.udp_port;
                QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                ServerSettings::saveAccount(settings, m_account);

                if (eres.id_reassigned) {
                    reloadIdentity();
                }
#if defined(PF_HAS_WIN_SERVICE)
                if (useService) {
                    pollSystemServiceAsync();
                    return;
                }
#endif
                if (!m_serviceManaged && m_hostEnabled && (tokenChanged || !m_signalingOnline)) {
                    restartLocalHost();
                }
            },
            Qt::QueuedConnection);
    }).detach();
}

void SessionLauncher::startAccountWatchLoop(bool verifyExistingSession)
{
    stopAccountWatchLoop();
    if (!m_account.isLoggedIn()) {
        return;
    }

    auto watchTok = std::make_shared<AccountWatchToken>();
    m_accountWatchToken = watchTok;

    // 并行触发本机被控端身份托管绑定（PlayfastService 或用户态 host）
    triggerHostAccountEnrollmentAsync();

    const auto alive = m_alive;
    const auto postMutex = m_postMutex;
    const std::string serverAddr = m_account.httpsAddress.toStdString();
    const std::string sessionTok = m_account.sessionToken.toStdString();
    const std::string e2eeHex = m_account.accountE2eeKeyHex.toStdString();

    std::thread([this, alive, postMutex, watchTok, verifyExistingSession, serverAddr, sessionTok, e2eeHex]() {
        if (verifyExistingSession) {
            const auto ver = pf::net::server_account_verify_session(serverAddr, sessionTok, e2eeHex);
            if (watchTok->stop.load(std::memory_order_acquire)) {
                return;
            }
            if (!ver.ok) {
                const std::lock_guard<std::mutex> postLock(*postMutex);
                if (!alive->load(std::memory_order_acquire)) {
                    return;
                }
                QMetaObject::invokeMethod(
                    this,
                    [this, watchTok, ver]() {
                        if (m_accountWatchToken != watchTok) {
                            return;
                        }
                        if (ver.error_code == "unauthorized" || ver.error_code == "account_disabled") {
                            const QString keepAddr = m_account.httpsAddress;
                            m_account = {};
                            m_account.httpsAddress = keepAddr;
                            m_accountDevices.clear();
                            m_serverAuthError = tr("登录已过期，请重新登录");
                            QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                            ServerSettings::clearAccount(settings);
                            if (!keepAddr.isEmpty()) {
                                settings.setValue(QStringLiteral("wan/serverAddress"), keepAddr);
                                settings.sync();
                            }
                            emit serverConfigChanged();
                            emit recentDevicesChanged();
                        }
                    },
                    Qt::QueuedConnection);
                if (ver.error_code == "unauthorized" || ver.error_code == "account_disabled") {
                    return;
                }
            } else {
                const std::lock_guard<std::mutex> postLock(*postMutex);
                if (alive->load(std::memory_order_acquire)) {
                    QMetaObject::invokeMethod(
                        this,
                        [this, watchTok, ver]() {
                            if (m_accountWatchToken != watchTok || !m_account.isLoggedIn()) {
                                return;
                            }
                            m_account.controllerSignalToken = QString::fromStdString(ver.signal_token);
                            m_account.udpPort = ver.udp_port;
                            m_account.udpServerAddress = QString::fromStdString(ver.udp_server_address);
                            m_account.role = QString::fromStdString(ver.role);
                            QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                            ServerSettings::saveAccount(settings, m_account);
                            emit serverConfigChanged();
                        },
                        Qt::QueuedConnection);
                }
            }
        }

        uint64_t rev = 0;
        while (!watchTok->stop.load(std::memory_order_acquire) && alive->load(std::memory_order_acquire)) {
            auto poll =
                pf::net::server_account_poll_devices(serverAddr, sessionTok, e2eeHex, rev, rev == 0 ? 0u : 4000u);
            if (watchTok->stop.load(std::memory_order_acquire) || !alive->load(std::memory_order_acquire)) {
                break;
            }
            if (poll.ok) {
                if (rev == 0 || poll.revision != rev) {
                    rev = poll.revision;
                    const std::lock_guard<std::mutex> postLock(*postMutex);
                    if (!alive->load(std::memory_order_acquire)) {
                        break;
                    }
                    QMetaObject::invokeMethod(
                        this,
                        [this, watchTok, devs = std::move(poll.devices)]() mutable {
                            if (m_accountWatchToken != watchTok) {
                                return;
                            }
                            m_accountDevices = std::move(devs);
                            emit recentDevicesChanged();
                        },
                        Qt::QueuedConnection);
                }
                continue;
            }

            if (poll.unauthorized) {
                const std::lock_guard<std::mutex> postLock(*postMutex);
                if (alive->load(std::memory_order_acquire)) {
                    QMetaObject::invokeMethod(
                        this,
                        [this, watchTok]() {
                            if (m_accountWatchToken != watchTok) {
                                return;
                            }
                            const QString keepAddr = m_account.httpsAddress;
                            m_account = {};
                            m_account.httpsAddress = keepAddr;
                            m_accountDevices.clear();
                            m_serverAuthError = tr("登录已过期，请重新登录");
                            QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                            ServerSettings::clearAccount(settings);
                            if (!keepAddr.isEmpty()) {
                                settings.setValue(QStringLiteral("wan/serverAddress"), keepAddr);
                                settings.sync();
                            }
                            emit recentDevicesChanged();
                            emit serverConfigChanged();
                        },
                        Qt::QueuedConnection);
                }
                break;
            }

            for (int s = 0; s < 20 && !watchTok->stop.load(std::memory_order_acquire); ++s) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }).detach();
}

void SessionLauncher::restartLocalHost()
{
#if defined(PF_HAS_WIN_SERVICE)
    if (m_serviceManaged) {
        pushConfigToService(m_hostEnabled, m_allowRemoteInput, m_shareAudio, m_shareClipboard);
        return;
    }
#endif
    stopLocalHost();
    if (m_hostEnabled) {
        startLocalHost();
    } else {
        setHostState(QStringLiteral("stopped"));
    }
}

void SessionLauncher::disconnectCurrentPeer()
{
#if defined(PF_HAS_WIN_SERVICE)
    if (m_serviceManaged) {
        std::string err;
        if (!pf::svc::ipc_disconnect_client(pf::svc::kServicePipeNameW, 2000, err)) {
            setHostState(QStringLiteral("error"), tr("无法通知系统服务断开连接：%1").arg(QString::fromUtf8(err.c_str())));
        } else {
            refreshServiceState();
        }
        return;
    }
#endif
    restartLocalHost();
}

void SessionLauncher::copyText(const QString &text) const
{
    if (QClipboard *clipboard = QGuiApplication::clipboard(); clipboard != nullptr && !text.isEmpty()) {
        clipboard->setText(text);
    }
}

bool SessionLauncher::updatePairingCode(const QString &code)
{
    const QString normalized = code.trimmed().toUpper();
    if (!DeviceHistory::validCode(normalized)) {
        emit identityError(tr("配对码必须是 8 位英文字母或数字"));
        return false;
    }
    return normalized == m_localAccessCode || saveLocalIdentity({}, normalized);
}

bool SessionLauncher::rotatePairingCode()
{
    constexpr char alphabet[] = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";
    QString code;
    do {
        code.clear();
        for (int index = 0; index < 8; ++index)
            code += QLatin1Char(alphabet[QRandomGenerator::system()->bounded(int(sizeof(alphabet) - 1))]);
    } while (code == m_localAccessCode);
    return updatePairingCode(code);
}

bool SessionLauncher::saveLocalIdentity(const QString &deviceId, const QString &accessCode)
{
    const QByteArray idUtf8 = deviceId.trimmed().toUtf8();
    const QByteArray codeUtf8 = accessCode.trimmed().toUpper().toUtf8();

#if defined(PF_HAS_WIN_SERVICE)
    if (m_serviceManaged) {
        pf::svc::ServiceStatusSnapshot snap{};
        std::string err;
        if (!pf::svc::ipc_set_identity(pf::svc::kServicePipeNameW,
                                       std::string_view(idUtf8.constData(), static_cast<size_t>(idUtf8.size())),
                                       std::string_view(codeUtf8.constData(), static_cast<size_t>(codeUtf8.size())),
                                       snap, 4000, err)) {
            emit identityError(tr("保存失败：ID 码需为 9 位及以上纯数字（不能全为 0），校验码需为 8 位数字或英文字母"));
            return false;
        }
        if (!snap.device_id.empty()) {
            m_localDeviceId = QString::fromUtf8(snap.device_id.c_str());
            m_localAccessCode = QString::fromUtf8(snap.access_code.c_str());
            m_localCertFingerprint = QString::fromUtf8(snap.cert_fingerprint.c_str());
            emit identityChanged();
        }
        return true;
    }
#endif

    const pf_result result = pf_set_host_identity(nullptr, idUtf8.isEmpty() ? nullptr : idUtf8.constData(),
                                                  codeUtf8.isEmpty() ? nullptr : codeUtf8.constData());
    if (result != PF_OK) {
        emit identityError(tr("保存失败：ID 码需为 9 位及以上纯数字（不能全为 0），校验码需为 8 位数字或英文字母"));
        return false;
    }
    reloadIdentity();
    if (m_hostEnabled) {
        restartLocalHost();
    }
    return true;
}

void SessionLauncher::setHostState(const QString &state, const QString &error)
{
    const bool clearingPeer = (state != QStringLiteral("connected"));
    const bool resetSignaling = (state == QStringLiteral("stopped") || state == QStringLiteral("error")
                                 || state == QStringLiteral("starting"));
    const bool changed = (m_hostState != state) || (m_hostError != error)
        || (clearingPeer && (!m_hostPeer.isEmpty() || !m_hostStreamSummary.isEmpty()))
        || (resetSignaling && m_signalingOnline);
    m_hostState = state;
    m_hostError = error;
    if (clearingPeer) {
        m_hostPeer.clear();
        m_hostStreamSummary.clear();
    }
    if (resetSignaling) {
        m_signalingOnline = false;
    }
    if (changed) {
        emit hostStatusChanged();
    }
}

void SessionLauncher::startLocalHost()
{
    if (m_serviceManaged) {
        return;
    }
    stopLocalHost();

    const QString program = QCoreApplication::applicationFilePath();
    if (!QFileInfo::exists(program)) {
        setHostState(QStringLiteral("error"), tr("找不到可执行程序：%1").arg(QDir::toNativeSeparators(program)));
        return;
    }
#if defined(_WIN32)
    // 携带版直接以管理员态运行时自动写入防火墙放行规则（无权限时静默跳过，交由系统防火墙弹窗或系统服务安装流程处理）。
    static bool s_portableFirewallAttempted = false;
    if (!s_portableFirewallAttempted) {
        s_portableFirewallAttempted = true;
        (void)pf::win::ensure_playfast_firewall_rules(QDir::toNativeSeparators(program).toStdWString());
    }
#endif

    QStringList args = {
        QStringLiteral("host"),
        QStringLiteral("--bind"),
        QStringLiteral("0.0.0.0"),
        QStringLiteral("--parent-stdin"),
        QStringLiteral("--ipc-status"),
    };
    if (!m_allowRemoteInput) {
        args.push_back(QStringLiteral("--no-inject"));
    }
    if (!m_shareAudio) {
        args.push_back(QStringLiteral("--no-audio"));
    }
    if (!m_shareClipboard) {
        args.push_back(QStringLiteral("--no-clipboard"));
    }
    args.push_back(QStringLiteral("--local-hold"));
    args.push_back(m_localInputPreempt ? QStringLiteral("5000") : QStringLiteral("0"));
    const QString hostSignalKey = !m_account.hostDeviceSignalToken.isEmpty() ? m_account.hostDeviceSignalToken
                                                                             : m_account.controllerSignalToken;
    const bool useAccountServer = m_account.isLoggedIn() && !m_account.udpServerAddress.isEmpty()
        && !hostSignalKey.isEmpty();
    if (useAccountServer) {
        args.push_back(QStringLiteral("--server"));
        args.push_back(m_account.udpServerAddress);
        args.push_back(QStringLiteral("--server-key-stdin"));
    }

    m_hostStdoutBuffer.clear();
    m_hostLastStderr.clear();
    setHostState(QStringLiteral("starting"));

    auto *process = new QProcess(this);
    m_hostProcess = process;
    process->setProgram(program);
    process->setArguments(args);
    process->setProcessChannelMode(QProcess::SeparateChannels);
    if (useAccountServer) {
        connect(process, &QProcess::started, this, [process, key = hostSignalKey] {
            process->write(key.toUtf8() + '\n');
        }, Qt::SingleShotConnection);
    }

    connect(process, &QProcess::readyReadStandardOutput, this, &SessionLauncher::handleHostStdout);
    connect(process, &QProcess::readyReadStandardError, this, &SessionLauncher::handleHostStderr);
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (process != m_hostProcess || error != QProcess::FailedToStart) {
            return;
        }
        m_hostProcess = nullptr;
        setHostState(QStringLiteral("error"), tr("无法启动本机被控端：%1").arg(process->errorString()));
        process->deleteLater();
    });
    connect(process, &QProcess::finished, this,
            [this, process](int exitCode, QProcess::ExitStatus status) {
                if (process != m_hostProcess) {
                    process->deleteLater();
                    return;
                }
                handleHostStdout();
                handleHostStderr();
                m_hostProcess = nullptr;

                if (!m_hostEnabled || m_serviceManaged) {
                    if (!m_serviceManaged) {
                        setHostState(QStringLiteral("stopped"));
                    }
                } else if (m_hostState != QStringLiteral("error")) {
                    QString reason = m_hostLastStderr;
                    if (reason.isEmpty()) {
                        reason = status == QProcess::CrashExit
                            ? tr("本机被控端异常退出")
                            : tr("本机被控端已停止（退出码 %1）").arg(exitCode);
                    }
                    setHostState(QStringLiteral("error"), reason);
                }
                process->deleteLater();
            });

    process->start();
}

void SessionLauncher::stopLocalHost()
{
    if (m_hostProcess == nullptr) {
        return;
    }
    QProcess *process = m_hostProcess;
    m_hostProcess = nullptr;
    process->disconnect(this);

    if (process->state() != QProcess::NotRunning) {
        // 先经 stdin 通知优雅退出（会先释放远端未松开按键并关闭编码器与端口）。
        process->write("quit\n");
        process->closeWriteChannel();
        if (!process->waitForFinished(1500)) {
            process->terminate();
            if (!process->waitForFinished(1000)) {
                process->kill();
                process->waitForFinished(500);
            }
        }
    }
    process->deleteLater();
    m_hostStdoutBuffer.clear();
    m_hostLastStderr.clear();
}

void SessionLauncher::handleHostStdout()
{
    if (m_hostProcess == nullptr) {
        return;
    }
    m_hostStdoutBuffer.append(m_hostProcess->readAllStandardOutput());
    while (true) {
        const qsizetype newline = m_hostStdoutBuffer.indexOf('\n');
        if (newline < 0) {
            break;
        }
        const QByteArray raw = m_hostStdoutBuffer.left(newline).trimmed();
        m_hostStdoutBuffer.remove(0, newline + 1);
        if (!raw.isEmpty()) {
            parseHostIpcLine(QString::fromUtf8(raw));
        }
    }
}

void SessionLauncher::handleHostStderr()
{
    if (m_hostProcess == nullptr) {
        return;
    }
    const QByteArray chunk = m_hostProcess->readAllStandardError();
    const QList<QByteArray> lines = chunk.split('\n');
    for (const QByteArray &raw : lines) {
        const QString line = QString::fromUtf8(raw).trimmed();
        if (!line.isEmpty()) {
            m_hostLastStderr = line;
        }
    }
}

void SessionLauncher::parseHostIpcLine(const QString &line)
{
    if (m_serviceManaged) {
        return;
    }
    const QStringList tokens = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (tokens.isEmpty()) {
        return;
    }

    const QString &kind = tokens.first();
    if (kind == QStringLiteral("READY")) {
        const QHash<QString, QString> kv = parseKeyValues(tokens, 1);
        bool ok = false;
        const int port = kv.value(QStringLiteral("port")).toInt(&ok);
        if (ok && port > 0) {
            m_hostPort = port;
        }
        m_signalingOnline = (kv.value(QStringLiteral("sig")) == QStringLiteral("1"));
        m_hostPeer.clear();
        m_hostStreamSummary.clear();
        m_hostError.clear();
        m_hostState = QStringLiteral("ready");
        emit hostStatusChanged();
        return;
    }

    if (kind == QStringLiteral("STATUS")) {
        const QHash<QString, QString> kv = parseKeyValues(tokens, 1);
        const bool sigOnline = kv.value(QStringLiteral("sig")) == QStringLiteral("1");
        m_signalingOnline = sigOnline;
        const QString updatedId = kv.value(QStringLiteral("id"));
        if (!updatedId.isEmpty() && updatedId != m_localDeviceId) {
            m_localDeviceId = updatedId;
            emit identityChanged();
        }
        const bool connected = kv.value(QStringLiteral("connected")) == QStringLiteral("1");
        if (connected) {
            const QString peer = kv.value(QStringLiteral("peer"));
            const QString codec = kv.value(QStringLiteral("codec"));
            const bool chroma444 = kv.value(QStringLiteral("chroma")) == QStringLiteral("444");
            const QString fps = kv.value(QStringLiteral("fps"));
            const double kbps = kv.value(QStringLiteral("kbps")).toDouble();
            const bool inject = kv.value(QStringLiteral("inject")) == QStringLiteral("1");
            const bool audio = kv.value(QStringLiteral("audio"), QStringLiteral("1")) == QStringLiteral("1");
            const bool clipboard = kv.value(QStringLiteral("clipboard"), QStringLiteral("1")) == QStringLiteral("1");
            const QString disp = kv.value(QStringLiteral("disp"));
            const bool localBlocked = kv.value(QStringLiteral("local_block")) == QStringLiteral("1");
            const int localRemMs = kv.value(QStringLiteral("local_rem_ms")).toInt();

            m_hostState = QStringLiteral("connected");
            m_hostPeer = (peer == QStringLiteral("-")) ? QString() : peer;
            m_hostError.clear();

            QStringList parts;
            if (!codec.isEmpty() && codec != QStringLiteral("none")) {
                parts.push_back(chroma444 ? QStringLiteral("%1 4:4:4").arg(codec) : codec);
            }
            if (!fps.isEmpty() && fps != QStringLiteral("0.0")) {
                parts.push_back(QStringLiteral("%1 fps").arg(fps));
            }
            if (kbps > 0.0) {
                parts.push_back(QStringLiteral("%1 Mbps").arg(kbps / 1000.0, 0, 'f', 1));
            }
            if (disp.contains(QLatin1Char('/')) && !disp.endsWith(QStringLiteral("/1"))
                && !disp.endsWith(QStringLiteral("/0"))) {
                parts.push_back(tr("屏 %1").arg(disp));
            }
            if (!inject) {
                parts.push_back(tr("仅观看"));
            } else if (localBlocked) {
                const int sec = std::max(1, (localRemMs + 999) / 1000);
                parts.push_back(tr("本地键鼠优先（剩 %1s）").arg(sec));
            } else {
                parts.push_back(tr("键鼠已启用"));
            }
            parts.push_back(audio ? tr("音频已共享") : tr("静音"));
            parts.push_back(clipboard ? tr("剪贴板同步") : tr("无剪贴板"));
            m_hostStreamSummary = parts.join(QStringLiteral(" · "));
        } else {
            m_hostState = QStringLiteral("ready");
            m_hostPeer.clear();
            m_hostStreamSummary.clear();
            m_hostError.clear();
        }
        emit hostStatusChanged();
        return;
    }

    if (kind == QStringLiteral("ERROR")) {
        int code = 0;
        QString detail;
        if (tokens.size() >= 2) {
            bool ok = false;
            const int parsed = tokens[1].toInt(&ok);
            if (ok) {
                code = parsed;
                detail = tokens.mid(2).join(QLatin1Char(' '));
            } else {
                detail = tokens.mid(1).join(QLatin1Char(' '));
            }
        }
        setHostState(QStringLiteral("error"), translateHostError(code, detail));
    }
}

void SessionLauncher::connectTo(const QString &host, const QString &accessCode)
{
    const QString trimmedHost = host.trimmed();
    const QString trimmedCode = accessCode.trimmed().toUpper();
    if (trimmedCode.isEmpty() && DeviceHistory::validId(trimmedHost)) {
        const std::string targetStd = trimmedHost.toStdString();
        for (const auto &ad : m_accountDevices) {
            if (ad.device_id == targetStd && !ad.unsealed_owner_secret.empty()) {
                if (!ad.online) {
                    const QString msg = tr("该同账号设备当前离线，开机或启动系统服务后将自动上线");
                    setLastSessionError(trimmedHost, QStringLiteral("offline"), msg);
                    emit sessionError(trimmedHost, msg);
                    return;
                }
                m_history.ensureAccountDeviceShell(trimmedHost, QString::fromStdString(ad.host_name),
                                                   QString::fromStdString(ad.os_platform),
                                                   QString::fromStdString(ad.cert_fp_hex));
                startSession(trimmedHost, QString::fromStdString(ad.unsealed_owner_secret),
                             QString::fromStdString(ad.cert_fp_hex));
                return;
            }
        }
    }
    startSession(trimmedHost, trimmedCode, {});
}

void SessionLauncher::reconnectDevice(const QString &deviceId)
{
    const std::string targetStd = deviceId.trimmed().toStdString();
    for (const auto &ad : m_accountDevices) {
        if (ad.device_id == targetStd && !ad.unsealed_owner_secret.empty()) {
            if (!ad.online) {
                const QString msg = tr("该同账号设备当前离线，开机或启动系统服务后将自动上线");
                setLastSessionError(deviceId, QStringLiteral("offline"), msg);
                emit sessionError(deviceId, msg);
                return;
            }
            m_history.ensureAccountDeviceShell(deviceId, QString::fromStdString(ad.host_name),
                                               QString::fromStdString(ad.os_platform),
                                               QString::fromStdString(ad.cert_fp_hex));
            startSession(deviceId, QString::fromStdString(ad.unsealed_owner_secret),
                         QString::fromStdString(ad.cert_fp_hex));
            return;
        }
    }

    const auto *device = m_history.find(deviceId);
    const QString code = device ? device->pairingCode() : QString();
    if (code.isEmpty()) {
        const QString msg = tr("请重新输入伙伴的配对码");
        setPairExpiredDevice(deviceId);
        setLastSessionError(deviceId, QStringLiteral("auth_failed"), msg);
        emit sessionError(deviceId, msg);
        return;
    }
    const bool hasServer = hasServerConfig();
    const auto route = m_history.resolveReconnectRoute(deviceId, hasServer);
    if (route.kind == pf::client::ReconnectRouteKind::DirectIp) {
        startSession(QString::fromStdString(route.target), code, QString::fromStdString(route.cert_fingerprint));
        return;
    }
    startSession(deviceId, code, device->fingerprint);
}

bool SessionLauncher::removeDevice(const QString &deviceId)
{
    bool removedAny = false;
    const std::string devStd = deviceId.toStdString();
    for (auto it = m_accountDevices.begin(); it != m_accountDevices.end(); ++it) {
        if (it->device_id == devStd) {
            m_accountDevices.erase(it);
            removedAny = true;
            if (m_account.isLoggedIn()) {
                const std::string addrStd = m_account.httpsAddress.toStdString();
                const std::string sessStd = m_account.sessionToken.toStdString();
                std::thread([addrStd, sessStd, devStd]() {
                    pf::net::server_account_unbind_device(addrStd, sessStd, devStd);
                }).detach();
            }
            break;
        }
    }
    if (m_history.remove(deviceId)) {
        removedAny = true;
    }
    if (!removedAny) {
        return false;
    }
    if (m_remoteSessionDeviceId == deviceId) {
        m_remoteSessionDeviceId.clear();
    }
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_history.save(settings);
    settings.sync();
    emit recentDevicesChanged();
    return true;
}

void SessionLauncher::startSession(const QString &target, const QString &code, const QString &fingerprint,
                                   bool ignoreSavedFormat, PathOverride pathOverride, int busyRetriesLeft)
{
    const bool directIp = isValidDirectIpTarget(target);
    const bool validId = DeviceHistory::validId(target);
    const bool validOwnerSecret = DeviceHistory::validOwnerSecret(code);
    if ((!directIp && !validId) || (!DeviceHistory::validCode(code) && !validOwnerSecret)) {
        const QString msg = directIp ? tr("请输入有效的 IP 地址和八位配对码")
                                     : tr("请输入有效的控制码和八位配对码");
        setLastSessionError(target, QStringLiteral("invalid_argument"), msg);
        emit sessionError(target, msg);
        return;
    }
    const bool useAccountServer = m_account.isLoggedIn() && !m_account.udpServerAddress.isEmpty()
        && !m_account.controllerSignalToken.isEmpty();
    if (!directIp && !useAccountServer) {
        const QString msg = tr("尚未登录服务器，请点击右上角「登录」连接服务器后再使用控制码");
        setLastSessionError(target, QStringLiteral("not_logged_in"), msg);
        emit sessionError(target, msg);
        return;
    }

    const QString program = QCoreApplication::applicationFilePath();
    if (!QFileInfo::exists(program)) {
        emit sessionError(target, tr("找不到程序文件：%1").arg(QDir::toNativeSeparators(program)));
        return;
    }

    // 客户端主窗口内只展示当前一个远程画面标签页；发起新连接前先优雅关闭旧会话。
    // 同一设备切换连接通路的重连（旧进程已脱离）保留远程页状态，避免界面闪回首页或退出全屏。
    const bool seamlessRestart = (pathOverride != PathOverride::Default) && m_hasActiveSession
        && m_activeSessionProcess == nullptr && m_remoteSessionTarget == target;
    if (!seamlessRestart && (m_hasActiveSession || m_activeSessionProcess != nullptr)) {
        stopActiveSessionProcess(false);
    }

    const quintptr parentHwnd = m_hostWindow ? static_cast<quintptr>(m_hostWindow->winId()) : 0;
    const bool embedded = parentHwnd != 0;

    QStringList sessionArgs = {
        QStringLiteral("session"),
        QStringLiteral("--host"),
        target,
        QStringLiteral("--ui-session"),
    };
    if (embedded) {
        sessionArgs << QStringLiteral("--parent-hwnd") << QString::number(static_cast<qulonglong>(parentHwnd));
        QRect initRect;
        if (m_hasRemoteViewportRect && m_remoteViewportVisible) {
            initRect = m_remoteViewportRect;
        } else if (m_hostWindow != nullptr) {
            const qreal dpr = std::max<qreal>(1.0, m_hostWindow->devicePixelRatio());
            const int chromePx = static_cast<int>(std::lround(70.0 * dpr));
            const int insetPx = (m_hostWindow->visibility() == QWindow::Maximized
                                 || m_hostWindow->visibility() == QWindow::FullScreen)
                ? 0
                : static_cast<int>(std::lround(4.0 * dpr));
            const int winW = std::max(1, static_cast<int>(std::lround(m_hostWindow->width() * dpr)) - insetPx * 2);
            const int winH =
                std::max(1, static_cast<int>(std::lround(m_hostWindow->height() * dpr)) - chromePx - insetPx);
            initRect = QRect(insetPx, chromePx, winW, winH);
        }
        if (initRect.width() > 0 && initRect.height() > 0) {
            sessionArgs << QStringLiteral("--rect")
                        << QStringLiteral("%1,%2,%3,%4")
                               .arg(initRect.x())
                               .arg(initRect.y())
                               .arg(initRect.width())
                               .arg(initRect.height());
        }
    }
    QString savedCodec;
    bool savedChroma444 = false;
    if (!directIp && !ignoreSavedFormat) {
        if (const auto *saved = m_history.find(target); saved != nullptr && !saved->preferredCodec.isEmpty()) {
            savedCodec = saved->preferredCodec;
            savedChroma444 = saved->preferredChroma444;
        }
    }
    const bool usedSavedFormat = !savedCodec.isEmpty();
    const bool useForceRelay = !directIp
        && (pathOverride == PathOverride::ForceRelay
            || (pathOverride == PathOverride::Default && m_forceRelay));
    if (!directIp) {
        sessionArgs << QStringLiteral("--id") << target;
        sessionArgs << QStringLiteral("--server") << m_account.udpServerAddress;
        sessionArgs << QStringLiteral("--server-key-stdin");
        if (useForceRelay)
            sessionArgs << QStringLiteral("--force-relay");
    }
    if (!fingerprint.isEmpty())
        sessionArgs << QStringLiteral("--fingerprint") << fingerprint;
    if (usedSavedFormat) {
        sessionArgs << QStringLiteral("--codec") << savedCodec
                    << QStringLiteral("--chroma") << (savedChroma444 ? QStringLiteral("444") : QStringLiteral("420"));
    } else if (m_preferChroma444) {
        sessionArgs.push_back(QStringLiteral("--chroma"));
        sessionArgs.push_back(QStringLiteral("444"));
    }
    if (!m_grabSystemKeysByDefault) {
        sessionArgs.push_back(QStringLiteral("--no-grab-syskeys"));
    }
    sessionArgs << QStringLiteral("--res-mode") << m_defaultResolutionMode
                << QStringLiteral("--bitrate") << QString::number(m_defaultBitrateKbps);
    if (m_defaultBitrateMode == QStringLiteral("fixed")) {
        sessionArgs.push_back(QStringLiteral("--no-abr"));
    }
    m_remoteResolutionMode = m_defaultResolutionMode;
    m_remoteBitrateMode = m_defaultBitrateMode;
    m_remoteBitrateKbps = m_defaultBitrateKbps;
    emit remoteStreamConfigChanged();

    auto *process = new QProcess(this);
    m_sessionProcesses.push_back(process);
    process->setProgram(program);
    process->setArguments(sessionArgs);
    process->setProcessChannelMode(QProcess::ForwardedErrorChannel);

    const auto authenticated = std::make_shared<bool>(false);
    const auto userClosed = std::make_shared<bool>(false);
    const auto lastErrorCode = std::make_shared<int>(0);
    const auto lastErrorDetail = std::make_shared<std::string>();

    m_activeSessionProcess = process;
    m_activeSessionUserClosed = userClosed;
    m_activeSessionEmbedded = embedded;
    m_activeSessionChildShown = false;
    m_hasActiveSession = true;
    m_remoteSessionConnected = false;
    m_remoteFrameReady = false;
    m_remoteMouseLocked = false;
    m_remoteAudioActive = true;
    m_remoteAudioMuted = false;
    m_remoteSystemKeysGrabbed = m_grabSystemKeysByDefault;
    m_remoteSessionTarget = target;
    m_remoteSessionDeviceId = (!directIp && m_history.find(target) != nullptr) ? target : QString();
    m_remoteSessionDirectIp = directIp;
    m_activeSessionForceRelay = useForceRelay;
    m_remoteSwitchedFromP2p = (!directIp && pathOverride == PathOverride::ForceRelay);
    m_activeSessionCode = code;
    m_activeSessionFingerprint = fingerprint;
    m_remoteConnectionMode = 0;
    m_remoteConnectionSwitching = seamlessRestart;
    m_remoteConnectionSwitchTarget = !seamlessRestart
        ? PF_CONN_NONE
        : (pathOverride == PathOverride::ForceRelay ? PF_CONN_RELAY : PF_CONN_DIRECT);
    if (!seamlessRestart) {
        clearLastSessionError();
        dismissPairExpired();
        clearLastDisconnect();
        m_remoteSessionLabel = formatTargetDisplay(target, m_history);
        if (const auto *saved = m_history.find(target); saved != nullptr) {
            m_remoteSessionPlatform = saved->platform;
        } else {
            m_remoteSessionPlatform.clear();
        }
        m_remoteSessionStatus = tr("正在连接到 %1…").arg(m_remoteSessionLabel);
    } else {
        m_remoteSessionStatus = (pathOverride == PathOverride::ForceRelay)
            ? tr("正在切换到 UDP 中继…")
            : tr("正在切回 P2P 直连…");
    }
    m_remoteSessionStats.clear();
    emit remoteConnectionChanged();
    emit remoteSessionChanged();
    emit remoteSessionStarted();
    syncUnifiedAgentState();

    const auto readEvents = [this, process, target, code, fingerprint, directIp, authenticated, lastErrorCode,
                             lastErrorDetail] {
        while (process->canReadLine()) {
            const QByteArray rawLine = process->readLine();
            const QByteArray trimmed = rawLine.trimmed();
            if (trimmed.isEmpty()) {
                continue;
            }
            if (trimmed.startsWith("PF_ERROR ")) {
                const QByteArray body = trimmed.mid(9);
                const qsizetype sp = body.indexOf(' ');
                bool okCode = false;
                const int errCode = (sp > 0 ? body.left(sp) : body).toInt(&okCode);
                if (okCode) {
                    *lastErrorCode = errCode;
                    if (sp > 0) {
                        *lastErrorDetail = body.mid(sp + 1).trimmed().toStdString();
                    }
                }
                continue;
            }
            if (!*authenticated && trimmed.startsWith("PF_AUTHENTICATED ")) {
                bool confirmed = false;
                if (directIp) {
                    const QString authId = extractAuthDeviceId(trimmed);
                    if (!authId.isEmpty() && m_history.confirm(authId, code, trimmed, fingerprint)) {
                        confirmed = true;
                        m_history.setDirectAddress(authId, target);
                        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                        m_history.save(settings);
                        emit recentDevicesChanged();
                    } else {
                        confirmed = isValidDirectAuthEvent(trimmed) && fingerprint.isEmpty();
                    }
                } else if (m_history.confirm(target, code, trimmed, fingerprint)) {
                    confirmed = true;
                    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                    m_history.save(settings);
                    emit recentDevicesChanged();
                }
                if (confirmed) {
                    *authenticated = true;
                    if (process == m_activeSessionProcess) {
                        m_remoteSessionConnected = true;
                        if (!directIp) {
                            m_remoteSessionDeviceId = target;
                            m_remoteSessionDirectIp = false;
                            if (m_activeSessionFingerprint.isEmpty()) {
                                if (const auto *saved = m_history.find(target); saved != nullptr) {
                                    m_activeSessionFingerprint = saved->fingerprint;
                                }
                            }
                            if (m_remoteActiveCodec != 0) {
                                persistRemoteDeviceFormat(m_remoteActiveCodec, m_remoteActiveChroma444);
                            }
                        } else {
                            const QString authId = extractAuthDeviceId(trimmed);
                            m_remoteSessionDeviceId = authId;
                            m_remoteSessionDirectIp = true;
                        }
                        if (const auto peer = pf::client::parse_authenticated_event(
                                std::string_view(trimmed.constData(), static_cast<size_t>(trimmed.size())));
                            peer.has_value() && !peer->cert_fingerprint.empty()) {
                            m_activeSessionFingerprint = QString::fromStdString(peer->cert_fingerprint);
                        }
                        const QString hostName = extractAuthHostName(trimmed);
                        if (!hostName.isEmpty()) {
                            m_remoteSessionLabel = hostName;
                        }
                        const QString platform = extractAuthPlatform(trimmed);
                        if (!platform.isEmpty()) {
                            m_remoteSessionPlatform = platform;
                        }
                        if (!m_remoteFrameReady) {
                            m_remoteSessionStatus = tr("已认证，正在加载画面…");
                        }
                        emit remoteConnectionChanged();
                        emit remoteSessionChanged();
                        emit remoteUnlockChanged();
                        maybeAutoUnlockRemote();
                        if (m_agent) {
                            m_agent->onRemoteConnected();
                        }
                        syncUnifiedAgentState();
                    }
                    emit sessionAuthenticated(target);
                }
                continue;
            }
            if (process != m_activeSessionProcess) {
                continue;
            }
#if defined(_WIN32)
            if (trimmed == "PF_LOCAL_PEER" && m_hostWindow && m_activeSessionEmbedded) {
                m_captureExcluded = true;
                syncMainWindowCaptureExclusion();
                continue;
            }
#endif
            if (trimmed == "PF_FRAME_READY") {
                if (m_remoteConnectionSwitching) {
                    const bool switchedToRelay = (m_remoteConnectionSwitchTarget == PF_CONN_RELAY);
                    m_remoteConnectionSwitching = false;
                    m_remoteConnectionSwitchTarget = PF_CONN_NONE;
                    emit remoteConnectionChanged();
                    showRemoteSessionNotice(
                        switchedToRelay ? tr("已切换至 UDP Relay 中继") : tr("已切回 P2P 直连"), 2500);
                }
                if (!m_remoteFrameReady) {
                    m_remoteFrameReady = true;
                    m_remoteSessionStatus = tr("已连接");
                    syncEmbeddedVisibility();
                    emit remoteSessionChanged();
                }
            } else if (trimmed.startsWith("PF_STATS ")) {
                const QString nextStats = QString::fromUtf8(trimmed.mid(9)).trimmed();
                if (m_remoteSessionStats != nextStats) {
                    m_remoteSessionStats = nextStats;
                    emit remoteSessionChanged();
                }
            } else if (trimmed.startsWith("PF_DISPLAYS ")) {
                parseRemoteDisplaysLine(trimmed.mid(12));
            } else if (trimmed.startsWith("PF_DISPLAY_MODES ")) {
                parseRemoteDisplayModesLine(trimmed.mid(17));
            } else if (trimmed.startsWith("PF_LOCK_STATE ")) {
                parseRemoteLockStateLine(trimmed.mid(14));
            } else if (trimmed.startsWith("PF_UNLOCK_RESULT ")) {
                parseRemoteUnlockResultLine(trimmed.mid(17));
            } else if (trimmed.startsWith("PF_TOOLBAR ")) {
                parseRemoteToolbarLine(trimmed.mid(11));
            } else if (trimmed == "PF_TOGGLE_FULLSCREEN") {
                emit toggleFullscreenRequested();
            } else if (trimmed == "PF_MOUSE_LOCK 1" || trimmed == "PF_MOUSE_LOCK 0") {
                const bool locked = (trimmed.endsWith('1'));
                if (m_remoteMouseLocked != locked) {
                    m_remoteMouseLocked = locked;
                    emit remoteSessionChanged();
                }
            } else if (trimmed == "PF_DESKTOP_BLOCKED 1" || trimmed == "PF_DESKTOP_BLOCKED 0") {
                const bool blocked = trimmed.endsWith('1');
                const QString nextStatus = blocked
                    ? tr("被控端当前处于锁屏、屏保或 UAC 安全桌面，普通权限无法采集画面。\n请在被控端「设置 → 系统服务」中启用系统服务，或在被控端解锁后自动恢复。")
                    : (m_remoteFrameReady ? tr("已连接") : tr("已认证，正在加载画面…"));
                if (m_remoteSessionStatus != nextStatus) {
                    m_remoteSessionStatus = nextStatus;
                    emit remoteSessionChanged();
                }
            } else if (trimmed.startsWith("PF_INPUT_BLOCKED ")) {
                parseRemoteInputBlockedLine(trimmed.mid(17));
            } else if (trimmed.startsWith("PF_AI_MSG ")) {
                const QByteArray body = trimmed.mid(10);
                const qsizetype sp = body.indexOf(' ');
                if (sp > 0 && m_agent) {
                    bool okKind = false;
                    const quint32 kind = body.left(sp).toUInt(&okKind);
                    if (okKind) {
                        m_agent->onTunnelMessage(kind, body.mid(sp + 1));
                    }
                }
            } else if (trimmed == "PF_AI_OPEN") {
                if (!agentSuppressedByRemoteControl()) {
                    emit openAgentRequested();
                }
            } else if (trimmed == "PF_AI_TOGGLE_MIC") {
                if (!agentSuppressedByRemoteControl() && m_agent) {
                    m_agent->toggleLive();
                }
            } else if (trimmed == "PF_AI_MIC_ERROR") {
                if (m_agent) m_agent->onMicError();
            }
        }
    };
    connect(process, &QProcess::readyReadStandardOutput, this, readEvents);

    QByteArray credentials = code.toLatin1() + '\n';
    if (!directIp && useAccountServer)
        credentials += m_account.controllerSignalToken.toUtf8() + '\n';
    connect(process, &QProcess::started, this, [this, process, credentials, embedded, userClosed] {
        process->write(credentials);
        if (!embedded) {
            process->closeWriteChannel();
        } else if (*userClosed) {
            process->write("QUIT\n");
            process->closeWriteChannel();
        }
        ++m_activeSessions;
        emit activeSessionsChanged();
        if (process == m_activeSessionProcess && embedded && !*userClosed) {
            sendEmbeddedRect();
            syncEmbeddedVisibility();
        }
    }, Qt::SingleShotConnection);
    connect(process, &QProcess::errorOccurred, this, [this, process, target, userClosed](QProcess::ProcessError error) {
        // 只有启动失败不会再触发 finished；崩溃等其他错误统一在 finished 里处理。
        if (error != QProcess::FailedToStart) {
            return;
        }
        m_sessionProcesses.removeOne(process);
        if (process == m_activeSessionProcess) {
            clearActiveSessionState(true);
        }
        if (!*userClosed) {
            emit sessionError(target, process->errorString());
        }
        process->deleteLater();
    });
    connect(process, &QProcess::finished, this,
            [this, process, target, code, fingerprint, directIp, usedSavedFormat, readEvents, authenticated,
             userClosed, ignoreSavedFormat, pathOverride, busyRetriesLeft, lastErrorCode,
             lastErrorDetail](int exitCode, QProcess::ExitStatus status) {
                readEvents();
                m_sessionProcesses.removeOne(process);
                if (m_activeSessions > 0) {
                    --m_activeSessions;
                    emit activeSessionsChanged();
                }
                const auto detachActiveProcess = [this, process] {
                    if (process == m_activeSessionProcess) {
                        m_activeSessionProcess = nullptr;
                        m_activeSessionUserClosed.reset();
                        m_activeSessionEmbedded = false;
                        m_activeSessionChildShown = false;
                    }
                };
                const bool retryAutoFormat = (!*userClosed && process == m_activeSessionProcess
                                              && status == QProcess::NormalExit && exitCode == 4
                                              && !*authenticated && usedSavedFormat);
                if (retryAutoFormat) {
                    detachActiveProcess();
                    process->deleteLater();
                    startSession(target, code, fingerprint, true, pathOverride, busyRetriesLeft);
                    return;
                }
                // 切换连接通路的重连被拒：多半是被控端还未释放旧连接（busy），稍后重试且不作废配对码。
                const bool retryPathSwitch = (!*userClosed && process == m_activeSessionProcess
                                              && status == QProcess::NormalExit
                                              && pf::session_exit::retry_path_switch(
                                                  exitCode, *authenticated, pathOverride != PathOverride::Default,
                                                  busyRetriesLeft));
                if (retryPathSwitch) {
                    detachActiveProcess();
                    process->deleteLater();
                    const quint64 generation = m_sessionGeneration;
                    QTimer::singleShot(kRelaySwitchRetryMs, this,
                                       [this, target, code, fingerprint, ignoreSavedFormat, pathOverride,
                                        busyRetriesLeft, generation] {
                                           if (generation != m_sessionGeneration || !m_hasActiveSession
                                               || m_activeSessionProcess != nullptr) {
                                               return;
                                           }
                                           startSession(target, code, fingerprint, ignoreSavedFormat, pathOverride,
                                                        busyRetriesLeft - 1);
                                       });
                    return;
                }
                if (process == m_activeSessionProcess) {
                    clearActiveSessionState(true);
                }
                if (!*userClosed) {
                    if (status == QProcess::CrashExit) {
                        const QString msg = tr("会话进程异常退出");
                        if (*authenticated) {
                            setLastDisconnect(target, msg);
                        } else {
                            setLastSessionError(target, QStringLiteral("crash"), msg);
                        }
                        emit sessionError(target, msg);
                    } else if (exitCode == 0 && *lastErrorCode == 0 && !*authenticated) {
                        const QString msg = tr("连接已取消");
                        setLastSessionError(target, QStringLiteral("cancelled"), msg);
                        emit sessionError(target, msg);
                    } else if (exitCode != 0 || *lastErrorCode < 0) {
                        pf::client::SessionFailureContext ctx{};
                        ctx.error_code = *lastErrorCode;
                        if (ctx.error_code == 0) {
                            if (exitCode == pf::session_exit::busy) {
                                ctx.error_code = PF_ERR_BUSY;
                            } else if (exitCode == pf::session_exit::auth) {
                                ctx.error_code = PF_ERR_AUTH;
                            } else if (exitCode == pf::session_exit::unsupported) {
                                ctx.error_code = PF_ERR_UNSUPPORTED;
                            } else {
                                ctx.error_code = PF_ERR_CONNECTION;
                            }
                        }
                        ctx.raw_detail = *lastErrorDetail;
                        ctx.direct_ip = directIp;
                        ctx.authenticated = *authenticated;
                        ctx.path_switching = (pathOverride != PathOverride::Default);
                        ctx.switching_to_relay = (pathOverride == PathOverride::ForceRelay);
                        const pf::client::SessionFailureInfo info = pf::client::classify_session_failure(ctx);
                        const QString msg = QString::fromUtf8(info.user_message.data(),
                                                              static_cast<qsizetype>(info.user_message.size()));
                        const QString category = QString::fromUtf8(info.category.data(),
                                                                   static_cast<qsizetype>(info.category.size()));
                        if (info.should_invalidate_saved_code && !fingerprint.isEmpty()
                            && m_history.invalidateCode(target, fingerprint, code)) {
                            QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                            m_history.save(settings);
                            emit recentDevicesChanged();
                            setPairExpiredDevice(target);
                        }
                        if (*authenticated) {
                            setLastDisconnect(target, msg);
                        } else {
                            setLastSessionError(target, category, msg);
                        }
                        emit sessionError(target, msg);
                    }
                }
                process->deleteLater();
            });

    process->start();
}

#if defined(PF_HAS_WIN_SERVICE)

void SessionLauncher::startServicePollWorker()
{
    if (m_servicePollThread.joinable()) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(m_servicePollMutex);
        m_servicePollStop = false;
        m_servicePollRequested = false;
    }
    const auto alive = m_alive;
    const auto postMutex = m_postMutex;
    m_servicePollThread = std::thread([this, alive, postMutex] {
        for (;;) {
            bool doServerSync = false;
            QByteArray syncAddr;
            QByteArray syncKey;
            {
                std::unique_lock<std::mutex> lock(m_servicePollMutex);
                m_servicePollCv.wait(lock, [this] { return m_servicePollStop || m_servicePollRequested; });
                if (m_servicePollStop) {
                    return;
                }
                m_servicePollRequested = false;
                if (m_serviceServerSyncPending) {
                    doServerSync = true;
                    syncAddr = m_serviceSyncAddress;
                    syncKey = m_serviceSyncKey;
                    m_serviceServerSyncPending = false;
                }
            }

            const auto scm = pf::svc::query_windows_service_state();
            bool ipcOnline = false;
            pf::svc::ServiceStatusSnapshot snap{};
            std::string err;
            if (scm == pf::svc::ServiceInstallState::running || scm == pf::svc::ServiceInstallState::start_pending) {
                if (doServerSync && !syncAddr.isEmpty()) {
                    ipcOnline = pf::svc::ipc_set_server(
                        pf::svc::kServicePipeNameW,
                        std::string_view(syncAddr.constData(), static_cast<size_t>(syncAddr.size())),
                        std::string_view(syncKey.constData(), static_cast<size_t>(syncKey.size())),
                        snap, 2000, err);
                }
                if (!ipcOnline) {
                    ipcOnline = pf::svc::ipc_query_status(pf::svc::kServicePipeNameW, snap, 350, err);
                }
            }

            const std::lock_guard<std::mutex> postLock(*postMutex);
            if (!alive->load(std::memory_order_acquire)) {
                return;
            }
            QMetaObject::invokeMethod(
                this,
                [this, scm, ipcOnline, snap] {
                    const QString nextInstall = serviceStateToString(scm);
                    const bool installChanged = (m_serviceInstallState != nextInstall);
                    m_serviceInstallState = nextInstall;

                    if (ipcOnline) {
                        const bool becameManaged = !m_serviceManaged;
                        if (becameManaged) {
                            m_serviceManaged = true;
                            markServiceOnboardingCompleted();
                            // 停掉用户态 host，避免与 SYSTEM 服务 Worker 抢占同一端口。
                            stopLocalHost();
                            if (m_localAgentBridge != nullptr) {
                                m_localAgentBridge->setPreferServicePipe(true);
                            }
                            // 首次切换至 SYSTEM 服务托管时，自动为系统服务身份签发并同步无人值守上线凭据。
                            if (m_account.isLoggedIn()) {
                                triggerHostAccountEnrollmentAsync();
                            }
                        }

                        const bool nextPreempt = (snap.local_hold_ms > 0u);
                        const bool cfgChanged = (m_hostEnabled != snap.enabled
                                                 || m_allowRemoteInput != snap.inject_input
                                                 || m_shareAudio != snap.enable_audio
                                                 || m_shareClipboard != snap.enable_clipboard
                                                 || m_localInputPreempt != nextPreempt);
                        m_hostEnabled = snap.enabled;
                        m_allowRemoteInput = snap.inject_input;
                        m_shareAudio = snap.enable_audio;
                        m_shareClipboard = snap.enable_clipboard;
                        m_localInputPreempt = nextPreempt;
                        if (cfgChanged) {
                            emit hostConfigChanged();
                        }

                        const QString nextId = QString::fromUtf8(snap.device_id.c_str());
                        const QString nextCode = QString::fromUtf8(snap.access_code.c_str());
                        const QString nextFp = QString::fromUtf8(snap.cert_fingerprint.c_str());
                        if (!nextId.isEmpty()
                            && (nextId != m_localDeviceId || nextCode != m_localAccessCode
                                || nextFp != m_localCertFingerprint)) {
                            m_localDeviceId = nextId;
                            m_localAccessCode = nextCode;
                            m_localCertFingerprint = nextFp;
                            emit identityChanged();
                        }

                        const int nextPort = snap.port != 0 ? snap.port : PF_DEFAULT_PORT;
                        const QString nextDesktop = QString::fromUtf8(snap.desktop_name.c_str());
                        QString nextState;
                        QString nextPeer;
                        QString nextSummary;
                        QString nextError;
                        if (!snap.enabled) {
                            nextState = QStringLiteral("stopped");
                        } else if (!snap.error_text.empty() && !snap.host_ready) {
                            nextState = QStringLiteral("error");
                            nextError = translateHostError(0, QString::fromUtf8(snap.error_text.c_str()));
                        } else if (snap.connected) {
                            nextState = QStringLiteral("connected");
                            nextPeer = QString::fromUtf8(snap.peer.c_str());
                            nextSummary = buildServiceStreamSummary(snap);
                        } else if (snap.host_ready) {
                            nextState = QStringLiteral("ready");
                        } else {
                            nextState = QStringLiteral("starting");
                        }

                        const bool statusChanged = (m_hostPort != nextPort
                                                    || m_hostDesktopName != nextDesktop
                                                    || m_hostState != nextState || m_hostPeer != nextPeer
                                                    || m_hostStreamSummary != nextSummary
                                                    || m_hostError != nextError
                                                    || m_signalingOnline != snap.signaling_online);
                        m_hostPort = nextPort;
                        m_hostDesktopName = nextDesktop;
                        m_hostState = nextState;
                        m_hostPeer = nextPeer;
                        m_hostStreamSummary = nextSummary;
                        m_hostError = nextError;
                        m_signalingOnline = snap.signaling_online;
                        if (statusChanged) {
                            emit hostStatusChanged();
                        }
                        if (becameManaged || installChanged) {
                            updateServicePollInterval();
                            emit serviceStateChanged();
                        }
                        return;
                    }

                    // SYSTEM 服务已不在运行：若之前由服务托管，平滑切回用户态 host。
                    const bool leftManaged = m_serviceManaged
                        && (scm == pf::svc::ServiceInstallState::stopped
                            || scm == pf::svc::ServiceInstallState::not_installed);
                    if (leftManaged) {
                        m_serviceManaged = false;
                        m_hostDesktopName.clear();
                        if (m_localAgentBridge != nullptr) {
                            m_localAgentBridge->setPreferServicePipe(false);
                        }
                        reloadIdentity();
                        if (m_hostEnabled) {
                            startLocalHost();
                        } else {
                            setHostState(QStringLiteral("stopped"));
                        }
                        updateServicePollInterval();
                        emit serviceStateChanged();
                    } else if (installChanged) {
                        updateServicePollInterval();
                        emit serviceStateChanged();
                    }
                },
                Qt::QueuedConnection);
        }
    });
}

void SessionLauncher::stopServicePollWorker()
{
    if (!m_servicePollThread.joinable()) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(m_servicePollMutex);
        m_servicePollStop = true;
    }
    m_servicePollCv.notify_one();
    m_servicePollThread.join();
}

void SessionLauncher::updateServicePollInterval()
{
    if (m_servicePollTimer == nullptr) {
        return;
    }
    // 主窗口隐藏在托盘且未安装 SYSTEM 服务时，把轮询间隔放宽到 8 秒，避免无意义唤醒。
    const int targetMs = (m_windowHiddenInTray && !m_serviceManaged
                          && m_serviceInstallState == QStringLiteral("not_installed"))
        ? 8000
        : 1200;
    if (m_servicePollTimer->interval() != targetMs) {
        m_servicePollTimer->setInterval(targetMs);
    }
}

void SessionLauncher::pollSystemServiceAsync()
{
    if (!m_servicePollThread.joinable()) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(m_servicePollMutex);
        if (m_servicePollRequested || m_servicePollStop) {
            return;
        }
        m_servicePollRequested = true;
    }
    m_servicePollCv.notify_one();
}

void SessionLauncher::pushConfigToService(bool enabled, bool allowInput, bool audio, bool clipboard)
{
    pf::svc::ServiceStatusSnapshot snap{};
    std::string err;
    const uint32_t holdMs = m_localInputPreempt ? 5000u : 0u;
    if (!pf::svc::ipc_set_config(pf::svc::kServicePipeNameW, enabled, allowInput, audio, clipboard, snap, 3000, err,
                                 holdMs)) {
        m_serviceActionMessage = tr("配置下发至系统服务失败：%1").arg(QString::fromUtf8(err.c_str()));
        emit serviceStateChanged();
        pollSystemServiceAsync();
        return;
    }
    if (m_signalingOnline != snap.signaling_online) {
        m_signalingOnline = snap.signaling_online;
        emit hostStatusChanged();
    }
    if (!snap.enabled) {
        setHostState(QStringLiteral("stopped"));
    } else if (!snap.error_text.empty() && !snap.host_ready) {
        setHostState(QStringLiteral("error"), translateHostError(0, QString::fromUtf8(snap.error_text.c_str())));
    } else if (snap.connected) {
        m_hostState = QStringLiteral("connected");
        m_hostPeer = QString::fromUtf8(snap.peer.c_str());
        m_hostStreamSummary = buildServiceStreamSummary(snap);
        m_hostError.clear();
        emit hostStatusChanged();
    } else if (snap.host_ready) {
        setHostState(QStringLiteral("ready"));
    } else {
        setHostState(QStringLiteral("starting"));
    }
}

void SessionLauncher::runElevatedServiceCommand(const QString &subArgs, const QString &actionLabel,
                                                bool stopLocalHostFirst)
{
    if (m_serviceActionBusy) {
        return;
    }
    const QString exePath = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    if (!QFileInfo::exists(exePath)) {
        m_serviceActionMessage = tr("找不到可执行文件：%1").arg(exePath);
        emit serviceStateChanged();
        return;
    }

    const bool hadLocalHost = (m_hostProcess != nullptr);
    if (stopLocalHostFirst && !m_serviceManaged) {
        // 先释放 36880 端口，确保 SYSTEM Worker 启动后可立即绑定。
        stopLocalHost();
        setHostState(QStringLiteral("starting"));
    }

    m_serviceActionBusy = true;
    m_serviceActionMessage = tr("正在请求管理员权限以%1…").arg(actionLabel);
    emit serviceStateChanged();

    const std::wstring wExe = exePath.toStdWString();
    const std::wstring wParams = subArgs.toStdWString();

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = wExe.c_str();
    sei.lpParameters = wParams.c_str();
    sei.nShow = SW_HIDE;

    if (ShellExecuteExW(&sei) == FALSE) {
        const DWORD err = GetLastError();
        m_serviceActionBusy = false;
        if (err == ERROR_CANCELLED) {
            m_serviceActionMessage = tr("已取消管理员授权");
        } else {
            m_serviceActionMessage = tr("%1失败（错误码 %2）").arg(actionLabel).arg(static_cast<qulonglong>(err));
        }
        emit serviceStateChanged();
        if (stopLocalHostFirst && hadLocalHost && !m_serviceManaged && m_hostEnabled) {
            startLocalHost();
        }
        return;
    }

    HANDLE proc = sei.hProcess;
    const auto alive = m_alive;
    const auto postMutex = m_postMutex;
    SessionLauncher *rawSelf = this;

    std::thread([rawSelf, alive, postMutex, proc, actionLabel, stopLocalHostFirst, hadLocalHost] {
        DWORD exitCode = 1;
        if (proc != nullptr) {
            WaitForSingleObject(proc, 25000);
            GetExitCodeProcess(proc, &exitCode);
            CloseHandle(proc);
        } else {
            exitCode = 0;
        }
        const std::lock_guard<std::mutex> postLock(*postMutex);
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        QMetaObject::invokeMethod(
            rawSelf,
            [rawSelf, exitCode, actionLabel, stopLocalHostFirst, hadLocalHost] {
                rawSelf->m_serviceActionBusy = false;
                if (exitCode == 0) {
                    rawSelf->m_serviceActionMessage = tr("%1完成").arg(actionLabel);
                } else {
                    rawSelf->m_serviceActionMessage = tr("%1未成功（退出码 %2）").arg(actionLabel).arg(exitCode);
                    if (stopLocalHostFirst && hadLocalHost && !rawSelf->m_serviceManaged && rawSelf->m_hostEnabled) {
                        rawSelf->startLocalHost();
                    }
                }
                emit rawSelf->serviceStateChanged();
                rawSelf->pollSystemServiceAsync();
            },
            Qt::QueuedConnection);
    }).detach();
}

void SessionLauncher::installAndStartService()
{
    QString cmd = QStringLiteral("service install --start");
    QString localData = qEnvironmentVariable("LOCALAPPDATA");
    if (localData.isEmpty()) {
        const QString userProfile = qEnvironmentVariable("USERPROFILE");
        if (!userProfile.isEmpty()) {
            localData = QDir(userProfile).filePath(QStringLiteral("AppData/Local"));
        }
    }
    if (!localData.isEmpty()) {
        const QString seedDir = QDir::toNativeSeparators(QDir(localData).filePath(QStringLiteral("playfast")));
        if (QDir(seedDir).exists() && !seedDir.contains(QLatin1Char('"'))) {
            cmd += QStringLiteral(" --seed-dir \"%1\"").arg(seedDir);
        }
    }
    runElevatedServiceCommand(cmd, tr("安装并启动 SYSTEM 服务"), true);
}

void SessionLauncher::startSystemService()
{
    runElevatedServiceCommand(QStringLiteral("service start"), tr("启动 SYSTEM 服务"), true);
}

void SessionLauncher::stopSystemService()
{
    runElevatedServiceCommand(QStringLiteral("service stop"), tr("停止 SYSTEM 服务"), false);
}

void SessionLauncher::uninstallSystemService()
{
    runElevatedServiceCommand(QStringLiteral("service uninstall"), tr("卸载 SYSTEM 服务"), false);
}

bool SessionLauncher::serviceOnboardingVisible() const
{
    if (!m_serviceInitialProbeDone || m_installedBuild || m_serviceManaged || m_serviceOnboardingDismissed
        || m_serviceOnboardingCompleted) {
        return false;
    }
    if (qEnvironmentVariableIntValue("PLAYFAST_NO_ONBOARDING") != 0) {
        return false;
    }
    return true;
}

void SessionLauncher::markServiceOnboardingCompleted()
{
    if (m_serviceOnboardingCompleted) {
        return;
    }
    m_serviceOnboardingCompleted = true;
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    settings.setValue(QStringLiteral("service/onboardingCompleted"), true);
}

void SessionLauncher::acceptServiceOnboarding()
{
    if (m_serviceInstallState == QStringLiteral("stopped")) {
        startSystemService();
    } else {
        installAndStartService();
    }
}

void SessionLauncher::dismissServiceOnboarding()
{
    if (m_serviceOnboardingDismissed) {
        return;
    }
    m_serviceOnboardingDismissed = true;
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    settings.setValue(QStringLiteral("service/onboardingDismissed"), true);
    emit serviceStateChanged();
}

void SessionLauncher::refreshServiceState()
{
    pollSystemServiceAsync();
}

void SessionLauncher::setWindowHiddenInTray(bool hidden)
{
    if (m_windowHiddenInTray == hidden) {
        return;
    }
    m_windowHiddenInTray = hidden;
    if (hidden) {
        m_remoteContextFocused = false;
    }
    updateServicePollInterval();
    if (!hidden) {
        pollSystemServiceAsync();
    }
    syncUnifiedAgentState();
}

#else

void SessionLauncher::installAndStartService() {}
void SessionLauncher::startSystemService() {}
void SessionLauncher::stopSystemService() {}
void SessionLauncher::uninstallSystemService() {}
bool SessionLauncher::serviceOnboardingVisible() const { return false; }
void SessionLauncher::markServiceOnboardingCompleted() {}
void SessionLauncher::acceptServiceOnboarding() {}
void SessionLauncher::dismissServiceOnboarding() {}
void SessionLauncher::refreshServiceState() {}
void SessionLauncher::setWindowHiddenInTray(bool hidden)
{
    if (m_windowHiddenInTray == hidden) {
        return;
    }
    m_windowHiddenInTray = hidden;
    if (hidden) {
        m_remoteContextFocused = false;
    }
    syncUnifiedAgentState();
}

#endif
