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

#if defined(PF_HAS_WIN_SERVICE)
#  include "service_ipc.h"
#endif

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#if !defined(_WIN32)
#  include <QHostAddress>
#  include <QNetworkInterface>
#endif
#include <QMetaObject>
#include <QPointer>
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

} // namespace

SessionLauncher::SessionLauncher(QObject *parent)
    : QObject(parent)
    , m_agent(new AgentController(this))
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
    m_hostPort = PF_DEFAULT_PORT;
    {
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        m_history.load(settings);
        if (!ServerSettings::load(settings, m_serverAddress, m_serverKey)) {
            QTimer::singleShot(0, this, [this] {
                emit identityError(tr("中转服务配置无效或密钥无法解密，请重新设置"));
            });
        }
        m_themeMode = normalizeThemeMode(settings.value(QStringLiteral("ui/themeMode")).toString());
        m_hostEnabled = settings.value(QStringLiteral("host/enabled"), true).toBool();
        m_allowRemoteInput = settings.value(QStringLiteral("host/allowRemoteInput"), true).toBool();
        m_shareAudio = settings.value(QStringLiteral("host/shareAudio"), true).toBool();
        m_shareClipboard = settings.value(QStringLiteral("host/shareClipboard"), true).toBool();
        m_localInputPreempt = settings.value(QStringLiteral("host/localInputPreempt"), false).toBool();
        m_grabSystemKeysByDefault = settings.value(QStringLiteral("remote/grabSystemKeys"), true).toBool();
        m_remoteSystemKeysGrabbed = m_grabSystemKeysByDefault;
        m_serviceOnboardingDismissed = settings.value(QStringLiteral("service/onboardingDismissed"), false).toBool();
        m_serviceOnboardingCompleted = settings.value(QStringLiteral("service/onboardingCompleted"), false).toBool();
    }
#if defined(PF_HAS_WIN_SERVICE)
    m_installedBuild = detectInstalledBuild();
#endif
    m_packages = new PackageManager(m_installedBuild, this);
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
            if (!m_serverAddress.isEmpty() && !snap.signaling_online) {
                // 同步本地保存的中转服务器配置到 SYSTEM 服务（若服务尚未配置或不一致）
                pf::svc::ServiceStatusSnapshot updated{};
                std::string sync_err;
                const QByteArray addrUtf8 = m_serverAddress.toUtf8();
                const QByteArray keyUtf8 = m_serverKey.toUtf8();
                if (pf::svc::ipc_set_server(pf::svc::kServicePipeNameW,
                                            std::string_view(addrUtf8.constData(), static_cast<size_t>(addrUtf8.size())),
                                            std::string_view(keyUtf8.constData(), static_cast<size_t>(keyUtf8.size())),
                                            updated, 2000, sync_err)) {
                    snap = updated;
                    m_signalingOnline = snap.signaling_online;
                }
            }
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
    });
}

SessionLauncher::~SessionLauncher()
{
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
    m_hostWindow = window;
    emit hostWindowChanged();
}

void SessionLauncher::setRemoteViewportVisible(bool visible)
{
    if (m_remoteViewportVisible == visible) {
        return;
    }
    m_remoteViewportVisible = visible;
    syncEmbeddedVisibility();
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

void SessionLauncher::toggleRemoteRelativeMouse()
{
    if (!m_hasActiveSession) {
        return;
    }
    sendEmbeddedCommand(QByteArrayLiteral("TOGGLE_REL_MOUSE\n"));
}

bool SessionLauncher::hasServerConfig() const
{
    return !m_serverAddress.isEmpty() || ServerSettings::hasBuiltin();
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
    if (telemetryChanged) {
        emit remoteTelemetryChanged();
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
    if (sessionControlsChanged) {
        emit remoteSessionChanged();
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

void SessionLauncher::clearActiveSessionState(bool emitClosed)
{
    if (m_agent) {
        m_agent->onRemoteDisconnected();
    }
#if defined(_WIN32)
    if (m_captureExcluded && m_hostWindow) {
        SetWindowDisplayAffinity(reinterpret_cast<HWND>(m_hostWindow->winId()), WDA_NONE);
    }
    m_captureExcluded = false;
#endif
    m_activeSessionProcess = nullptr;
    m_activeSessionUserClosed.reset();
    m_activeSessionEmbedded = false;
    m_activeSessionChildShown = false;
    const bool changed = m_hasActiveSession || m_remoteSessionConnected || m_remoteFrameReady || m_remoteMouseLocked
        || !m_remoteSessionTarget.isEmpty() || !m_remoteSessionLabel.isEmpty()
        || !m_remoteSessionPlatform.isEmpty()
        || !m_remoteSessionStatus.isEmpty() || !m_remoteSessionStats.isEmpty();
    const bool telemetryChanged = (m_remoteVideoWidth != 0 || m_remoteVideoHeight != 0
                                   || m_remoteLatencyMs >= 0.0 || m_remoteRttMs >= 0.0);
    const bool displaysChanged = (!m_remoteDisplays.isEmpty() || m_remoteActiveDisplayIndex != -1
                                  || m_remoteDisplayCount != 0 || m_remotePhysicalWidth != 0
                                  || m_remotePhysicalHeight != 0);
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
    if (formatChanged) {
        emit remoteFormatChanged();
    }
    if (connectionChanged) {
        emit remoteConnectionChanged();
    }
    if (changed) {
        emit remoteSessionChanged();
    }
    if (emitClosed) {
        emit remoteSessionClosed();
    }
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
    QString trimmedAddr = address;
    QString trimmedKey = key;
    if (!ServerSettings::normalize(trimmedAddr, trimmedKey)) {
        return tr("请检查服务器地址和密钥格式，pfk_ 后应为 32 位字母或数字");
    }
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    if (!ServerSettings::save(settings, trimmedAddr, trimmedKey)) {
        return tr("无法加密或保存服务器密钥，请检查当前用户的配置权限");
    }
    m_serverAddress = trimmedAddr;
    m_serverKey = trimmedKey;
    m_signalingOnline = false;
    emit serverConfigChanged();
    emit hostStatusChanged();
#if defined(PF_HAS_WIN_SERVICE)
    if (m_serviceManaged) {
        pf::svc::ServiceStatusSnapshot snap{};
        std::string err;
        const QByteArray addrUtf8 = m_serverAddress.toUtf8();
        const QByteArray keyUtf8 = m_serverKey.toUtf8();
        if (pf::svc::ipc_set_server(pf::svc::kServicePipeNameW,
                                    std::string_view(addrUtf8.constData(), static_cast<size_t>(addrUtf8.size())),
                                    std::string_view(keyUtf8.constData(), static_cast<size_t>(keyUtf8.size())),
                                    snap, 3000, err)) {
            if (m_signalingOnline != snap.signaling_online) {
                m_signalingOnline = snap.signaling_online;
                emit hostStatusChanged();
            }
        }
        pollSystemServiceAsync();
        return err.empty() ? QString() : tr("无法同步中转服务配置：%1").arg(QString::fromUtf8(err.c_str()));
    }
#endif
    if (m_hostEnabled && !m_serviceManaged) {
        restartLocalHost();
    }
    return {};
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
    const bool useCustomServer = !m_serverAddress.isEmpty();
    const bool useBuiltinServer = !useCustomServer && ServerSettings::hasBuiltin();
    if (useCustomServer) {
        args.push_back(QStringLiteral("--server"));
        args.push_back(m_serverAddress);
        args.push_back(QStringLiteral("--server-key-stdin"));
    } else if (useBuiltinServer) {
        args.push_back(QStringLiteral("--builtin-server"));
    }

    m_hostStdoutBuffer.clear();
    m_hostLastStderr.clear();
    setHostState(QStringLiteral("starting"));

    auto *process = new QProcess(this);
    m_hostProcess = process;
    process->setProgram(program);
    process->setArguments(args);
    process->setProcessChannelMode(QProcess::SeparateChannels);
    if (useCustomServer) {
        connect(process, &QProcess::started, this, [process, key = m_serverKey] {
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
    startSession(host.trimmed(), accessCode.trimmed().toUpper(), {});
}

void SessionLauncher::reconnectDevice(const QString &deviceId)
{
    const auto *device = m_history.find(deviceId);
    const QString code = device ? device->pairingCode() : QString();
    if (code.isEmpty()) {
        emit sessionError(deviceId, tr("请重新输入伙伴的配对码"));
        return;
    }
    const bool hasServer = !m_serverAddress.isEmpty() || ServerSettings::hasBuiltin();
    const auto route = m_history.resolveReconnectRoute(deviceId, hasServer);
    if (route.kind == pf::client::ReconnectRouteKind::DirectIp) {
        startSession(QString::fromStdString(route.target), code, QString::fromStdString(route.cert_fingerprint));
        return;
    }
    startSession(deviceId, code, device->fingerprint);
}

bool SessionLauncher::removeDevice(const QString &deviceId)
{
    if (!m_history.remove(deviceId))
        return false;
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
    if ((!directIp && !validId) || !DeviceHistory::validCode(code)) {
        emit sessionError(target,
                          directIp ? tr("请输入有效的 IP 地址和八位配对码")
                                   : tr("请输入有效的控制码和八位配对码"));
        return;
    }
    const bool useCustomServer = !m_serverAddress.isEmpty();
    const bool useBuiltinServer = !useCustomServer && ServerSettings::hasBuiltin();
    if (!directIp && !useCustomServer && !useBuiltinServer) {
        emit sessionError(target, tr("未配置信令服务器，无法通过控制码查找设备"));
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
        if (useCustomServer) {
            sessionArgs << QStringLiteral("--server") << m_serverAddress;
        } else {
            sessionArgs << QStringLiteral("--builtin-server");
        }
        if (useCustomServer)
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

    auto *process = new QProcess(this);
    m_sessionProcesses.push_back(process);
    process->setProgram(program);
    process->setArguments(sessionArgs);
    process->setProcessChannelMode(QProcess::ForwardedErrorChannel);

    const auto authenticated = std::make_shared<bool>(false);
    const auto userClosed = std::make_shared<bool>(false);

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

    const auto readEvents = [this, process, target, code, fingerprint, directIp, authenticated] {
        while (process->canReadLine()) {
            const QByteArray rawLine = process->readLine();
            const QByteArray trimmed = rawLine.trimmed();
            if (trimmed.isEmpty()) {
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
                        if (m_agent) {
                            m_agent->onRemoteConnected();
                        }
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
                m_captureExcluded = SetWindowDisplayAffinity(reinterpret_cast<HWND>(m_hostWindow->winId()),
                                                             WDA_EXCLUDEFROMCAPTURE) != FALSE;
                continue;
            }
#endif
            if (trimmed == "PF_FRAME_READY") {
                if (m_remoteConnectionSwitching) {
                    m_remoteConnectionSwitching = false;
                    m_remoteConnectionSwitchTarget = PF_CONN_NONE;
                    emit remoteConnectionChanged();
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
                emit openAgentRequested();
            } else if (trimmed == "PF_AI_TOGGLE_MIC") {
                if (m_agent) m_agent->toggleLive();
            } else if (trimmed == "PF_AI_MIC_ERROR") {
                if (m_agent) m_agent->onMicError();
            }
        }
    };
    connect(process, &QProcess::readyReadStandardOutput, this, readEvents);

    QByteArray credentials = code.toLatin1() + '\n';
    if (!directIp && useCustomServer)
        credentials += m_serverKey.toUtf8() + '\n';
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
             userClosed, ignoreSavedFormat, pathOverride,
             busyRetriesLeft](int exitCode, QProcess::ExitStatus status) {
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
                        emit sessionError(target, tr("会话进程异常退出"));
                    } else if (pathOverride != PathOverride::Default && !*authenticated) {
                        emit sessionError(target,
                                          pathOverride == PathOverride::ForceRelay
                                              ? tr("切换到 UDP 中继失败，请稍后重新连接")
                                              : tr("切回 P2P 直连失败，请稍后重新连接"));
                    } else if (exitCode == pf::session_exit::busy) {
                        emit sessionError(target, tr("对方设备正忙，请稍后再连接。无需重新配对。"));
                    } else if (exitCode == pf::session_exit::auth) {
                        if (pf::session_exit::clear_code(exitCode, directIp) && !fingerprint.isEmpty()
                            && m_history.invalidateCode(target, fingerprint, code)) {
                            QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
                            m_history.save(settings);
                        }
                        emit sessionError(target,
                                          directIp ? tr("认证失败，请确认伙伴的 IP 地址并重新输入当前的配对码")
                                                   : tr("认证失败，请确认控制码并重新输入伙伴的当前的配对码"));
                    } else if (exitCode != 0) {
                        emit sessionError(target,
                                          *authenticated
                                              ? tr("远程会话已断开")
                                              : (directIp ? tr("未能连接，请确认伙伴的 IP 地址、端口和配对码正确")
                                                          : tr("未能连接，请确认伙伴的在线、控制码和配对码正确")));
                    } else if (!*authenticated) {
                        emit sessionError(target, tr("连接已取消"));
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
                            // 首次切换至 SYSTEM 服务托管时，在后台轮询线程同步本机自定义中转服务器配置（不阻塞 UI 线程）。
                            if (!m_serverAddress.isEmpty() && !snap.signaling_online) {
                                {
                                    const std::lock_guard<std::mutex> lock(m_servicePollMutex);
                                    m_serviceSyncAddress = m_serverAddress.toUtf8();
                                    m_serviceSyncKey = m_serverKey.toUtf8();
                                    m_serviceServerSyncPending = true;
                                    m_servicePollRequested = true;
                                }
                                m_servicePollCv.notify_one();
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
    updateServicePollInterval();
    if (!hidden) {
        pollSystemServiceAsync();
    }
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
    m_windowHiddenInTray = hidden;
}

#endif
