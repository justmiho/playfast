#include "AgentSettings.h"

#include <QSettings>

#include <algorithm>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincrypt.h>
#endif

namespace {

constexpr char kGroup[] = "miniskydive";
constexpr char kApiKeyPurpose[] = "playfast/miniskydive/llm_key/v1";
constexpr char kAsrKeyPurpose[] = "playfast/miniskydive/asr_key/v1";

void wipeByteArray(QByteArray &buf)
{
    if (!buf.isEmpty()) {
#ifdef Q_OS_WIN
        SecureZeroMemory(buf.data(), static_cast<SIZE_T>(buf.size()));
#else
        volatile char *p = buf.data();
        for (qsizetype i = 0; i < buf.size(); ++i) p[i] = 0;
#endif
    }
    buf.clear();
}

} // namespace

QString AgentSettings::cleanAsciiField(const QString &raw)
{
    QString s = raw;
    for (QChar &ch : s) {
        const ushort u = ch.unicode();
        if ((u >= 0x2010 && u <= 0x2015) || u == 0x2212 || u == 0xFE58 || u == 0xFE63 || u == 0xFF0D) {
            ch = QLatin1Char('-');
        } else if (u == 0xFF1A) {
            ch = QLatin1Char(':');
        } else if (u == 0xFF0F) {
            ch = QLatin1Char('/');
        }
    }
    QString out;
    out.reserve(s.size());
    for (QChar ch : s.trimmed()) {
        const ushort u = ch.unicode();
        if (u >= 0x21 && u <= 0x7E) {
            out.append(ch);
        }
    }
    return out;
}

QByteArray AgentSettings::protectSecret(const QByteArray &plain, const char *purpose)
{
    if (plain.isEmpty()) return {};
#ifdef Q_OS_WIN
    DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE *>(const_cast<char *>(plain.data()))};
    DATA_BLOB entropy{static_cast<DWORD>(std::strlen(purpose)), reinterpret_cast<BYTE *>(const_cast<char *>(purpose))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"Playfast MiniSkydive Key", &entropy, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        return {};
    }
    QByteArray result(reinterpret_cast<const char *>(out.pbData), static_cast<qsizetype>(out.cbData));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return result;
#else
    Q_UNUSED(purpose);
    return plain;
#endif
}

QByteArray AgentSettings::unprotectSecret(const QByteArray &blob, const char *purpose)
{
    if (blob.isEmpty()) return {};
#ifdef Q_OS_WIN
    DATA_BLOB in{static_cast<DWORD>(blob.size()), reinterpret_cast<BYTE *>(const_cast<char *>(blob.data()))};
    DATA_BLOB entropy{static_cast<DWORD>(std::strlen(purpose)), reinterpret_cast<BYTE *>(const_cast<char *>(purpose))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        return {};
    }
    QByteArray result(reinterpret_cast<const char *>(out.pbData), static_cast<qsizetype>(out.cbData));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return result;
#else
    Q_UNUSED(purpose);
    return blob;
#endif
}

void AgentSettings::load(QSettings &settings)
{
    settings.beginGroup(QLatin1String(kGroup));
    dialect = settings.value(QStringLiteral("dialect"), QStringLiteral("deepseek")).toString().trimmed();
    if (dialect != QStringLiteral("deepseek") && dialect != QStringLiteral("openai_realtime")
        && dialect != QStringLiteral("gemini_live")) {
        dialect = QStringLiteral("deepseek");
    }
    url = cleanAsciiField(settings.value(QStringLiteral("url")).toString());
    model = cleanAsciiField(settings.value(QStringLiteral("model")).toString());
    m_protectedApiKey = settings.value(QStringLiteral("apiKeyBlob")).toByteArray();

    asrMode = settings.value(QStringLiteral("asrMode"), QStringLiteral("local")).toString().trimmed();
    if (asrMode != QStringLiteral("local") && asrMode != QStringLiteral("http")) {
        asrMode = QStringLiteral("local");
    }
    asrProfile = settings.value(QStringLiteral("asrProfile"), QStringLiteral("sensevoice-small")).toString().trimmed();
    if (asrProfile.isEmpty()) asrProfile = QStringLiteral("sensevoice-small");
    asrEndpoint = cleanAsciiField(settings.value(QStringLiteral("asrEndpoint")).toString());
    asrModel = cleanAsciiField(settings.value(QStringLiteral("asrModel")).toString());
    m_protectedAsrApiKey = settings.value(QStringLiteral("asrApiKeyBlob")).toByteArray();

    captureMaxEdge = std::clamp(settings.value(QStringLiteral("captureMaxEdge"), 1280).toInt(), 640, 3840);
    captureJpegQuality = std::clamp(settings.value(QStringLiteral("captureJpegQuality"), 58).toInt(), 30, 95);

    deviceTarget = settings.value(QStringLiteral("deviceTarget"), QStringLiteral("windows")).toString().trimmed();
    if (deviceTarget != QStringLiteral("windows") && deviceTarget != QStringLiteral("android")) {
        deviceTarget = QStringLiteral("windows");
    }
    displayTarget = settings.value(QStringLiteral("displayTarget"), QStringLiteral("auto")).toString().trimmed();
    if (displayTarget.isEmpty()) displayTarget = QStringLiteral("auto");

    virtualCursor = settings.value(QStringLiteral("virtualCursor"), true).toBool();
    routeRepliesToCaptions = settings.value(QStringLiteral("routeRepliesToCaptions"), true).toBool();
    ttsEnabled = settings.value(QStringLiteral("ttsEnabled"), false).toBool();
    settings.endGroup();
}

void AgentSettings::save(QSettings &settings) const
{
    settings.beginGroup(QLatin1String(kGroup));
    settings.setValue(QStringLiteral("dialect"), dialect);
    settings.setValue(QStringLiteral("url"), url);
    settings.setValue(QStringLiteral("model"), model);
    if (m_protectedApiKey.isEmpty()) settings.remove(QStringLiteral("apiKeyBlob"));
    else settings.setValue(QStringLiteral("apiKeyBlob"), m_protectedApiKey);

    settings.setValue(QStringLiteral("asrMode"), asrMode);
    settings.setValue(QStringLiteral("asrProfile"), asrProfile);
    settings.setValue(QStringLiteral("asrEndpoint"), asrEndpoint);
    settings.setValue(QStringLiteral("asrModel"), asrModel);
    if (m_protectedAsrApiKey.isEmpty()) settings.remove(QStringLiteral("asrApiKeyBlob"));
    else settings.setValue(QStringLiteral("asrApiKeyBlob"), m_protectedAsrApiKey);

    settings.setValue(QStringLiteral("captureMaxEdge"), std::clamp(captureMaxEdge, 640, 3840));
    settings.setValue(QStringLiteral("captureJpegQuality"), std::clamp(captureJpegQuality, 30, 95));
    settings.setValue(QStringLiteral("deviceTarget"), deviceTarget);
    settings.setValue(QStringLiteral("displayTarget"), displayTarget);
    settings.setValue(QStringLiteral("virtualCursor"), virtualCursor);
    settings.setValue(QStringLiteral("routeRepliesToCaptions"), routeRepliesToCaptions);
    settings.setValue(QStringLiteral("ttsEnabled"), ttsEnabled);
    settings.endGroup();
    settings.sync();
}

bool AgentSettings::setApiKey(const QString &plainKey)
{
    QByteArray utf8 = cleanAsciiField(plainKey).toUtf8();
    if (utf8.isEmpty()) return false;
    QByteArray blob = protectSecret(utf8, kApiKeyPurpose);
    wipeByteArray(utf8);
    if (blob.isEmpty()) return false;
    m_protectedApiKey = std::move(blob);
    return true;
}

void AgentSettings::clearApiKey()
{
    m_protectedApiKey.clear();
}

bool AgentSettings::setAsrApiKey(const QString &plainKey)
{
    QByteArray utf8 = cleanAsciiField(plainKey).toUtf8();
    if (utf8.isEmpty()) return false;
    QByteArray blob = protectSecret(utf8, kAsrKeyPurpose);
    wipeByteArray(utf8);
    if (blob.isEmpty()) return false;
    m_protectedAsrApiKey = std::move(blob);
    return true;
}

void AgentSettings::clearAsrApiKey()
{
    m_protectedAsrApiKey.clear();
}

QJsonObject AgentSettings::buildRemoteConfigPayload(bool includeSecrets) const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("dialect"), dialect);
    if (!url.isEmpty()) obj.insert(QStringLiteral("url"), url);
    if (!model.isEmpty()) obj.insert(QStringLiteral("model"), model);
    if (includeSecrets) {
        if (!m_protectedApiKey.isEmpty()) {
            QByteArray plain = unprotectSecret(m_protectedApiKey, kApiKeyPurpose);
            if (!plain.isEmpty()) {
                obj.insert(QStringLiteral("token"), QString::fromUtf8(plain));
            }
            wipeByteArray(plain);
        } else {
            obj.insert(QStringLiteral("token"), QString());
        }
    }

    QJsonObject asr;
    asr.insert(QStringLiteral("mode"), asrMode);
    asr.insert(QStringLiteral("local_profile"), asrProfile);
    if (!asrEndpoint.isEmpty()) asr.insert(QStringLiteral("endpoint"), asrEndpoint);
    if (!asrModel.isEmpty()) asr.insert(QStringLiteral("model"), asrModel);
    if (includeSecrets) {
        if (!m_protectedAsrApiKey.isEmpty()) {
            QByteArray plain = unprotectSecret(m_protectedAsrApiKey, kAsrKeyPurpose);
            if (!plain.isEmpty()) {
                asr.insert(QStringLiteral("api_key"), QString::fromUtf8(plain));
            }
            wipeByteArray(plain);
        } else {
            asr.insert(QStringLiteral("api_key"), QString());
        }
    }
    obj.insert(QStringLiteral("asr"), asr);

    QJsonObject tts;
    tts.insert(QStringLiteral("enabled"), ttsEnabled);
    obj.insert(QStringLiteral("tts"), tts);

    QJsonObject capture;
    capture.insert(QStringLiteral("max_edge"), std::clamp(captureMaxEdge, 640, 3840));
    capture.insert(QStringLiteral("jpeg_quality"), std::clamp(captureJpegQuality, 30, 95));
    obj.insert(QStringLiteral("capture"), capture);

    obj.insert(QStringLiteral("virtual_cursor"), virtualCursor);
    obj.insert(QStringLiteral("display_target"), displayTarget);
    return obj;
}
