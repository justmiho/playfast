#include "AgentSettings.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QVariantMap>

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

std::string encodeBlobBase64(const QByteArray &blob)
{
    if (blob.isEmpty()) return {};
    const QByteArray b64 = blob.toBase64();
    return std::string(b64.constData(), static_cast<size_t>(b64.size()));
}

QByteArray decodeBlobBase64(const std::string &b64)
{
    if (b64.empty()) return {};
    return QByteArray::fromBase64(QByteArray::fromRawData(b64.data(), static_cast<qsizetype>(b64.size())));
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

pf::client::AgentSettingsData AgentSettings::toClientData() const
{
    pf::client::AgentSettingsData data;
    data.dialect = dialect.toStdString();
    data.url = url.toStdString();
    data.model = model.toStdString();
    data.channels = channels;
    data.fast_provider_id = fastProviderId.toStdString();
    data.fast_model = fastModel.toStdString();
    data.fast_reasoning_effort = fastReasoningEffort.toStdString();
    data.slow_mode = slowMode.toStdString();
    data.slow_provider_id = slowProviderId.toStdString();
    data.slow_model = slowModel.toStdString();
    data.slow_reasoning_effort = slowReasoningEffort.toStdString();
    data.playbook_enabled = playbookEnabled;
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
    data.context_max_tokens = contextMaxTokens;
    data.click_hover_ms = clickHoverMs;
    data.click_hold_ms = clickHoldMs;
    data.remote_esc_stop = remoteEscStop;
    return data;
}

void AgentSettings::applyClientData(const pf::client::AgentSettingsData &data)
{
    dialect = QString::fromStdString(data.dialect);
    url = QString::fromStdString(data.url);
    model = QString::fromStdString(data.model);
    channels = data.channels;
    fastProviderId = QString::fromStdString(data.fast_provider_id);
    fastModel = QString::fromStdString(data.fast_model);
    fastReasoningEffort = QString::fromStdString(data.fast_reasoning_effort);
    slowMode = QString::fromStdString(data.slow_mode);
    slowProviderId = QString::fromStdString(data.slow_provider_id);
    slowModel = QString::fromStdString(data.slow_model);
    slowReasoningEffort = QString::fromStdString(data.slow_reasoning_effort);
    playbookEnabled = data.playbook_enabled;
    maxStepsPerTask = std::clamp(data.max_steps_per_task, pf::client::kMinMaxStepsPerTask, pf::client::kMaxMaxStepsPerTask);
    contextMaxTokens = pf::client::clamp_context_max_tokens(data.context_max_tokens);
}

void AgentSettings::normalizeAndSync()
{
    pf::client::AgentSettingsData data = toClientData();
    pf::client::normalize_and_migrate_agent_settings(data, encodeBlobBase64(m_protectedApiKey));
    applyClientData(data);
    const auto ep = pf::client::resolve_agent_brain_endpoints(data, encodeBlobBase64(m_protectedApiKey));
    if (!ep.fast_encrypted_api_key.empty()) {
        m_protectedApiKey = decodeBlobBase64(ep.fast_encrypted_api_key);
    } else if (!channels.empty()) {
        m_protectedApiKey.clear();
    }
}

bool AgentSettings::hasApiKey() const
{
    const auto ep = pf::client::resolve_agent_brain_endpoints(toClientData(), encodeBlobBase64(m_protectedApiKey));
    return !ep.fast_encrypted_api_key.empty();
}

bool AgentSettings::isConfigured() const
{
    const auto ep = pf::client::resolve_agent_brain_endpoints(toClientData(), encodeBlobBase64(m_protectedApiKey));
    return !ep.fast_url.empty() || !ep.fast_encrypted_api_key.empty();
}

QVariantList AgentSettings::channelsForUi() const
{
    const std::string jsonStr = pf::client::agent_channels_to_json(channels, /*redact_encrypted_blobs=*/true);
    const QJsonDocument doc =
        QJsonDocument::fromJson(QByteArray::fromRawData(jsonStr.data(), static_cast<qsizetype>(jsonStr.size())));
    return doc.array().toVariantList();
}

QString AgentSettings::upsertChannel(const QString &id, const QString &name, const QString &chDialect,
                                     const QString &baseUrl, const QStringList &modelsList,
                                     const QString &plainApiKey, bool clearKey, bool enabled,
                                     const QString &thinkingFormat)
{
    std::string targetId = id.trimmed().isEmpty()
                               ? ("ch_" + std::to_string(channels.size() + 1))
                               : pf::client::sanitize_channel_id(id.toStdString(), channels.size() + 1);

    pf::client::AgentProviderChannel *found = nullptr;
    for (auto &ch : channels) {
        if (ch.id == targetId) {
            found = &ch;
            break;
        }
    }
    if (found == nullptr && id.trimmed().isEmpty()) {
        size_t suffix = channels.size() + 1;
        while (std::any_of(channels.begin(), channels.end(),
                           [&targetId](const auto &c) { return c.id == targetId; })) {
            targetId = "ch_" + std::to_string(++suffix);
        }
    }

    std::string nextEncKey = (found != nullptr) ? found->encrypted_api_key : std::string{};
    if (clearKey) {
        nextEncKey.clear();
    } else if (!plainApiKey.trimmed().isEmpty()) {
        QByteArray utf8 = cleanAsciiField(plainApiKey).toUtf8();
        if (!utf8.isEmpty()) {
            const QByteArray blob = protectSecret(utf8, kApiKeyPurpose);
            wipeByteArray(utf8);
            if (!blob.isEmpty()) {
                nextEncKey = encodeBlobBase64(blob);
            }
        }
    }

    std::vector<std::string> cleanModels;
    for (const QString &m : modelsList) {
        const std::string cm = pf::client::clean_ascii_field(m.toStdString());
        if (!cm.empty() && std::find(cleanModels.begin(), cleanModels.end(), cm) == cleanModels.end()) {
            cleanModels.push_back(cm);
        }
    }

    pf::client::AgentProviderChannel updated;
    updated.id = targetId;
    updated.dialect = pf::client::normalize_dialect(chDialect.toStdString());
    if (thinkingFormat.trimmed().isEmpty() && found != nullptr) {
        updated.thinking_format = pf::client::normalize_thinking_format(found->thinking_format);
    } else {
        updated.thinking_format = pf::client::normalize_thinking_format(thinkingFormat.toStdString());
    }
    updated.name = name.trimmed().toStdString();
    if (updated.name.empty()) {
        updated.name = pf::client::default_channel_name_for_dialect(updated.dialect);
    }
    updated.base_url = pf::client::clean_ascii_field(baseUrl.toStdString());
    if (updated.base_url.empty() && pf::client::is_realtime_dialect(updated.dialect)) {
        updated.base_url = pf::client::dialect_preset_url(updated.dialect);
    }
    if (cleanModels.empty() && pf::client::is_realtime_dialect(updated.dialect)) {
        const std::string pm = pf::client::dialect_preset_model(updated.dialect);
        if (!pm.empty()) cleanModels.push_back(pm);
    }
    updated.models = std::move(cleanModels);
    updated.encrypted_api_key = std::move(nextEncKey);
    updated.enabled = enabled;

    if (found != nullptr) {
        *found = std::move(updated);
    } else {
        channels.push_back(std::move(updated));
    }

    if (fastProviderId.isEmpty()) {
        fastProviderId = QString::fromStdString(targetId);
    }
    normalizeAndSync();
    return QString::fromStdString(targetId);
}

bool AgentSettings::removeChannel(const QString &id)
{
    const std::string targetId = id.trimmed().toStdString();
    if (targetId.empty()) return false;
    const size_t before = channels.size();
    channels.erase(std::remove_if(channels.begin(), channels.end(),
                                  [&targetId](const auto &c) { return c.id == targetId; }),
                   channels.end());
    if (channels.size() == before) return false;
    if (channels.empty()) {
        m_protectedApiKey.clear();
        fastProviderId.clear();
        fastModel.clear();
        url.clear();
        model.clear();
    } else {
        normalizeAndSync();
    }
    return true;
}

QByteArray AgentSettings::decryptChannelApiKeyUtf8(const QString &channelId) const
{
    const std::string cid = channelId.trimmed().toStdString();
    for (const auto &ch : channels) {
        if (ch.id == cid && !ch.encrypted_api_key.empty()) {
            const QByteArray blob = decodeBlobBase64(ch.encrypted_api_key);
            return unprotectSecret(blob, kApiKeyPurpose);
        }
    }
    if (cid.empty() && !m_protectedApiKey.isEmpty()) {
        return unprotectSecret(m_protectedApiKey, kApiKeyPurpose);
    }
    return {};
}

void AgentSettings::load(QSettings &settings, bool localMode)
{
    settings.beginGroup(QLatin1String(kGroup));
    dialect = QString::fromStdString(
        pf::client::normalize_dialect(settings.value(QStringLiteral("dialect"), QStringLiteral("deepseek")).toString().toStdString()));
    url = cleanAsciiField(settings.value(QStringLiteral("url")).toString());
    model = cleanAsciiField(settings.value(QStringLiteral("model")).toString());
    m_protectedApiKey = settings.value(QStringLiteral("apiKeyBlob")).toByteArray();

    const QString channelsJson = settings.value(QStringLiteral("channelsJson")).toString();
    channels = pf::client::agent_channels_from_json(channelsJson.toStdString());
    fastProviderId = settings.value(QStringLiteral("fastProviderId")).toString().trimmed();
    fastModel = cleanAsciiField(settings.value(QStringLiteral("fastModel")).toString());
    fastReasoningEffort = QString::fromStdString(pf::client::normalize_fast_reasoning_effort(
        settings.value(QStringLiteral("fastReasoningEffort"), QStringLiteral("disabled")).toString().toStdString()));
    slowMode = QString::fromStdString(
        pf::client::normalize_slow_mode(settings.value(QStringLiteral("slowMode"), QStringLiteral("follow_fast")).toString().toStdString()));
    slowProviderId = settings.value(QStringLiteral("slowProviderId")).toString().trimmed();
    slowModel = cleanAsciiField(settings.value(QStringLiteral("slowModel")).toString());
    slowReasoningEffort = QString::fromStdString(pf::client::normalize_slow_reasoning_effort(
        settings.value(QStringLiteral("slowReasoningEffort"), QStringLiteral("low")).toString().toStdString()));
    playbookEnabled = settings.value(QStringLiteral("playbookEnabled"), true).toBool();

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

    const QString deviceTargetKey = localMode ? QStringLiteral("localDeviceTarget") : QStringLiteral("deviceTarget");
    const QString displayTargetKey = localMode ? QStringLiteral("localDisplayTarget") : QStringLiteral("displayTarget");
    deviceTarget = QString::fromStdString(pf::client::normalize_device_target(
        settings.value(deviceTargetKey, QStringLiteral("windows")).toString().toStdString()));
    displayTarget = QString::fromStdString(pf::client::normalize_display_target(
        settings.value(displayTargetKey, QStringLiteral("auto")).toString().toStdString()));

    virtualCursor = settings.value(QStringLiteral("virtualCursor"), true).toBool();
    routeRepliesToCaptions = settings.value(QStringLiteral("routeRepliesToCaptions"), true).toBool();
    ttsEnabled = settings.value(QStringLiteral("ttsEnabled"), false).toBool();

    maxStepsPerTask = std::clamp(settings.value(QStringLiteral("maxStepsPerTask"), 160).toInt(),
                                 pf::client::kMinMaxStepsPerTask, pf::client::kMaxMaxStepsPerTask);
    contextMaxTokens = pf::client::clamp_context_max_tokens(
        settings.value(QStringLiteral("contextMaxTokens"), pf::client::kDefaultContextMaxTokens).toInt());
    clickHoverMs = std::clamp(settings.value(QStringLiteral("clickHoverMs"), 30).toInt(),
                              pf::client::kMinClickMs, pf::client::kMaxClickMs);
    clickHoldMs = std::clamp(settings.value(QStringLiteral("clickHoldMs"), 45).toInt(),
                             pf::client::kMinClickMs, pf::client::kMaxClickMs);
    remoteEscStop = settings.value(QStringLiteral("remoteEscStop"), false).toBool();
    settings.endGroup();

    normalizeAndSync();
}

void AgentSettings::save(QSettings &settings, bool localMode) const
{
    settings.beginGroup(QLatin1String(kGroup));
    settings.setValue(QStringLiteral("dialect"), dialect);
    settings.setValue(QStringLiteral("url"), url);
    settings.setValue(QStringLiteral("model"), model);
    if (m_protectedApiKey.isEmpty()) settings.remove(QStringLiteral("apiKeyBlob"));
    else settings.setValue(QStringLiteral("apiKeyBlob"), m_protectedApiKey);

    settings.setValue(QStringLiteral("channelsJson"),
                      QString::fromStdString(pf::client::agent_channels_to_json(channels, false)));
    settings.setValue(QStringLiteral("fastProviderId"), fastProviderId);
    settings.setValue(QStringLiteral("fastModel"), fastModel);
    settings.setValue(QStringLiteral("fastReasoningEffort"), fastReasoningEffort);
    settings.setValue(QStringLiteral("slowMode"), slowMode);
    settings.setValue(QStringLiteral("slowProviderId"), slowProviderId);
    settings.setValue(QStringLiteral("slowModel"), slowModel);
    settings.setValue(QStringLiteral("slowReasoningEffort"), slowReasoningEffort);
    settings.setValue(QStringLiteral("playbookEnabled"), playbookEnabled);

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
    settings.setValue(localMode ? QStringLiteral("localDeviceTarget") : QStringLiteral("deviceTarget"), deviceTarget);
    settings.setValue(localMode ? QStringLiteral("localDisplayTarget") : QStringLiteral("displayTarget"), displayTarget);
    settings.setValue(QStringLiteral("virtualCursor"), virtualCursor);
    settings.setValue(QStringLiteral("routeRepliesToCaptions"), routeRepliesToCaptions);
    settings.setValue(QStringLiteral("ttsEnabled"), ttsEnabled);
    settings.setValue(QStringLiteral("maxStepsPerTask"),
                      std::clamp(maxStepsPerTask, pf::client::kMinMaxStepsPerTask, pf::client::kMaxMaxStepsPerTask));
    settings.setValue(QStringLiteral("contextMaxTokens"),
                      pf::client::clamp_context_max_tokens(contextMaxTokens));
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
    if (!channels.empty()) {
        const std::string fp = fastProviderId.toStdString();
        for (auto &ch : channels) {
            if (ch.id == fp) {
                ch.encrypted_api_key = encodeBlobBase64(m_protectedApiKey);
                break;
            }
        }
    }
    return true;
}

void AgentSettings::clearApiKey()
{
    m_protectedApiKey.clear();
    if (!channels.empty()) {
        const std::string fp = fastProviderId.toStdString();
        for (auto &ch : channels) {
            if (ch.id == fp) {
                ch.encrypted_api_key.clear();
                break;
            }
        }
    }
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
    const pf::client::AgentSettingsData data = toClientData();
    const auto ep = pf::client::resolve_agent_brain_endpoints(data, encodeBlobBase64(m_protectedApiKey));

    std::string plain_fast_key;
    std::string plain_slow_key;
    std::string plain_asr_key;
    if (includeSecrets) {
        if (!ep.fast_encrypted_api_key.empty()) {
            QByteArray plain = unprotectSecret(decodeBlobBase64(ep.fast_encrypted_api_key), kApiKeyPurpose);
            plain_fast_key.assign(plain.constData(), static_cast<size_t>(plain.size()));
            wipeByteArray(plain);
        }
        if (ep.slow_enabled && !ep.slow_inherit_key && !ep.slow_encrypted_api_key.empty()) {
            QByteArray plain = unprotectSecret(decodeBlobBase64(ep.slow_encrypted_api_key), kApiKeyPurpose);
            plain_slow_key.assign(plain.constData(), static_cast<size_t>(plain.size()));
            wipeByteArray(plain);
        }
        if (!m_protectedAsrApiKey.isEmpty()) {
            QByteArray plain = unprotectSecret(m_protectedAsrApiKey, kAsrKeyPurpose);
            plain_asr_key.assign(plain.constData(), static_cast<size_t>(plain.size()));
            wipeByteArray(plain);
        }
    }

    std::string json_str = pf::client::build_remote_config_payload_json(
        data, plain_fast_key, plain_slow_key, plain_asr_key, includeSecrets);
    pf::client::secure_wipe(plain_fast_key);
    pf::client::secure_wipe(plain_slow_key);
    pf::client::secure_wipe(plain_asr_key);

    const QJsonDocument doc =
        QJsonDocument::fromJson(QByteArray::fromRawData(json_str.data(), static_cast<qsizetype>(json_str.size())));
    pf::client::secure_wipe(json_str);
    return doc.object();
}
