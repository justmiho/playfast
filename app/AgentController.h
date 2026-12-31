#pragma once

#include "AgentSettings.h"
#include "playfast/client_common.h"

#include <QObject>
#include <QTimer>
#include <QVariantList>

#include <atomic>
#include <functional>
#include <vector>

// Controller-side MiniSkydive client wrapper backed by cross-platform pf::client::AgentProtocolReducer.
// Speaks 100% unmodified upstream /v1/session WebSocket + /v1/* HTTP RPC
// over Playfast's authenticated encrypted QUIC control stream.
class AgentController : public QObject {
    Q_OBJECT

    // Connection & runtime state
    Q_PROPERTY(bool hostAvailable READ hostAvailable NOTIFY stateChanged)
    Q_PROPERTY(bool connected READ connected NOTIFY stateChanged)
    Q_PROPERTY(bool barVisible READ barVisible WRITE setBarVisible NOTIFY uiChanged)
    Q_PROPERTY(bool liveOn READ liveOn NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(QString statusLabel READ statusLabel NOTIFY stateChanged)
    Q_PROPERTY(QString statusDetail READ statusDetail NOTIFY stateChanged)
    Q_PROPERTY(QString statusBadge READ statusBadge NOTIFY stateChanged)
    Q_PROPERTY(QString statusColor READ statusColor NOTIFY stateChanged)

    // Reply card & bottom caption
    Q_PROPERTY(QString replyText READ replyText NOTIFY replyChanged)
    Q_PROPERTY(QString replyRole READ replyRole NOTIFY replyChanged)
    Q_PROPERTY(int replySeq READ replySeq NOTIFY replyChanged)
    Q_PROPERTY(bool replyWarning READ replyWarning NOTIFY replyChanged)
    Q_PROPERTY(bool replyVoice READ replyVoice NOTIFY replyChanged)
    Q_PROPERTY(QString captionText READ captionText NOTIFY replyChanged)
    Q_PROPERTY(QString captionRole READ captionRole NOTIFY replyChanged)
    Q_PROPERTY(int captionSeq READ captionSeq NOTIFY replyChanged)

    // Persistent Goal Mode (continuous goal execution bar)
    Q_PROPERTY(QString goalText READ goalText NOTIFY goalChanged)
    Q_PROPERTY(QString goalState READ goalState NOTIFY goalChanged)
    Q_PROPERTY(bool hasGoal READ hasGoal NOTIFY goalChanged)
    Q_PROPERTY(bool goalRunning READ goalRunning NOTIFY goalChanged)
    Q_PROPERTY(bool goalBarShown READ goalBarShown WRITE setGoalBarShown NOTIFY goalChanged)

    // Tasks & history
    Q_PROPERTY(QVariantList tasks READ tasks NOTIFY tasksChanged)
    Q_PROPERTY(bool hasActiveTask READ hasActiveTask NOTIFY tasksChanged)

    // Overlay (click-through ink, virtual AI cursor, click ripples)
    Q_PROPERTY(QVariantList inkItems READ inkItems NOTIFY overlayChanged)
    Q_PROPERTY(bool cursorVisible READ cursorVisible NOTIFY overlayChanged)
    Q_PROPERTY(double cursorNx READ cursorNx NOTIFY overlayChanged)
    Q_PROPERTY(double cursorNy READ cursorNy NOTIFY overlayChanged)
    Q_PROPERTY(QString cursorVerb READ cursorVerb NOTIFY overlayChanged)
    Q_PROPERTY(QVariantList ripples READ ripples NOTIFY overlayChanged)

    // Upstream settings (all synced cleanly to/from Playfast settings & remote /v1/config)
    Q_PROPERTY(QString dialect READ dialect NOTIFY settingsChanged)
    Q_PROPERTY(QString url READ url NOTIFY settingsChanged)
    Q_PROPERTY(QString model READ model NOTIFY settingsChanged)
    Q_PROPERTY(bool hasApiKey READ hasApiKey NOTIFY settingsChanged)
    Q_PROPERTY(QString asrMode READ asrMode NOTIFY settingsChanged)
    Q_PROPERTY(QString asrProfile READ asrProfile NOTIFY settingsChanged)
    Q_PROPERTY(QString asrEndpoint READ asrEndpoint NOTIFY settingsChanged)
    Q_PROPERTY(QString asrModel READ asrModel NOTIFY settingsChanged)
    Q_PROPERTY(bool hasAsrApiKey READ hasAsrApiKey NOTIFY settingsChanged)
    Q_PROPERTY(int captureMaxEdge READ captureMaxEdge NOTIFY settingsChanged)
    Q_PROPERTY(int captureJpegQuality READ captureJpegQuality NOTIFY settingsChanged)
    Q_PROPERTY(QString deviceTarget READ deviceTarget NOTIFY settingsChanged)
    Q_PROPERTY(QString displayTarget READ displayTarget NOTIFY settingsChanged)
    Q_PROPERTY(QVariantList remoteDisplays READ remoteDisplays NOTIFY settingsChanged)
    Q_PROPERTY(bool virtualCursor READ virtualCursor NOTIFY settingsChanged)
    Q_PROPERTY(bool routeRepliesToCaptions READ routeRepliesToCaptions NOTIFY settingsChanged)
    Q_PROPERTY(bool ttsEnabled READ ttsEnabled NOTIFY settingsChanged)
    Q_PROPERTY(int maxStepsPerTask READ maxStepsPerTask NOTIFY settingsChanged)
    Q_PROPERTY(int clickHoverMs READ clickHoverMs NOTIFY settingsChanged)
    Q_PROPERTY(int clickHoldMs READ clickHoldMs NOTIFY settingsChanged)
    Q_PROPERTY(bool gameClickMode READ gameClickMode NOTIFY settingsChanged)
    Q_PROPERTY(bool remoteEscStop READ remoteEscStop NOTIFY settingsChanged)
    Q_PROPERTY(QString saveNotice READ saveNotice NOTIFY settingsChanged)
    Q_PROPERTY(bool saveNoticeOk READ saveNoticeOk NOTIFY settingsChanged)
    Q_PROPERTY(bool saving READ saving NOTIFY settingsChanged)

public:
    using SendLineFn = std::function<bool(const QByteArray &line)>;

    explicit AgentController(QObject *parent = nullptr);
    ~AgentController() override;

    void setSendCallback(SendLineFn fn);

    // Lifecycle hooks called by SessionLauncher
    void onRemoteConnected();
    void onRemoteDisconnected();
    void onTunnelMessage(quint32 kind, const QByteArray &jsonUtf8);
    void onMicError();

    // Getters
    bool hostAvailable() const { return m_reducer.state().host_available; }
    bool connected() const { return m_reducer.state().session_connected; }
    bool barVisible() const { return m_reducer.state().bar_visible; }
    void setBarVisible(bool visible);
    bool liveOn() const { return m_reducer.state().live_on; }
    bool busy() const { return m_reducer.state().busy(); }
    QString statusLabel() const { return QString::fromStdString(m_reducer.state().status_label); }
    QString statusDetail() const { return QString::fromStdString(m_reducer.state().status_detail); }
    QString statusBadge() const { return QString::fromStdString(m_reducer.state().status_badge()); }
    QString statusColor() const { return QString::fromStdString(m_reducer.state().status_color()); }

    QString replyText() const { return QString::fromStdString(m_reducer.state().reply_text); }
    QString replyRole() const { return QString::fromStdString(m_reducer.state().reply_role); }
    int replySeq() const { return m_reducer.state().reply_seq; }
    bool replyWarning() const { return m_reducer.state().reply_warning; }
    bool replyVoice() const { return m_reducer.state().reply_voice; }
    QString captionText() const { return QString::fromStdString(m_reducer.state().caption_text); }
    QString captionRole() const { return QString::fromStdString(m_reducer.state().caption_role); }
    int captionSeq() const { return m_reducer.state().caption_seq; }

    QString goalText() const { return QString::fromStdString(m_reducer.state().goal_text); }
    QString goalState() const { return QString::fromStdString(m_reducer.state().goal_state); }
    bool hasGoal() const { return m_reducer.state().has_goal(); }
    bool goalRunning() const { return m_reducer.state().goal_running(); }
    bool goalBarShown() const { return m_reducer.state().goal_bar_shown || m_reducer.state().has_goal(); }
    void setGoalBarShown(bool shown);

    QVariantList tasks() const { return m_tasks; }
    bool hasActiveTask() const { return m_reducer.state().has_active_task(); }

    QVariantList inkItems() const { return m_inkItems; }
    bool cursorVisible() const { return m_reducer.state().cursor_visible && m_settings.virtualCursor; }
    double cursorNx() const { return m_reducer.state().cursor_nx; }
    double cursorNy() const { return m_reducer.state().cursor_ny; }
    QString cursorVerb() const { return QString::fromStdString(m_reducer.state().cursor_verb); }
    QVariantList ripples() const { return m_ripples; }

    QString dialect() const { return m_settings.dialect; }
    QString url() const { return m_settings.url; }
    QString model() const { return m_settings.model; }
    bool hasApiKey() const { return m_settings.hasApiKey(); }
    QString asrMode() const { return m_settings.asrMode; }
    QString asrProfile() const { return m_settings.asrProfile; }
    QString asrEndpoint() const { return m_settings.asrEndpoint; }
    QString asrModel() const { return m_settings.asrModel; }
    bool hasAsrApiKey() const { return m_settings.hasAsrApiKey(); }
    int captureMaxEdge() const { return m_settings.captureMaxEdge; }
    int captureJpegQuality() const { return m_settings.captureJpegQuality; }
    QString deviceTarget() const { return m_settings.deviceTarget; }
    QString displayTarget() const { return m_settings.displayTarget; }
    QVariantList remoteDisplays() const { return m_remoteDisplays; }
    bool virtualCursor() const { return m_settings.virtualCursor; }
    bool routeRepliesToCaptions() const { return m_settings.routeRepliesToCaptions; }
    bool ttsEnabled() const { return m_settings.ttsEnabled; }
    int maxStepsPerTask() const { return m_settings.maxStepsPerTask; }
    int clickHoverMs() const { return m_settings.clickHoverMs; }
    int clickHoldMs() const { return m_settings.clickHoldMs; }
    bool gameClickMode() const { return m_settings.clickHoldMs >= 20; }
    bool remoteEscStop() const { return m_settings.remoteEscStop; }
    QString saveNotice() const { return QString::fromStdString(m_reducer.state().save_notice); }
    bool saveNoticeOk() const { return m_reducer.state().save_notice_ok; }
    bool saving() const { return m_reducer.state().saving_config; }

    // Invokable actions from QML (100% matching upstream Windows companion)
    Q_INVOKABLE void sendText(const QString &text);
    Q_INVOKABLE void toggleLive();
    Q_INVOKABLE void setLive(bool on);
    Q_INVOKABLE void stopTask(bool pauseLive = false);
    Q_INVOKABLE void handleEscapeKey();
    Q_INVOKABLE void clearReply();
    Q_INVOKABLE void clearCaption();
    Q_INVOKABLE void clearInk();
    Q_INVOKABLE void clearCompletedTasks();
    Q_INVOKABLE void rerunTask(const QString &title);

    Q_INVOKABLE void setGoal(const QString &text, bool startNow = true);
    Q_INVOKABLE void pauseGoal();
    Q_INVOKABLE void resumeGoal();
    Q_INVOKABLE void toggleGoalRunning();
    Q_INVOKABLE void clearGoal();

    Q_INVOKABLE void setVirtualCursor(bool on);
    Q_INVOKABLE void setRouteRepliesToCaptions(bool on);
    Q_INVOKABLE void setTtsEnabled(bool on);
    Q_INVOKABLE void setMaxStepsPerTask(int steps);
    Q_INVOKABLE void setClickTiming(int hoverMs, int holdMs);
    Q_INVOKABLE void setGameClickMode(bool gameCompatible);
    Q_INVOKABLE void setRemoteEscStop(bool on);
    Q_INVOKABLE void setDeviceTarget(const QString &target);
    Q_INVOKABLE void setDisplayTarget(const QString &target);
    Q_INVOKABLE void refreshRemoteDisplays();

    Q_INVOKABLE void saveConfig(const QString &dialect, const QString &url, const QString &model,
                                const QString &apiKey, bool clearApiKey,
                                const QString &asrMode, const QString &asrProfile,
                                const QString &asrEndpoint, const QString &asrModel,
                                const QString &asrApiKey, bool clearAsrApiKey,
                                int captureMaxEdge, int captureJpegQuality, bool quick);
    Q_INVOKABLE void clearSaveNotice();

signals:
    void stateChanged();
    void uiChanged();
    void replyChanged();
    void goalChanged();
    void tasksChanged();
    void overlayChanged();
    void settingsChanged();
    void openSettingsRequested();

private:
    void applyEffects(const std::vector<pf::client::AgentSideEffect> &fx);
    void syncReducerSettingsMeta();
    void syncCachesFromState(bool forceAll = false);
    void syncPlayfastConfigPatch();
    void tickExpiry();
    void speakNative(const QString &text, double rate);
    void stopNativeTts();

    SendLineFn m_sendLine;
    AgentSettings m_settings;
    pf::client::AgentProtocolReducer m_reducer;

    QVariantList m_tasks;
    QVariantList m_inkItems;
    QVariantList m_ripples;
    QVariantList m_remoteDisplays;

    QTimer m_expiryTimer;
    std::atomic<quint64> m_ttsGen{0};
};
