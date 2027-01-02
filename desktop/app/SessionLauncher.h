#pragma once

#include "AgentController.h"
#include "DeviceHistory.h"
#include "LocalAgentBridge.h"
#include "PackageManager.h"
#include "ServerSettings.h"
#include "net/server_account_client.h"

#include <QList>
#include <QObject>
#include <QPointer>
#include <QQuickWindow>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

class QProcess;
class QTimer;

// 统一桌面主界面的控制器：
//   - Windows 上自动探测本机是否运行了 PlayfastService（NT AUTHORITY\SYSTEM 服务）：
//       * 若运行中：自动通过本地 Named Pipe 接管状态显示、开关控制、身份修改与断连（不再重复抢占 36880 端口）；
//       * 若未运行：自动拉起并托管当前用户态的 `playfast host` 子进程，启动即可被控；
//   - 支持普通权限经 UAC（ShellExecuteExW "runas"）一键安装/启动/停止/卸载 SYSTEM 服务；
//   - 为每个远端控制连接启动独立的会话进程，凭据通过 stdin 传送。
class SessionLauncher : public QObject
{
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QQuickWindow *hostWindow READ hostWindow WRITE setHostWindow NOTIFY hostWindowChanged)
    Q_PROPERTY(int activeSessions READ activeSessions NOTIFY activeSessionsChanged)
    Q_PROPERTY(bool hasActiveSession READ hasActiveSession NOTIFY remoteSessionChanged)
    Q_PROPERTY(bool remoteSessionConnected READ remoteSessionConnected NOTIFY remoteSessionChanged)
    Q_PROPERTY(bool remoteFrameReady READ remoteFrameReady NOTIFY remoteSessionChanged)
    Q_PROPERTY(QString remoteSessionTarget READ remoteSessionTarget NOTIFY remoteSessionChanged)
    Q_PROPERTY(QString remoteSessionLabel READ remoteSessionLabel NOTIFY remoteSessionChanged)
    Q_PROPERTY(QString remoteSessionPlatform READ remoteSessionPlatform NOTIFY remoteSessionChanged)
    Q_PROPERTY(QString remoteSessionStatus READ remoteSessionStatus NOTIFY remoteSessionChanged)
    Q_PROPERTY(QString connectionStage READ connectionStage NOTIFY remoteSessionChanged)
    Q_PROPERTY(QString remoteSessionStats READ remoteSessionStats NOTIFY remoteSessionChanged)
    Q_PROPERTY(bool remoteInputBlocked READ remoteInputBlocked NOTIFY remoteInputBlockChanged)
    Q_PROPERTY(int remoteInputBlockReason READ remoteInputBlockReason NOTIFY remoteInputBlockChanged)
    Q_PROPERTY(int remoteInputBlockRemainingMs READ remoteInputBlockRemainingMs NOTIFY remoteInputBlockChanged)
    Q_PROPERTY(QString remoteInputBlockText READ remoteInputBlockText NOTIFY remoteInputBlockChanged)
    Q_PROPERTY(QString remoteSessionNotice READ remoteSessionNotice NOTIFY remoteSessionNoticeChanged)
    Q_PROPERTY(QString remoteNetworkNotice READ remoteNetworkNotice NOTIFY remoteNetworkNoticeChanged)
    Q_PROPERTY(QString lastSessionErrorDeviceId READ lastSessionErrorDeviceId NOTIFY lastSessionErrorChanged)
    Q_PROPERTY(QString lastSessionErrorCategory READ lastSessionErrorCategory NOTIFY lastSessionErrorChanged)
    Q_PROPERTY(QString lastSessionErrorMessage READ lastSessionErrorMessage NOTIFY lastSessionErrorChanged)
    Q_PROPERTY(QString pairExpiredDeviceId READ pairExpiredDeviceId NOTIFY pairExpiredChanged)
    Q_PROPERTY(QString lastDisconnectDeviceId READ lastDisconnectDeviceId NOTIFY lastDisconnectChanged)
    Q_PROPERTY(QString lastDisconnectReason READ lastDisconnectReason NOTIFY lastDisconnectChanged)
    Q_PROPERTY(bool remoteViewportVisible READ remoteViewportVisible WRITE setRemoteViewportVisible NOTIFY remoteSessionChanged)
    Q_PROPERTY(bool remoteMouseLocked READ remoteMouseLocked NOTIFY remoteSessionChanged)
    Q_PROPERTY(bool remoteAudioActive READ remoteAudioActive NOTIFY remoteSessionChanged)
    Q_PROPERTY(bool remoteAudioMuted READ remoteAudioMuted NOTIFY remoteSessionChanged)
    Q_PROPERTY(bool remoteSystemKeysGrabbed READ remoteSystemKeysGrabbed NOTIFY remoteSessionChanged)
    Q_PROPERTY(bool remotePrivacySupported READ remotePrivacySupported NOTIFY remoteSessionChanged)
    Q_PROPERTY(bool remotePrivacyEnabled READ remotePrivacyEnabled NOTIFY remoteSessionChanged)
    Q_PROPERTY(bool remoteTransferActive READ remoteTransferActive NOTIFY remoteTransferChanged)
    Q_PROPERTY(int remoteTransferProgressPermille READ remoteTransferProgressPermille NOTIFY remoteTransferChanged)
    Q_PROPERTY(int remoteTransferFilesDone READ remoteTransferFilesDone NOTIFY remoteTransferChanged)
    Q_PROPERTY(int remoteTransferFilesTotal READ remoteTransferFilesTotal NOTIFY remoteTransferChanged)
    Q_PROPERTY(QString remoteTransferStatusText READ remoteTransferStatusText NOTIFY remoteTransferChanged)
    Q_PROPERTY(int remoteVideoWidth READ remoteVideoWidth NOTIFY remoteTelemetryChanged)
    Q_PROPERTY(int remoteVideoHeight READ remoteVideoHeight NOTIFY remoteTelemetryChanged)
    Q_PROPERTY(int remotePhysicalWidth READ remotePhysicalWidth NOTIFY remoteDisplaysChanged)
    Q_PROPERTY(int remotePhysicalHeight READ remotePhysicalHeight NOTIFY remoteDisplaysChanged)
    Q_PROPERTY(QString remoteResolutionText READ remoteResolutionText NOTIFY remoteTelemetryChanged)
    Q_PROPERTY(QString remoteResolutionMode READ remoteResolutionMode NOTIFY remoteStreamConfigChanged)
    Q_PROPERTY(QString remoteBitrateMode READ remoteBitrateMode NOTIFY remoteStreamConfigChanged)
    Q_PROPERTY(int remoteBitrateKbps READ remoteBitrateKbps NOTIFY remoteStreamConfigChanged)
    Q_PROPERTY(int remoteTargetBitrateKbps READ remoteTargetBitrateKbps NOTIFY remoteTelemetryChanged)
    Q_PROPERTY(int remoteRxBitrateKbps READ remoteRxBitrateKbps NOTIFY remoteTelemetryChanged)
    Q_PROPERTY(QVariantList remoteDisplayModes READ remoteDisplayModes NOTIFY remoteDisplayModesChanged)
    Q_PROPERTY(bool remoteDisplayModeModified READ remoteDisplayModeModified NOTIFY remoteDisplayModesChanged)
    Q_PROPERTY(int remoteOriginalPhysicalWidth READ remoteOriginalPhysicalWidth NOTIFY remoteDisplayModesChanged)
    Q_PROPERTY(int remoteOriginalPhysicalHeight READ remoteOriginalPhysicalHeight NOTIFY remoteDisplayModesChanged)
    Q_PROPERTY(bool remoteLocked READ remoteLocked NOTIFY remoteUnlockChanged)
    Q_PROPERTY(bool remoteCanUnlock READ remoteCanUnlock NOTIFY remoteUnlockChanged)
    Q_PROPERTY(bool remoteHasUnlockSecret READ remoteHasUnlockSecret NOTIFY remoteUnlockChanged)
    Q_PROPERTY(bool remoteAutoUnlockEnabled READ remoteAutoUnlockEnabled NOTIFY remoteUnlockChanged)
    Q_PROPERTY(QString remoteUnlockKind READ remoteUnlockKind NOTIFY remoteUnlockChanged)
    Q_PROPERTY(bool remoteUnlockBusy READ remoteUnlockBusy NOTIFY remoteUnlockChanged)
    Q_PROPERTY(QString remoteUnlockStatusText READ remoteUnlockStatusText NOTIFY remoteUnlockChanged)
    Q_PROPERTY(bool remoteUnlockError READ remoteUnlockError NOTIFY remoteUnlockChanged)
    Q_PROPERTY(QString remoteSessionDeviceId READ remoteSessionDeviceId NOTIFY remoteSessionChanged)
    Q_PROPERTY(int localScreenPhysicalWidth READ localScreenPhysicalWidth NOTIFY hostWindowChanged)
    Q_PROPERTY(int localScreenPhysicalHeight READ localScreenPhysicalHeight NOTIFY hostWindowChanged)
    Q_PROPERTY(double remoteLatencyMs READ remoteLatencyMs NOTIFY remoteTelemetryChanged)
    Q_PROPERTY(double remoteRttMs READ remoteRttMs NOTIFY remoteTelemetryChanged)
    Q_PROPERTY(QString remoteLatencyText READ remoteLatencyText NOTIFY remoteTelemetryChanged)
    Q_PROPERTY(QVariantList remoteDisplays READ remoteDisplays NOTIFY remoteDisplaysChanged)
    Q_PROPERTY(int remoteActiveDisplayIndex READ remoteActiveDisplayIndex NOTIFY remoteDisplaysChanged)
    Q_PROPERTY(int remoteDisplayCount READ remoteDisplayCount NOTIFY remoteDisplaysChanged)
    Q_PROPERTY(QString remoteActiveDisplayLabel READ remoteActiveDisplayLabel NOTIFY remoteDisplaysChanged)
    Q_PROPERTY(int remoteActiveCodec READ remoteActiveCodec NOTIFY remoteFormatChanged)
    Q_PROPERTY(bool remoteActiveChroma444 READ remoteActiveChroma444 NOTIFY remoteFormatChanged)
    Q_PROPERTY(bool remoteCurrentCodecSupports444 READ remoteCurrentCodecSupports444 NOTIFY remoteFormatChanged)
    Q_PROPERTY(bool remoteCurrentCodecSupports420 READ remoteCurrentCodecSupports420 NOTIFY remoteFormatChanged)
    Q_PROPERTY(QString remoteActiveFormatLabel READ remoteActiveFormatLabel NOTIFY remoteFormatChanged)
    Q_PROPERTY(quint32 remoteCommonFormatMask READ remoteCommonFormatMask NOTIFY remoteFormatChanged)
    Q_PROPERTY(QVariantList remoteAvailableFormats READ remoteAvailableFormats NOTIFY remoteFormatChanged)
    // 当前远程会话数据通路：0 = 未知/连接中，1 = 直连（LAN/P2P），2 = 4 字节 UDP 中继
    Q_PROPERTY(int remoteConnectionMode READ remoteConnectionMode NOTIFY remoteConnectionChanged)
    Q_PROPERTY(bool remoteConnectionDirectIp READ remoteConnectionDirectIp NOTIFY remoteConnectionChanged)
    Q_PROPERTY(bool remoteCanForceRelay READ remoteCanForceRelay NOTIFY remoteConnectionChanged)
    Q_PROPERTY(bool remoteCanRestoreDirect READ remoteCanRestoreDirect NOTIFY remoteConnectionChanged)
    Q_PROPERTY(bool remoteConnectionSwitching READ remoteConnectionSwitching NOTIFY remoteConnectionChanged)
    Q_PROPERTY(int remoteConnectionSwitchTarget READ remoteConnectionSwitchTarget NOTIFY remoteConnectionChanged)
    Q_PROPERTY(QString coreVersion READ coreVersion CONSTANT)
    Q_PROPERTY(QString qtVersion READ qtVersion CONSTANT)
    Q_PROPERTY(bool updateCheckBusy READ updateCheckBusy NOTIFY updateCheckChanged)
    Q_PROPERTY(QString updateCheckStatus READ updateCheckStatus NOTIFY updateCheckChanged)
    Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY updateCheckChanged)
    Q_PROPERTY(bool updateDownloading READ updateDownloading NOTIFY updateCheckChanged)
    Q_PROPERTY(bool updateError READ updateError NOTIFY updateCheckChanged)
    Q_PROPERTY(double updateProgress READ updateProgress NOTIFY updateCheckChanged)
    Q_PROPERTY(QString updateAvailableVersion READ updateAvailableVersion NOTIFY updateCheckChanged)
    Q_PROPERTY(QString localDeviceName READ localDeviceName CONSTANT)
    Q_PROPERTY(QVariantList recentDevices READ recentDevices NOTIFY recentDevicesChanged)
    Q_PROPERTY(QString deviceSearchQuery READ deviceSearchQuery WRITE setDeviceSearchQuery NOTIFY deviceSearchQueryChanged)
    Q_PROPERTY(QVariantList filteredAccountDevices READ filteredAccountDevices NOTIFY filteredDevicesChanged)
    Q_PROPERTY(QVariantList filteredRecentDevices READ filteredRecentDevices NOTIFY filteredDevicesChanged)
    Q_PROPERTY(QString localDeviceId READ localDeviceId NOTIFY identityChanged)
    Q_PROPERTY(QString localAccessCode READ localAccessCode NOTIFY identityChanged)
    Q_PROPERTY(QString localCertFingerprint READ localCertFingerprint NOTIFY identityChanged)

    Q_PROPERTY(QStringList localAddresses READ localAddresses NOTIFY localAddressesChanged)
    Q_PROPERTY(QString primaryAddress READ primaryAddress NOTIFY localAddressesChanged)

    Q_PROPERTY(bool hostEnabled READ hostEnabled WRITE setHostEnabled NOTIFY hostConfigChanged)
    Q_PROPERTY(bool allowRemoteInput READ allowRemoteInput WRITE setAllowRemoteInput NOTIFY hostConfigChanged)
    Q_PROPERTY(bool shareAudio READ shareAudio WRITE setShareAudio NOTIFY hostConfigChanged)
    Q_PROPERTY(bool shareClipboard READ shareClipboard WRITE setShareClipboard NOTIFY hostConfigChanged)
    Q_PROPERTY(bool localInputPreempt READ localInputPreempt WRITE setLocalInputPreempt NOTIFY hostConfigChanged)
    Q_PROPERTY(bool grabSystemKeysByDefault READ grabSystemKeysByDefault WRITE setGrabSystemKeysByDefault NOTIFY sessionOptionsChanged)
    Q_PROPERTY(QString defaultResolutionMode READ defaultResolutionMode WRITE setDefaultResolutionMode NOTIFY sessionOptionsChanged)
    Q_PROPERTY(QString defaultBitrateMode READ defaultBitrateMode WRITE setDefaultBitrateMode NOTIFY sessionOptionsChanged)
    Q_PROPERTY(int defaultBitrateKbps READ defaultBitrateKbps WRITE setDefaultBitrateKbps NOTIFY sessionOptionsChanged)
    Q_PROPERTY(bool preferChroma444 READ preferChroma444 WRITE setPreferChroma444 NOTIFY sessionOptionsChanged)
    Q_PROPERTY(bool forceRelay READ forceRelay WRITE setForceRelay NOTIFY sessionOptionsChanged)
    Q_PROPERTY(QString serverAddress READ serverAddress NOTIFY serverConfigChanged)
    Q_PROPERTY(QString serverKey READ serverKey NOTIFY serverConfigChanged)
    Q_PROPERTY(bool hasServerConfig READ hasServerConfig NOTIFY serverConfigChanged)
    Q_PROPERTY(bool serverLoggedIn READ serverLoggedIn NOTIFY serverConfigChanged)
    Q_PROPERTY(QString serverUsername READ serverUsername NOTIFY serverConfigChanged)
    Q_PROPERTY(QString serverRole READ serverRole NOTIFY serverConfigChanged)
    Q_PROPERTY(bool serverAuthBusy READ serverAuthBusy NOTIFY serverConfigChanged)
    Q_PROPERTY(QString serverAuthError READ serverAuthError NOTIFY serverConfigChanged)
    Q_PROPERTY(QString probedServerRegMode READ probedServerRegMode NOTIFY serverProbeChanged)
    Q_PROPERTY(QString probedServerAddress READ probedServerAddress NOTIFY serverProbeChanged)
    Q_PROPERTY(bool probedEmailVerify READ probedEmailVerify NOTIFY serverProbeChanged)
    Q_PROPERTY(QString serverProbeError READ serverProbeError NOTIFY serverProbeChanged)
    Q_PROPERTY(bool serverProbeBusy READ serverProbeBusy NOTIFY serverProbeChanged)
    Q_PROPERTY(bool emailCodeSending READ emailCodeSending NOTIFY emailCodeStateChanged)
    Q_PROPERTY(int emailCodeCooldown READ emailCodeCooldown NOTIFY emailCodeStateChanged)
    Q_PROPERTY(QString emailCodeNotice READ emailCodeNotice NOTIFY emailCodeStateChanged)
    Q_PROPERTY(int accountOnlineDeviceCount READ accountOnlineDeviceCount NOTIFY recentDevicesChanged)
    Q_PROPERTY(int accountTotalDeviceCount READ accountTotalDeviceCount NOTIFY recentDevicesChanged)
    Q_PROPERTY(QString themeMode READ themeMode WRITE setThemeMode NOTIFY themeModeChanged)
    Q_PROPERTY(bool signalingOnline READ signalingOnline NOTIFY hostStatusChanged)
    Q_PROPERTY(QString relayStatus READ relayStatus NOTIFY relayStatusChanged)
    Q_PROPERTY(bool relayUnavailable READ relayUnavailable NOTIFY relayStatusChanged)

    Q_PROPERTY(QString hostState READ hostState NOTIFY hostStatusChanged)
    Q_PROPERTY(int hostPort READ hostPort NOTIFY hostStatusChanged)
    Q_PROPERTY(QString hostPeer READ hostPeer NOTIFY hostStatusChanged)
    Q_PROPERTY(QString hostStreamSummary READ hostStreamSummary NOTIFY hostStatusChanged)
    Q_PROPERTY(QString hostError READ hostError NOTIFY hostStatusChanged)

    Q_PROPERTY(bool serviceSupported READ serviceSupported CONSTANT)
    Q_PROPERTY(bool installedBuild READ installedBuild CONSTANT)
    Q_PROPERTY(bool serviceManaged READ serviceManaged NOTIFY serviceStateChanged)
    Q_PROPERTY(QString serviceInstallState READ serviceInstallState NOTIFY serviceStateChanged)
    Q_PROPERTY(QString hostDesktopName READ hostDesktopName NOTIFY hostStatusChanged)
    Q_PROPERTY(bool serviceActionBusy READ serviceActionBusy NOTIFY serviceStateChanged)
    Q_PROPERTY(QString serviceActionMessage READ serviceActionMessage NOTIFY serviceStateChanged)
    Q_PROPERTY(bool serviceOnboardingVisible READ serviceOnboardingVisible NOTIFY serviceStateChanged)
    Q_PROPERTY(bool agentSupported READ agentSupported CONSTANT)
    Q_PROPERTY(QObject *agent READ agent NOTIFY activeAgentChanged)
    Q_PROPERTY(QObject *localAgent READ localAgent CONSTANT)
    Q_PROPERTY(bool agentBarEnabled READ agentBarEnabled WRITE setAgentBarEnabled NOTIFY activeAgentChanged)
    Q_PROPERTY(bool agentBarShouldShow READ agentBarShouldShow NOTIFY activeAgentChanged)
    Q_PROPERTY(bool agentSuppressedByRemoteControl READ agentSuppressedByRemoteControl NOTIFY activeAgentChanged)
    Q_PROPERTY(bool agentInRemoteMode READ agentInRemoteMode NOTIFY activeAgentChanged)
    Q_PROPERTY(QString activeAgentTargetLabel READ activeAgentTargetLabel NOTIFY activeAgentChanged)
    Q_PROPERTY(QRect localAgentOverlayRect READ localAgentOverlayRect NOTIFY localAgentOverlayRectChanged)
    Q_PROPERTY(QString agentHotkeyLabel READ agentHotkeyLabel CONSTANT)
    Q_PROPERTY(bool agentBarHasCustomPos READ agentBarHasCustomPos NOTIFY agentBarPosChanged)
    Q_PROPERTY(int agentBarPosX READ agentBarPosX NOTIFY agentBarPosChanged)
    Q_PROPERTY(int agentBarPosY READ agentBarPosY NOTIFY agentBarPosChanged)
    Q_PROPERTY(bool agentBarCompactOrb READ agentBarCompactOrb WRITE setAgentBarCompactOrb NOTIFY agentBarPosChanged)
    Q_PROPERTY(QObject *packages READ packages CONSTANT)

public:
    explicit SessionLauncher(QObject *parent = nullptr);
    ~SessionLauncher() override;

    QQuickWindow *hostWindow() const { return m_hostWindow; }
    void setHostWindow(QQuickWindow *window);

    int activeSessions() const { return m_activeSessions; }
    bool hasActiveSession() const { return m_hasActiveSession; }
    bool remoteSessionConnected() const { return m_remoteSessionConnected; }
    bool remoteFrameReady() const { return m_remoteFrameReady; }
    QString remoteSessionTarget() const { return m_remoteSessionTarget; }
    QString remoteSessionLabel() const { return m_remoteSessionLabel; }
    QString remoteSessionPlatform() const { return m_remoteSessionPlatform; }
    QString remoteSessionStatus() const { return m_remoteSessionStatus; }
    QString connectionStage() const;
    QString remoteSessionStats() const { return m_remoteSessionStats; }
    bool remoteInputBlocked() const { return m_remoteInputBlocked; }
    int remoteInputBlockReason() const { return m_remoteInputBlockReason; }
    int remoteInputBlockRemainingMs() const { return m_remoteInputBlockRemainingMs; }
    QString remoteInputBlockText() const { return m_remoteInputBlockText; }
    QString remoteSessionNotice() const { return m_remoteSessionNotice; }
    QString remoteNetworkNotice() const { return m_remoteNetworkNotice; }
    QString lastSessionErrorDeviceId() const { return m_lastSessionErrorDeviceId; }
    QString lastSessionErrorCategory() const { return m_lastSessionErrorCategory; }
    QString lastSessionErrorMessage() const { return m_lastSessionErrorMessage; }
    QString pairExpiredDeviceId() const { return m_pairExpiredDeviceId; }
    QString lastDisconnectDeviceId() const { return m_lastDisconnectDeviceId; }
    QString lastDisconnectReason() const { return m_lastDisconnectReason; }
    bool remoteViewportVisible() const { return m_remoteViewportVisible; }
    void setRemoteViewportVisible(bool visible);
    bool remoteMouseLocked() const { return m_remoteMouseLocked; }
    bool remoteAudioActive() const { return m_remoteAudioActive; }
    bool remoteAudioMuted() const { return m_remoteAudioMuted; }
    bool remoteSystemKeysGrabbed() const { return m_remoteSystemKeysGrabbed; }
    bool remotePrivacySupported() const { return m_remotePrivacySupported; }
    bool remotePrivacyEnabled() const { return m_remotePrivacyEnabled; }
    bool remoteTransferActive() const { return m_remoteTransferActive; }
    int remoteTransferProgressPermille() const { return m_remoteTransferProgressPermille; }
    int remoteTransferFilesDone() const { return m_remoteTransferFilesDone; }
    int remoteTransferFilesTotal() const { return m_remoteTransferFilesTotal; }
    QString remoteTransferStatusText() const { return m_remoteTransferStatusText; }
    int remoteVideoWidth() const { return m_remoteVideoWidth; }
    int remoteVideoHeight() const { return m_remoteVideoHeight; }
    int remotePhysicalWidth() const { return m_remotePhysicalWidth > 0 ? m_remotePhysicalWidth : m_remoteVideoWidth; }
    int remotePhysicalHeight() const
    {
        return m_remotePhysicalHeight > 0 ? m_remotePhysicalHeight : m_remoteVideoHeight;
    }
    QString remoteResolutionText() const;
    QString remoteResolutionMode() const { return m_remoteResolutionMode; }
    QString remoteBitrateMode() const { return m_remoteBitrateMode; }
    int remoteBitrateKbps() const { return m_remoteBitrateKbps; }
    int remoteTargetBitrateKbps() const { return m_remoteTargetBitrateKbps; }
    int remoteRxBitrateKbps() const { return m_remoteRxBitrateKbps; }
    QVariantList remoteDisplayModes() const { return m_remoteDisplayModes; }
    bool remoteDisplayModeModified() const { return m_remoteDisplayModeModified; }
    int remoteOriginalPhysicalWidth() const { return m_remoteOriginalPhysicalWidth; }
    int remoteOriginalPhysicalHeight() const { return m_remoteOriginalPhysicalHeight; }
    bool remoteLocked() const { return m_remoteLocked; }
    bool remoteCanUnlock() const { return m_remoteCanUnlock; }
    bool remoteHasUnlockSecret() const;
    bool remoteAutoUnlockEnabled() const;
    QString remoteUnlockKind() const;
    bool remoteUnlockBusy() const { return m_remoteUnlockBusy; }
    QString remoteUnlockStatusText() const { return m_remoteUnlockStatusText; }
    bool remoteUnlockError() const { return m_remoteUnlockError; }
    QString remoteSessionDeviceId() const { return m_remoteSessionDeviceId; }
    int localScreenPhysicalWidth() const;
    int localScreenPhysicalHeight() const;
    double remoteLatencyMs() const { return m_remoteLatencyMs; }
    double remoteRttMs() const { return m_remoteRttMs; }
    QString remoteLatencyText() const;
    QVariantList remoteDisplays() const { return m_remoteDisplays; }
    int remoteActiveDisplayIndex() const { return m_remoteActiveDisplayIndex; }
    int remoteDisplayCount() const { return m_remoteDisplayCount; }
    QString remoteActiveDisplayLabel() const;
    int remoteActiveCodec() const { return m_remoteActiveCodec; }
    bool remoteActiveChroma444() const { return m_remoteActiveChroma444; }
    bool remoteCurrentCodecSupports444() const;
    bool remoteCurrentCodecSupports420() const;
    QString remoteActiveFormatLabel() const;
    quint32 remoteCommonFormatMask() const { return m_remoteCommonFormatMask; }
    QVariantList remoteAvailableFormats() const { return m_remoteAvailableFormats; }
    int remoteConnectionMode() const { return m_remoteConnectionMode; }
    bool remoteConnectionDirectIp() const { return m_hasActiveSession && m_remoteSessionDirectIp; }
    bool remoteCanForceRelay() const;
    bool remoteCanRestoreDirect() const;
    bool remoteConnectionSwitching() const { return m_remoteConnectionSwitching; }
    int remoteConnectionSwitchTarget() const { return m_remoteConnectionSwitchTarget; }
    QString coreVersion() const;
    QString qtVersion() const;
    bool updateCheckBusy() const;
    QString updateCheckStatus() const;
    bool updateAvailable() const;
    bool updateDownloading() const;
    bool updateError() const;
    double updateProgress() const;
    QString updateAvailableVersion() const;
    QString localDeviceName() const;
    QVariantList recentDevices() const;
    QString deviceSearchQuery() const { return m_deviceSearchQuery; }
    void setDeviceSearchQuery(const QString &query);
    QVariantList filteredAccountDevices() const;
    QVariantList filteredRecentDevices() const;
    QString localDeviceId() const { return m_localDeviceId; }
    QString localAccessCode() const { return m_localAccessCode; }
    QString localCertFingerprint() const { return m_localCertFingerprint; }

    QStringList localAddresses() const { return m_localAddresses; }
    QString primaryAddress() const { return m_localAddresses.isEmpty() ? QString() : m_localAddresses.first(); }

    bool hostEnabled() const { return m_hostEnabled; }
    void setHostEnabled(bool enabled);

    bool allowRemoteInput() const { return m_allowRemoteInput; }
    void setAllowRemoteInput(bool allow);

    bool shareAudio() const { return m_shareAudio; }
    void setShareAudio(bool share);

    bool shareClipboard() const { return m_shareClipboard; }
    void setShareClipboard(bool share);

    bool localInputPreempt() const { return m_localInputPreempt; }
    void setLocalInputPreempt(bool preempt);

    bool grabSystemKeysByDefault() const { return m_grabSystemKeysByDefault; }
    void setGrabSystemKeysByDefault(bool grab);

    QString defaultResolutionMode() const { return m_defaultResolutionMode; }
    void setDefaultResolutionMode(const QString &mode);

    QString defaultBitrateMode() const { return m_defaultBitrateMode; }
    void setDefaultBitrateMode(const QString &mode);

    int defaultBitrateKbps() const { return m_defaultBitrateKbps; }
    void setDefaultBitrateKbps(int kbps);

    bool preferChroma444() const { return m_preferChroma444; }
    void setPreferChroma444(bool prefer);

    bool forceRelay() const { return m_forceRelay; }
    void setForceRelay(bool force);

    QString serverAddress() const;
    QString serverKey() const { return QString(); }
    bool hasServerConfig() const;
    bool serverLoggedIn() const { return m_account.isLoggedIn(); }
    QString serverUsername() const { return m_account.username; }
    QString serverRole() const { return m_account.role; }
    bool serverAuthBusy() const { return m_serverAuthBusy; }
    QString serverAuthError() const { return m_serverAuthError; }
    QString probedServerRegMode() const { return m_probedServerRegMode; }
    QString probedServerAddress() const { return m_probedServerAddress; }
    bool probedEmailVerify() const { return m_probedEmailVerify; }
    QString serverProbeError() const { return m_serverProbeError; }
    bool serverProbeBusy() const { return m_serverProbeBusy; }
    bool emailCodeSending() const { return m_emailCodeSending; }
    int emailCodeCooldown() const { return m_emailCodeCooldown; }
    QString emailCodeNotice() const { return m_emailCodeNotice; }
    int accountOnlineDeviceCount() const;
    int accountTotalDeviceCount() const;
    QString themeMode() const { return m_themeMode; }
    void setThemeMode(const QString &mode);
    bool signalingOnline() const { return m_signalingOnline; }
    QString relayStatus() const;
    bool relayUnavailable() const;

    QString hostState() const { return m_hostState; }
    int hostPort() const { return m_hostPort; }
    QString hostPeer() const { return m_hostPeer; }
    QString hostStreamSummary() const { return m_hostStreamSummary; }
    QString hostError() const { return m_hostError; }

    bool serviceSupported() const;
    bool installedBuild() const { return m_installedBuild; }
    bool serviceManaged() const { return m_serviceManaged; }
    QString serviceInstallState() const { return m_serviceInstallState; }
    QString hostDesktopName() const { return m_hostDesktopName; }
    bool serviceActionBusy() const { return m_serviceActionBusy; }
    QString serviceActionMessage() const { return m_serviceActionMessage; }
    bool serviceOnboardingVisible() const;
    bool agentSupported() const;
    QObject *agent() const;
    QObject *localAgent() const { return reinterpret_cast<QObject *>(m_localAgent); }
    bool agentBarEnabled() const { return m_agentBarEnabled; }
    Q_INVOKABLE void setAgentBarEnabled(bool enabled);
    bool agentBarShouldShow() const;
    bool agentSuppressedByRemoteControl() const;
    bool agentInRemoteMode() const;
    QString activeAgentTargetLabel() const;
    QRect localAgentOverlayRect() const;
    QString agentHotkeyLabel() const { return QStringLiteral("Ctrl+Alt+Space"); }
    bool agentBarHasCustomPos() const { return m_agentBarHasCustomPos; }
    int agentBarPosX() const { return m_agentBarPosX; }
    int agentBarPosY() const { return m_agentBarPosY; }
    bool agentBarCompactOrb() const { return m_agentBarCompactOrb; }
    Q_INVOKABLE void setAgentBarCompactOrb(bool compact);
    QObject *packages() const { return m_packages; }

    Q_INVOKABLE void connectTo(const QString &host, const QString &accessCode);
    Q_INVOKABLE void reconnectDevice(const QString &deviceId);
    Q_INVOKABLE bool removeDevice(const QString &deviceId);
    Q_INVOKABLE bool deviceMatchesQuery(const QString &deviceId, const QString &hostName, const QString &query) const;
    Q_INVOKABLE void clearLastSessionError();
    Q_INVOKABLE void dismissPairExpired();
    Q_INVOKABLE void updateDevicePairingCodeAndReconnect(const QString &deviceId, const QString &newCode);
    Q_INVOKABLE void clearLastDisconnect();
    Q_INVOKABLE void clearRemoteSessionNotice();
    Q_INVOKABLE void updateRemoteViewportRect(qreal x, qreal y, qreal width, qreal height);
    Q_INVOKABLE void focusRemoteSession();
    Q_INVOKABLE void closeRemoteSession();
    Q_INVOKABLE void selectRemoteDisplay(int displayIndex);
    Q_INVOKABLE void selectRemoteFormat(int codec, bool chroma444);
    Q_INVOKABLE void setRemoteResolutionMode(const QString &mode);
    Q_INVOKABLE void setRemoteDisplayMode(int width, int height, int refreshHz = 0);
    Q_INVOKABLE void restoreRemoteDisplayMode();
    Q_INVOKABLE void setRemoteBitrate(int bitrateKbps, bool fixedMode);
    Q_INVOKABLE bool saveDeviceUnlockCredential(const QString &deviceId, const QString &plainSecret,
                                                const QString &unlockKind, bool autoUnlock);
    Q_INVOKABLE bool clearDeviceUnlockCredential(const QString &deviceId);
    Q_INVOKABLE void unlockRemoteNow(bool sendSas = false);
    Q_INVOKABLE bool unlockRemoteWithSecret(const QString &plainSecret, const QString &unlockKind,
                                            bool saveToDevice, bool autoUnlock, bool sendSas = false);
    Q_INVOKABLE void sendRemoteCtrlAltDel();
    // 当前为 P2P 直连时，断开并以 --force-relay 重新连接同一设备（仅对本次会话生效，不修改全局设置）。
    Q_INVOKABLE void forceRemoteRelay();
    // 仅当本次会话是从 P2P 直连切到中继时，允许断开并切回 P2P 直连。
    Q_INVOKABLE void restoreRemoteDirect();
    Q_INVOKABLE void setRemoteAudioMuted(bool muted);
    Q_INVOKABLE void toggleRemoteAudioMute();
    Q_INVOKABLE void setRemoteSystemKeysGrabbed(bool grabbed);
    Q_INVOKABLE void toggleRemoteSystemKeysGrab();
    Q_INVOKABLE void setRemotePrivacyScreen(bool enabled);
    Q_INVOKABLE void toggleRemotePrivacyScreen();
    Q_INVOKABLE void sendRemoteDroppedUrls(const QList<QUrl> &urls);
    Q_INVOKABLE void toggleRemoteRelativeMouse();
    Q_INVOKABLE void resizeWindowToRemoteOneToOne(qreal topChromeHeight, qreal sideInset, qreal bottomInset);
    Q_INVOKABLE bool updatePairingCode(const QString &code);
    Q_INVOKABLE bool rotatePairingCode();
    Q_INVOKABLE bool saveLocalIdentity(const QString &deviceId, const QString &accessCode);
    Q_INVOKABLE QString saveServerConfig(const QString &address, const QString &key = QString());
    Q_INVOKABLE void loginServerAccount(const QString &serverInput, const QString &username, const QString &password);
    Q_INVOKABLE void registerServerAccount(const QString &serverInput, const QString &username,
                                           const QString &password, const QString &inviteCode,
                                           const QString &emailCode = QString());
    Q_INVOKABLE void sendServerEmailCode(const QString &serverInput, const QString &email,
                                         const QString &inviteCode = QString());
    Q_INVOKABLE void logoutServerAccount();
    Q_INVOKABLE void deleteServerAccount(const QString &currentPassword);
    Q_INVOKABLE void refreshAccountDevices();
    Q_INVOKABLE void probeServerPublicInfo(const QString &serverInput);
    Q_INVOKABLE void clearServerAuthError();
    Q_INVOKABLE QString serverWebPortalUrl(const QString &serverInput = QString()) const;
    Q_INVOKABLE void openServerWebPortal(const QString &serverInput = QString()) const;
    Q_INVOKABLE QVariantMap parseServerBundle(const QString &rawInput) const;
    Q_INVOKABLE void refreshLocalAddresses();
    Q_INVOKABLE void restartLocalHost();
    Q_INVOKABLE void disconnectCurrentPeer();
    Q_INVOKABLE void copyText(const QString &text) const;
    Q_INVOKABLE void checkForUpdates();
    Q_INVOKABLE void startUpdate();
    Q_INVOKABLE void cancelUpdate();
    Q_INVOKABLE void openExternalUrl(const QString &url) const;

    // Windows SYSTEM 服务管理（普通权限自动触发 UAC 提权）。
    Q_INVOKABLE void installAndStartService();
    Q_INVOKABLE void startSystemService();
    Q_INVOKABLE void stopSystemService();
    Q_INVOKABLE void uninstallSystemService();
    Q_INVOKABLE void acceptServiceOnboarding();
    Q_INVOKABLE void dismissServiceOnboarding();
    Q_INVOKABLE void refreshServiceState();
    Q_INVOKABLE void setWindowHiddenInTray(bool hidden);
    Q_INVOKABLE void setWindowMinimized(bool minimized);
    Q_INVOKABLE void toggleAgentBar();
    Q_INVOKABLE void setWindowCaptureExcluded(QWindow *window, bool excluded);
    Q_INVOKABLE void rememberPreviousForegroundWindow();
    Q_INVOKABLE void restorePreviousForegroundWindow();
    Q_INVOKABLE void saveAgentBarPosition(int pillX, int pillY);
    Q_INVOKABLE void resetAgentBarPosition();
    Q_INVOKABLE QRect screenBoundsForPoint(int x, int y) const;
    Q_INVOKABLE QPoint clampAgentBarPosition(int pillX, int pillY, int barWidth, int barHeight) const;
    Q_INVOKABLE QString localPlaybookFilePath() const;
    Q_INVOKABLE bool openLocalPlaybookFile() const;

signals:
    void hostWindowChanged();
    void activeAgentChanged();
    void localAgentOverlayRectChanged();
    void agentBarPosChanged();
    void recentDevicesChanged();
    void deviceSearchQueryChanged();
    void filteredDevicesChanged();
    void relayStatusChanged();
    void remoteInputBlockChanged();
    void remoteSessionNoticeChanged();
    void remoteNetworkNoticeChanged();
    void lastSessionErrorChanged();
    void pairExpiredChanged();
    void lastDisconnectChanged();
    void sessionAuthenticated(const QString &deviceId);
    void activeSessionsChanged();
    void remoteSessionChanged();
    void remoteTelemetryChanged();
    void remoteDisplaysChanged();
    void remoteDisplayModesChanged();
    void remoteStreamConfigChanged();
    void remoteUnlockChanged();
    void remoteFormatChanged();
    void remoteConnectionChanged();
    void remoteTransferChanged();
    void remoteSessionStarted();
    void remoteSessionClosed();
    void toggleFullscreenRequested();
    void openAgentRequested();
    void identityChanged();
    void localAddressesChanged();
    void hostConfigChanged();
    void sessionOptionsChanged();
    void serverConfigChanged();
    void serverProbeChanged();
    void emailCodeStateChanged();
    void themeModeChanged();
    void updateCheckChanged();
    void quitRequested();
    void hostStatusChanged();
    void serviceStateChanged();
    void identityError(const QString &message);
    void sessionError(const QString &host, const QString &message);

private:
    enum class PathOverride {
        Default = 0,
        ForceRelay = 1,
        PreferDirect = 2,
    };

    DeviceHistory m_history;
    AgentController *m_agent = nullptr;
    AgentController *m_localAgent = nullptr;
    LocalAgentBridge *m_localAgentBridge = nullptr;
    PackageManager *m_packages = nullptr;
    void pollDesktopFocusAndTopmost();
    void syncUnifiedAgentState();
    void syncMainWindowCaptureExclusion();
    void startSession(const QString &target, const QString &code, const QString &fingerprint,
                      bool ignoreSavedFormat = false, PathOverride pathOverride = PathOverride::Default,
                      int busyRetriesLeft = 0);
    void switchRemoteConnectionPath(PathOverride pathOverride);
    void persistRemoteDeviceFormat(int codec, bool chroma444);
    void stopActiveSessionProcess(bool emitClosed);
    void clearActiveSessionState(bool emitClosed);
    void sendEmbeddedCommand(const QByteArray &line);
    void sendEmbeddedRect();
    void applySessionBitrateOnly(int clampedKbps, bool fixedMode);
    void applyMatchDeviceDisplayMode();
    void syncEmbeddedVisibility();
    void parseRemoteDisplaysLine(const QByteArray &payload);
    void parseRemoteDisplayModesLine(const QByteArray &payload);
    void parseRemoteLockStateLine(const QByteArray &payload);
    void parseRemoteUnlockResultLine(const QByteArray &payload);
    void parseRemoteInputBlockedLine(const QByteArray &payload);
    void showRemoteSessionNotice(const QString &text, int ttlMs = 2500);
    void showRemoteNetworkNotice(const QString &text, int ttlMs = 3500);
    void syncRelayTimeoutWatchdog();
    void setLastSessionError(const QString &deviceId, const QString &category, const QString &message);
    void setLastDisconnect(const QString &deviceId, const QString &reason);
    void setPairExpiredDevice(const QString &deviceId);
    void sendUnlockPayload(const QString &plainSecret, const QString &unlockKind, bool sendSas);
    void maybeAutoUnlockRemote();
    void parseRemoteToolbarLine(const QByteArray &payload);
    void rebuildAvailableFormats();
    void applyOneToOneWindowGeometry(qreal topChromeHeight, qreal sideInset, qreal bottomInset);
    void reloadIdentity();
    void startLocalHost();
    void stopLocalHost();
    void authenticateServerAsync(const QString &serverInput, const QString &username, const QString &password,
                                 const QString &inviteCode, const QString &emailCode, bool isRegister);
    void startAccountWatchLoop(bool verifyExistingSession);
    void stopAccountWatchLoop();
    void triggerHostAccountEnrollmentAsync();
    void handleHostStdout();
    void handleHostStderr();
    void parseHostIpcLine(const QString &line);
    void setHostState(const QString &state, const QString &error = QString());

#if defined(PF_HAS_WIN_SERVICE)
    void pollSystemServiceAsync();
    void updateServicePollInterval();
    void startServicePollWorker();
    void stopServicePollWorker();
    void pushConfigToService(bool enabled, bool allowInput, bool audio, bool clipboard);
    void runElevatedServiceCommand(const QString &subArgs, const QString &actionLabel, bool stopLocalHostFirst);
#endif

    int m_activeSessions = 0;
    QString m_localDeviceId;
    QString m_localAccessCode;
    QString m_localCertFingerprint;
    QStringList m_localAddresses;

    bool m_hostEnabled = true;
    bool m_allowRemoteInput = true;
    bool m_shareAudio = true;
    bool m_shareClipboard = true;
    bool m_localInputPreempt = false;
    bool m_grabSystemKeysByDefault = true;
    QString m_defaultResolutionMode = QStringLiteral("native");
    QString m_defaultBitrateMode = QStringLiteral("auto");
    int m_defaultBitrateKbps = 20000;
    bool m_preferChroma444 = false;
    bool m_forceRelay = false;
    ServerSettings::AccountConfig m_account{};
    bool m_serverAuthBusy = false;
    QString m_serverAuthError;
    QString m_probedServerRegMode;
    QString m_probedServerAddress;
    bool m_probedEmailVerify = false;
    QString m_serverProbeError;
    bool m_serverProbeBusy = false;
    uint64_t m_serverProbeSeq = 0;
    bool m_emailCodeSending = false;
    int m_emailCodeCooldown = 0;
    QString m_emailCodeNotice;
    QTimer *m_emailCodeCooldownTimer = nullptr;
    std::vector<pf::net::ServerAccountDeviceItem> m_accountDevices;
    struct AccountWatchToken {
        std::atomic<bool> stop{false};
    };
    std::shared_ptr<AccountWatchToken> m_accountWatchToken;
    QString m_themeMode = QStringLiteral("system");
    bool m_signalingOnline = false;
    bool m_relayTimedOut = false;
    QTimer *m_relayTimeoutTimer = nullptr;
    QString m_deviceSearchQuery;
    bool m_remoteInputBlocked = false;
    int m_remoteInputBlockReason = 0;
    int m_remoteInputBlockRemainingMs = 0;
    QString m_remoteInputBlockText;
    QString m_remoteSessionNotice;
    QTimer *m_remoteSessionNoticeTimer = nullptr;
    QString m_remoteNetworkNotice;
    QTimer *m_remoteNetworkNoticeTimer = nullptr;
    QString m_lastSessionErrorDeviceId;
    QString m_lastSessionErrorCategory;
    QString m_lastSessionErrorMessage;
    QString m_pairExpiredDeviceId;
    QString m_lastDisconnectDeviceId;
    QString m_lastDisconnectReason;
#if defined(_WIN32)
    void *m_ipChangeHandle = nullptr;
    qint64 m_lastIpChangeNotifyMs = 0;
#endif
    QString m_hostState = QStringLiteral("stopped");
    int m_hostPort = 36880;
    QString m_hostPeer;
    QString m_hostStreamSummary;
    QString m_hostError;
    QString m_hostDesktopName;

    bool m_installedBuild = false;
    bool m_serviceInitialProbeDone = false;
    bool m_serviceOnboardingDismissed = false;
    bool m_serviceOnboardingCompleted = false;
    bool m_serviceManaged = false;
    QString m_serviceInstallState = QStringLiteral("not_installed");
    bool m_serviceActionBusy = false;
    QString m_serviceActionMessage;

    void markServiceOnboardingCompleted();

    QProcess *m_hostProcess = nullptr;
    QByteArray m_hostStdoutBuffer;
    QString m_hostLastStderr;
    QList<QProcess *> m_sessionProcesses;

    QPointer<QQuickWindow> m_hostWindow;
    QPointer<QScreen> m_trackedScreen;
    QProcess *m_activeSessionProcess = nullptr;
    std::shared_ptr<bool> m_activeSessionUserClosed;
    bool m_activeSessionEmbedded = false;
    bool m_captureExcluded = false;
    bool m_activeSessionChildShown = false;
    bool m_hasActiveSession = false;
    bool m_remoteSessionConnected = false;
    bool m_remoteFrameReady = false;
    bool m_remoteMouseLocked = false;
    bool m_remoteAudioActive = true;
    bool m_remoteAudioMuted = false;
    bool m_remoteSystemKeysGrabbed = true;
    bool m_remotePrivacySupported = false;
    bool m_remotePrivacyEnabled = false;
    bool m_remoteTransferActive = false;
    int m_remoteTransferProgressPermille = 0;
    int m_remoteTransferFilesDone = 0;
    int m_remoteTransferFilesTotal = 0;
    uint m_lastRemoteTransferSeq = 0;
    QString m_remoteTransferStatusText;
    bool m_remoteViewportVisible = false;
    bool m_hasRemoteViewportRect = false;
    QRect m_remoteViewportRect;
    QString m_remoteSessionTarget;
    QString m_remoteSessionDeviceId;
    bool m_remoteSessionDirectIp = false;
    QString m_remoteSessionLabel;
    QString m_remoteSessionPlatform;
    QString m_remoteSessionStatus;
    QString m_remoteSessionStats;
    int m_remoteVideoWidth = 0;
    int m_remoteVideoHeight = 0;
    int m_remotePhysicalWidth = 0;
    int m_remotePhysicalHeight = 0;
    QString m_remoteResolutionMode = QStringLiteral("native");
    QString m_remoteBitrateMode = QStringLiteral("auto");
    int m_remoteBitrateKbps = 20000;
    int m_remoteTargetBitrateKbps = 0;
    int m_remoteRxBitrateKbps = 0;
    QVariantList m_remoteDisplayModes;
    bool m_remoteDisplayModeModified = false;
    bool m_matchDeviceAppliedForSession = false;
    int m_remoteOriginalPhysicalWidth = 0;
    int m_remoteOriginalPhysicalHeight = 0;
    bool m_remoteLocked = false;
    bool m_remoteCanUnlock = false;
    bool m_remoteUnlockBusy = false;
    bool m_remoteUnlockError = false;
    bool m_autoUnlockAttemptedForLockCycle = false;
    QString m_remoteUnlockStatusText;
    double m_remoteLatencyMs = -1.0;
    double m_remoteRttMs = -1.0;
    QVariantList m_remoteDisplays;
    int m_remoteActiveDisplayIndex = -1;
    int m_remoteDisplayCount = 0;
    int m_remoteActiveCodec = 0;
    bool m_remoteActiveChroma444 = false;
    bool m_hasPendingFormatSwitch = false;
    int m_pendingFormatSwitchCodec = 0;
    bool m_pendingFormatSwitchChroma444 = false;
    qint64 m_pendingFormatSwitchDeadlineMs = 0;
    quint32 m_remoteCommonFormatMask = 0;
    QVariantList m_remoteAvailableFormats;
    int m_remoteConnectionMode = 0;
    bool m_remoteConnectionSwitching = false;
    int m_remoteConnectionSwitchTarget = 0;
    bool m_remoteSwitchedFromP2p = false;
    bool m_activeSessionForceRelay = false;
    QString m_activeSessionCode;
    QString m_activeSessionFingerprint;
    // 每次清理活跃会话状态时递增，用于让延迟执行的重连回调在会话被关闭/替换后自动失效。
    quint64 m_sessionGeneration = 0;

    QTimer *m_servicePollTimer = nullptr;
    QTimer *m_remoteUnlockTimeoutTimer = nullptr;
    QTimer *m_remoteTransferToastTimer = nullptr;
    QTimer *m_foregroundPollTimer = nullptr;
    bool m_windowHiddenInTray = false;
    bool m_windowMinimized = false;
    bool m_agentBarEnabled = false;
    bool m_agentBarHasCustomPos = false;
    int m_agentBarPosX = 0;
    int m_agentBarPosY = 0;
    bool m_agentBarCompactOrb = false;
    bool m_remoteContextFocused = false;
    bool m_lastAgentInRemoteMode = false;
    bool m_lastHostInboundConnected = false;
    bool m_localAgentConnected = false;
    bool m_hostWindowExcludedApplied = false;
    quintptr m_lastPolledForegroundHwnd = 0;
    quintptr m_prevExternalForegroundHwnd = 0;
    std::shared_ptr<std::atomic<bool>> m_alive;
    std::shared_ptr<std::mutex> m_postMutex;
#if defined(PF_HAS_WIN_SERVICE)
    std::thread m_servicePollThread;
    std::mutex m_servicePollMutex;
    std::condition_variable m_servicePollCv;
    bool m_servicePollRequested = false;
    bool m_servicePollStop = false;
    bool m_serviceServerSyncPending = false;
    QByteArray m_serviceSyncAddress;
    QByteArray m_serviceSyncKey;
#endif
};
