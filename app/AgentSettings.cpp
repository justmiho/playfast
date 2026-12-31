#include "AgentSettings.h"

#include "playfast/client_common.h"

#include <QJsonDocument>
#include <QSettings>

#include <algorithm>
#include <cstring>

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
    return QString::fromStdString(pf::client::clean_ascii_field(raw.toStdString()));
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
    dialect = QString::fromStdString(
        pf::client::normalize_dialect(settings.value(QStringLiteral("dialect"), QStringLiteral("deepseek")).toString().toStdString()));
    url = cleanAsciiField(settings.value(QStringLiteral("url")).toString());
    model = cleanAsciiField(settings.value(QStringLiteral("model")).toString());
    m_protectedApiKey = settings.value(QStringLiteral("apiKeyBlob")).toByteArray();

    asrMode = QString::fromStdString(
        pf::client::normalize_asr_mode(settings.value(QStringLiteral("asrMode"), QStringLiteral("local")).toString().toStdString()));
    asrProfile = QString::fromStdString(pf::client::normalize_asr_profile(
        settings.value(QStringLiteral("asrProfile"), QStringLiteral("sensevoice-small")).toString().toStdString()));
    asrEndpoint = cleanAsciiField(settings.value(QStringLiteral("asrEndpoint")).toString());
    asrModel = cleanAsciiField(settings.value(QStringLiteral("asrModel")).toString());
    m_protectedAsrApiKey = settings.value(QStringLiteral("asrApiKeyBlob")).toByteArray();

    captureMaxEdge = std::clamp(settings.value(QStringLiteral("captureMaxEdge"), 1280).toInt(),
                                pf::client::kMinCaptureEdge, pf::client::kMaxCaptureEdge);
    captureJpegQuality = std::clamp(settings.value(QStringLiteral("captureJpegQuality"), 58).toInt(),
                                    pf::client::kMinJpegQuality, pf::client::kMaxJpegQuality);

    deviceTarget = QString::fromStdString(pf::client::normalize_device_target(
        settings.value(QStringLiteral("deviceTarget"), QStringLiteral("windows")).toString().toStdString()));
    displayTarget = QString::fromStdString(pf::client::normalize_display_target(
        settings.value(QStringLiteral("displayTarget"), QStringLiteral("auto")).toString().toStdString()));

    virtualCursor = settings.value(QStringLiteral("virtualCursor"), true).toBool();
    routeRepliesToCaptions = settings.value(QStringLiteral("routeRepliesToCaptions"), true).toBool();
    ttsEnabled = settings.value(QStringLiteral("ttsEnabled"), false).toBool();

    maxStepsPerTask = std::clamp(settings.value(QStringLiteral("maxStepsPerTask"), 160).toInt(),
                                 pf::client::kMinMaxStepsPerTask, pf::client::kMaxMaxStepsPerTask);
    clickHoverMs = std::clamp(settings.value(QStringLiteral("clickHoverMs"), 30).toInt(),
                              pf::client::kMinClickMs, pf::client::kMaxClickMs);
    clickHoldMs = std::clamp(settings.value(QStringLiteral("clickHoldMs"), 45).toInt(),
                             pf::client::kMinClickMs, pf::client::kMaxClickMs);
    remoteEscStop = settings.value(QStringLiteral("remoteEscStop"), false).toBool();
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

    settings.setValue(QStringLiteral("captureMaxEdge"),
                      std::clamp(captureMaxEdge, pf::client::kMinCaptureEdge, pf::client::kMaxCaptureEdge));
    settings.setValue(QStringLiteral("captureJpegQuality"),
                      std::clamp(captureJpegQuality, pf::client::kMinJpegQuality, pf::client::kMaxJpegQuality));
    settings.setValue(QStringLiteral("deviceTarget"), deviceTarget);
    settings.setValue(QStringLiteral("displayTarget"), displayTarget);
    settings.setValue(QStringLiteral("virtualCursor"), virtualCursor);
    settings.setValue(QStringLiteral("routeRepliesToCaptions"), routeRepliesToCaptions);
    settings.setValue(QStringLiteral("ttsEnabled"), ttsEnabled);
    settings.setValue(QStringLiteral("maxStepsPerTask"),
                      std::clamp(maxStepsPerTask, pf::client::kMinMaxStepsPerTask, pf::client::kMaxMaxStepsPerTask));
    settings.setValue(QStringLiteral("clickHoverMs"),
                      std::clamp(clickHoverMs, pf::client::kMinClickMs, pf::client::kMaxClickMs));
    settings.setValue(QStringLiteral("clickHoldMs"),
                      std::clamp(clickHoldMs, pf::client::kMinClickMs, pf::client::kMaxClickMs));
    settings.setValue(QStringLiteral("remoteEscStop"), remoteEscStop);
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
    pf::client::AgentSettingsData data;
    data.dialect = dialect.toStdString();
    data.url = url.toStdString();
    data.model = model.toStdString();
    data.asr_mode = asrMode.toStdString();
    data.asr_profile = asrProfile.toStdString();
    data.asr_endpoint = asrEndpoint.toStdString();
    data.asr_model = asrModel.toStdString();
    data.capture_max_edge = captureMaxEdge;
    data.capture_jpeg_quality = captureJpegQuality;
    data.device_target = deviceTarget.toStdString();
    data.display_target = displayTarget.toStdString();
    data.virtual_cursor = virtualCursor;
    data.route_replies_to_captions = routeRepliesToCaptions;
    data.tts_enabled = ttsEnabled;
    data.max_steps_per_task = maxStepsPerTask;
    data.click_hover_ms = clickHoverMs;
    data.click_hold_ms = clickHoldMs;
    data.remote_esc_stop = remoteEscStop;

    std::string plain_key;
    std::string plain_asr_key;
    if (includeSecrets) {
        if (!m_protectedApiKey.isEmpty()) {
            QByteArray plain = unprotectSecret(m_protectedApiKey, kApiKeyPurpose);
            plain_key.assign(plain.constData(), static_cast<size_t>(plain.size()));
            wipeByteArray(plain);
        }
        if (!m_protectedAsrApiKey.isEmpty()) {
            QByteArray plain = unprotectSecret(m_protectedAsrApiKey, kAsrKeyPurpose);
            plain_asr_key.assign(plain.constData(), static_cast<size_t>(plain.size()));
            wipeByteArray(plain);
        }
    }

    std::string json_str =
        pf::client::build_remote_config_payload_json(data, plain_key, plain_asr_key, includeSecrets);
    pf::client::secure_wipe(plain_key);
    pf::client::secure_wipe(plain_asr_key);

    const QJsonDocument doc =
        QJsonDocument::fromJson(QByteArray::fromRawData(json_str.data(), static_cast<qsizetype>(json_str.size())));
    pf::client::secure_wipe(json_str);
    return doc.object();
}
