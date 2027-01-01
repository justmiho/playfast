#pragma once

#include "playfast/client_common.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantList>

#include <vector>

class QSettings;

// Controller-side MiniSkydive settings matching upstream config.toml / settings.json,
// extended with DSH-style multi-channel model pool, Fast/Slow dual-brain bindings, and Playbook toggle.
// API keys are protected at rest with Windows DPAPI and never exposed in plaintext to QML.
class AgentSettings {
public:
    QString dialect = QStringLiteral("deepseek"); // deepseek | openai_realtime | gemini_live (mirrored from Fast Brain)
    QString url;
    QString model;

    std::vector<pf::client::AgentProviderChannel> channels;
    QString fastProviderId;
    QString fastModel;
    QString fastReasoningEffort = QStringLiteral("disabled"); // disabled | default | minimal | low | medium | high | max
    QString slowMode = QStringLiteral("follow_fast"); // follow_fast | custom
    QString slowProviderId;
    QString slowModel;
    QString slowReasoningEffort = QStringLiteral("low"); // disabled | default | minimal | low | medium | high | max
    bool playbookEnabled = true;

    QString asrMode = QStringLiteral("local"); // local | http
    QString asrProfile = QStringLiteral("sensevoice-small"); // sensevoice-small | paraformer-zh | whisper-small
    QString asrEndpoint;
    QString asrModel;

    int captureMaxEdge = 1280;
    int captureJpegQuality = 58;

    QString deviceTarget = QStringLiteral("windows"); // windows | android
    QString displayTarget = QStringLiteral("auto");   // auto | #id | \\.\DISPLAYn

    bool virtualCursor = true;
    bool routeRepliesToCaptions = true;
    bool ttsEnabled = false;

    int maxStepsPerTask = 160;
    int contextMaxTokens = pf::client::kDefaultContextMaxTokens;
    int clickHoverMs = 30;
    int clickHoldMs = 45;
    bool remoteEscStop = false;

    void load(QSettings &settings, bool localMode = false);
    void save(QSettings &settings, bool localMode = false) const;

    pf::client::AgentSettingsData toClientData() const;
    void applyClientData(const pf::client::AgentSettingsData &data);
    void normalizeAndSync();

    bool hasApiKey() const;
    bool hasAsrApiKey() const { return !m_protectedAsrApiKey.isEmpty(); }
    bool isConfigured() const;

    QVariantList channelsForUi() const;
    QString upsertChannel(const QString &id, const QString &name, const QString &dialect, const QString &baseUrl,
                          const QStringList &models, const QString &plainApiKey, bool clearApiKey, bool enabled = true,
                          const QString &thinkingFormat = QString());
    bool removeChannel(const QString &id);
    QByteArray decryptChannelApiKeyUtf8(const QString &channelId) const;

    bool setApiKey(const QString &plainKey);
    void clearApiKey();
    bool setAsrApiKey(const QString &plainKey);
    void clearAsrApiKey();

    // Builds upstream POST /v1/config JSON payload, decrypting DPAPI keys in memory only
    // for the active Fast & Slow channels over Playfast's authenticated encrypted QUIC stream.
    QJsonObject buildRemoteConfigPayload(bool includeSecrets = true) const;

    static QString cleanAsciiField(const QString &raw);
    static QByteArray protectSecret(const QByteArray &plain, const char *purpose);
    static QByteArray unprotectSecret(const QByteArray &blob, const char *purpose);

private:
    QByteArray m_protectedApiKey;
    QByteArray m_protectedAsrApiKey;
};
