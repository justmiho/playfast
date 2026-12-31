#include "AgentSettings.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>

#include <cstdio>
#include <cstdlib>

#define REQUIRE(cond)                                                                           \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
            std::exit(1);                                                                       \
        }                                                                                       \
    } while (0)

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString iniPath = dir.filePath(QStringLiteral("settings.ini"));

    // 1. Save settings with API key & ASR key; verify keys are NOT stored in plaintext.
    {
        QSettings s(iniPath, QSettings::IniFormat);
        AgentSettings cfg;
        cfg.dialect = QStringLiteral("openai_realtime");
        cfg.url = QStringLiteral("wss://api.openai.com/v1/realtime");
        cfg.model = QStringLiteral("gpt-4o-realtime-preview");
        REQUIRE(cfg.setApiKey(QStringLiteral("sk-super-secret-llm-key-12345")));
        cfg.asrMode = QStringLiteral("http");
        cfg.asrEndpoint = QStringLiteral("https://asr.example.com/v1");
        cfg.asrModel = QStringLiteral("whisper-1");
        REQUIRE(cfg.setAsrApiKey(QStringLiteral("sk-super-secret-asr-key-67890")));
        cfg.captureMaxEdge = 1600;
        cfg.captureJpegQuality = 75;
        cfg.virtualCursor = false;
        cfg.routeRepliesToCaptions = false;
        cfg.ttsEnabled = true;
        cfg.maxStepsPerTask = 240;
        cfg.clickHoverMs = 35;
        cfg.clickHoldMs = 50;
        cfg.remoteEscStop = true;
        cfg.save(s);
    }

    {
        QFile raw(iniPath);
        REQUIRE(raw.open(QIODevice::ReadOnly));
        const QByteArray diskBytes = raw.readAll();
        REQUIRE(!diskBytes.contains("sk-super-secret-llm-key-12345"));
        REQUIRE(!diskBytes.contains("sk-super-secret-asr-key-67890"));
    }

    // 2. Reload settings and verify remote POST /v1/config payload decrypts exact keys in memory.
    {
        QSettings s(iniPath, QSettings::IniFormat);
        AgentSettings loaded;
        loaded.load(s);
        REQUIRE(loaded.dialect == QStringLiteral("openai_realtime"));
        REQUIRE(loaded.url == QStringLiteral("wss://api.openai.com/v1/realtime"));
        REQUIRE(loaded.model == QStringLiteral("gpt-4o-realtime-preview"));
        REQUIRE(loaded.hasApiKey());
        REQUIRE(loaded.hasAsrApiKey());
        REQUIRE(loaded.captureMaxEdge == 1600);
        REQUIRE(loaded.captureJpegQuality == 75);
        REQUIRE(!loaded.virtualCursor);
        REQUIRE(!loaded.routeRepliesToCaptions);
        REQUIRE(loaded.ttsEnabled);
        REQUIRE(loaded.maxStepsPerTask == 240);
        REQUIRE(loaded.clickHoverMs == 35);
        REQUIRE(loaded.clickHoldMs == 50);
        REQUIRE(loaded.remoteEscStop);

        const QJsonObject payload = loaded.buildRemoteConfigPayload(true);
        const QJsonObject pfExt = payload.value(QStringLiteral("playfast")).toObject();
        REQUIRE(pfExt.value(QStringLiteral("max_steps_per_task")).toInt() == 240);
        REQUIRE(pfExt.value(QStringLiteral("click_hover_ms")).toInt() == 35);
        REQUIRE(pfExt.value(QStringLiteral("click_hold_ms")).toInt() == 50);
        REQUIRE(pfExt.value(QStringLiteral("remote_esc_stop")).toBool() == true);
        REQUIRE(payload.value(QStringLiteral("token")).toString() == QStringLiteral("sk-super-secret-llm-key-12345"));
        REQUIRE(payload.value(QStringLiteral("url")).toString() == QStringLiteral("wss://api.openai.com/v1/realtime"));
        REQUIRE(payload.value(QStringLiteral("model")).toString() == QStringLiteral("gpt-4o-realtime-preview"));
        REQUIRE(payload.value(QStringLiteral("asr")).toObject().value(QStringLiteral("api_key")).toString()
                == QStringLiteral("sk-super-secret-asr-key-67890"));

        // Clearing key removes it cleanly.
        loaded.clearApiKey();
        REQUIRE(!loaded.hasApiKey());
        REQUIRE(loaded.buildRemoteConfigPayload(true).value(QStringLiteral("token")).toString().isEmpty());
    }

    std::puts("agent_settings_test: PASS");
    return 0;
}
