#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

class QSettings;

// Controller-side MiniSkydive settings matching upstream config.toml / settings.json.
// API keys are protected at rest with Windows DPAPI and never exposed in plaintext to QML.
class AgentSettings {
public:
    QString dialect = QStringLiteral("deepseek"); // deepseek | openai_realtime | gemini_live
    QString url;
    QString model;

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
    int clickHoverMs = 30;
    int clickHoldMs = 45;
    bool remoteEscStop = false;

    void load(QSettings &settings);
    void save(QSettings &settings) const;

    bool hasApiKey() const { return !m_protectedApiKey.isEmpty(); }
    bool hasAsrApiKey() const { return !m_protectedAsrApiKey.isEmpty(); }

    bool setApiKey(const QString &plainKey);
    void clearApiKey();
    bool setAsrApiKey(const QString &plainKey);
    void clearAsrApiKey();

    // Builds upstream POST /v1/config JSON payload, decrypting DPAPI keys in memory only
    // for immediate transmission over Playfast's authenticated encrypted QUIC stream.
    QJsonObject buildRemoteConfigPayload(bool includeSecrets = true) const;

    static QString cleanAsciiField(const QString &raw);
    static QByteArray protectSecret(const QByteArray &plain, const char *purpose);
    static QByteArray unprotectSecret(const QByteArray &blob, const char *purpose);

private:
    QByteArray m_protectedApiKey;
    QByteArray m_protectedAsrApiKey;
};
