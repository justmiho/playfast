#pragma once

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

// 纯 Win32 原生系统托盘控制器（基于 Shell_NotifyIconW + CreatePopupMenu + GDI 动态状态图标）。
// 刻意不引入 Qt6::Widgets（避免为了一个托盘图标拉入 6MB+ 的 QWidgets 模块并保持极简依赖）。
class TrayController : public QObject
{
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(QString hostState READ hostState WRITE setHostState NOTIFY stateChanged)
    Q_PROPERTY(QString hostPeer READ hostPeer WRITE setHostPeer NOTIFY stateChanged)
    Q_PROPERTY(QString primaryAddress READ primaryAddress WRITE setPrimaryAddress NOTIFY stateChanged)
    Q_PROPERTY(bool serviceManaged READ serviceManaged WRITE setServiceManaged NOTIFY stateChanged)
    Q_PROPERTY(bool relayConnected READ relayConnected WRITE setRelayConnected NOTIFY stateChanged)
    Q_PROPERTY(QString serverAddress READ serverAddress WRITE setServerAddress NOTIFY stateChanged)
    Q_PROPERTY(bool serverConfigured READ serverConfigured WRITE setServerConfigured NOTIFY stateChanged)
    Q_PROPERTY(bool agentSupported READ agentSupported WRITE setAgentSupported NOTIFY stateChanged)
    Q_PROPERTY(bool agentBarEnabled READ agentBarEnabled WRITE setAgentBarEnabled NOTIFY stateChanged)
    Q_PROPERTY(QString agentHotkeyLabel READ agentHotkeyLabel CONSTANT)

public:
    explicit TrayController(QObject *parent = nullptr);
    ~TrayController() override;

    bool available() const { return m_available; }

    QString hostState() const { return m_hostState; }
    void setHostState(const QString &state);

    QString hostPeer() const { return m_hostPeer; }
    void setHostPeer(const QString &peer);

    QString primaryAddress() const { return m_primaryAddress; }
    void setPrimaryAddress(const QString &address);

    bool serviceManaged() const { return m_serviceManaged; }
    void setServiceManaged(bool managed);

    bool relayConnected() const { return m_relayConnected; }
    void setRelayConnected(bool connected);

    QString serverAddress() const { return m_serverAddress; }
    void setServerAddress(const QString &address);

    bool serverConfigured() const { return m_serverConfigured; }
    void setServerConfigured(bool configured);

    bool agentSupported() const { return m_agentSupported; }
    void setAgentSupported(bool supported);

    bool agentBarEnabled() const { return m_agentBarEnabled; }
    void setAgentBarEnabled(bool enabled);

    QString agentHotkeyLabel() const { return QStringLiteral("Ctrl+Alt+Space"); }

    // 首次关闭窗口缩进托盘时弹一次气球提示（同一生命周期仅弹一次）。
    Q_INVOKABLE void notifyMinimizedOnce();

signals:
    void stateChanged();
    void showWindowRequested();
    void toggleAgentBarRequested();
    void enableServiceRequested();
    void quitRequested();

private:
#if defined(_WIN32)
    struct Win32State;
    Win32State *m_win = nullptr;
    void createWin32Tray();
    void destroyWin32Tray();
    void syncWin32AgentHotkey();
    void updateWin32TrayIcon();
    void showWin32ContextMenu();
    void showWin32Balloon(const QString &title, const QString &message);
    void handleCommandId(unsigned int cmdId);
#endif

    bool m_available = false;
    bool m_minimizedHintShown = false;
    QString m_hostState = QStringLiteral("stopped");
    QString m_hostPeer;
    QString m_primaryAddress;
    bool m_serviceManaged = false;
    bool m_relayConnected = false;
    QString m_serverAddress;
    bool m_serverConfigured = false;
    bool m_agentSupported = false;
    bool m_agentBarEnabled = false;
};
