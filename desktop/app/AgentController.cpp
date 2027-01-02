#include "AgentController.h"

#include "playfast/agent.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSaveFile>
#include <QSettings>
#include <QStringList>
#include <QVariantMap>

#include <algorithm>
#include <thread>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <sapi.h>
#include <winhttp.h>
#else
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#endif

namespace {

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

void wipeQByteArray(QByteArray &buf)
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

pf::client::AgentReducerOptions makeDesktopReducerOptions(bool localMode)
{
    pf::client::AgentReducerOptions opts;
    opts.msg_ws_json = PF_AGENT_MSG_WS_JSON;
    opts.msg_rpc_request = PF_AGENT_MSG_RPC_REQUEST;
    opts.msg_rpc_response = PF_AGENT_MSG_RPC_RESPONSE;
    opts.msg_host_status = PF_AGENT_MSG_HOST_STATUS;
    opts.require_local_config = false;
    opts.hydrate_on_bar_visible = true;
    opts.initial_bar_visible = false;
    if (localMode) {
        opts.messages.host_unavailable = "本机 MiniSkydive 未就绪，请先在「设置 → AI 助手」安装 AI Core 运行时。";
        opts.messages.uipi_error =
            "目标窗口为管理员权限（Windows UIPI 拦截）。请在「设置 → 系统服务」安装并启用 SYSTEM 后台服务，即可支持本机管理员窗口操作。";
        opts.messages.goal_staged_offline = "本机 MiniSkydive 尚未就绪，目标已暂存。";
        opts.messages.goal_resume_offline = "本机 MiniSkydive 未就绪，请检查 AI Core 运行时安装状态。";
    } else {
        opts.messages.host_unavailable = "当前未连接到被控端 MiniSkydive 服务，请连接后再试。";
        opts.messages.uipi_error =
            "目标窗口为管理员权限（Windows UIPI 拦截）。请在被控端 Playfast「设置 → 后台被控与管理员权限控制」安装并启用 SYSTEM 后台服务，或以管理员权限运行被控端。";
        opts.messages.goal_staged_offline = "当前未连接到被控端 MiniSkydive 服务，目标已暂存。";
        opts.messages.goal_resume_offline = "当前未连接到被控端 MiniSkydive 服务，请连接后再试。";
    }
    opts.messages.mic_error = "无法打开本机麦克风，请检查 Windows 隐私 → 麦克风设置。";
    opts.messages.config_saved_offline = "已保存到本机，连接后自动生效";
    opts.messages.config_applying = "正在应用…";
    opts.messages.config_applied = "设置已生效";
    opts.messages.stale_task_note = "连接已断开，任务已中断。";
    return opts;
}

QVariantList buildTasksModel(const std::vector<pf::client::AgentTaskRow> &tasks)
{
    QVariantList out;
    out.reserve(static_cast<qsizetype>(tasks.size()));
    for (const auto &t : tasks) {
        QStringList notes;
        notes.reserve(static_cast<qsizetype>(t.notes.size()));
        for (const auto &n : t.notes) {
            notes.append(QString::fromStdString(n));
        }
        QVariantMap row;
        row.insert(QStringLiteral("key"), QString::fromStdString(t.key));
        row.insert(QStringLiteral("taskId"), QString::fromStdString(t.task_id));
        row.insert(QStringLiteral("title"), QString::fromStdString(t.title));
        row.insert(QStringLiteral("state"), QString::fromStdString(t.state));
        row.insert(QStringLiteral("notes"), notes);
        row.insert(QStringLiteral("at"), static_cast<qint64>(t.at_epoch_s));
        out.append(row);
    }
    return out;
}

QVariantList buildInkModel(const std::vector<pf::client::AgentInkItem> &items)
{
    QVariantList out;
    out.reserve(static_cast<qsizetype>(items.size()));
    for (const auto &it : items) {
        QVariantMap row;
        row.insert(QStringLiteral("shape"), QString::fromStdString(it.shape));
        row.insert(QStringLiteral("color"), QString::fromStdString(it.color_hex));
        row.insert(QStringLiteral("width"), static_cast<double>(it.width));
        row.insert(QStringLiteral("text"), QString::fromStdString(it.text));
        row.insert(QStringLiteral("expiresAt"), static_cast<qint64>(it.expires_at_ms));
        QVariantList pts;
        pts.reserve(static_cast<qsizetype>(it.points.size()));
        for (const auto &p : it.points) {
            QVariantMap pm;
            pm.insert(QStringLiteral("x"), static_cast<double>(p.x));
            pm.insert(QStringLiteral("y"), static_cast<double>(p.y));
            pts.append(pm);
        }
        row.insert(QStringLiteral("points"), pts);
        if (it.has_xy) {
            row.insert(QStringLiteral("nx"), static_cast<double>(it.nx));
            row.insert(QStringLiteral("ny"), static_cast<double>(it.ny));
        }
        out.append(row);
    }
    return out;
}

QVariantList buildRipplesModel(const std::vector<pf::client::AgentRipple> &ripples)
{
    QVariantList out;
    out.reserve(static_cast<qsizetype>(ripples.size()));
    for (const auto &r : ripples) {
        QVariantMap row;
        row.insert(QStringLiteral("nx"), static_cast<double>(r.nx));
        row.insert(QStringLiteral("ny"), static_cast<double>(r.ny));
        row.insert(QStringLiteral("startedAt"), static_cast<qint64>(r.started_at_ms));
        row.insert(QStringLiteral("expiresAt"), static_cast<qint64>(r.expires_at_ms));
        out.append(row);
    }
    return out;
}

QVariantList buildDisplaysModel(const std::vector<pf::client::AgentRemoteDisplay> &displays)
{
    QVariantList out;
    out.reserve(static_cast<qsizetype>(displays.size()));
    for (const auto &d : displays) {
        QVariantMap row;
        row.insert(QStringLiteral("id"), QString::fromStdString(d.id));
        row.insert(QStringLiteral("device"), QString::fromStdString(d.device));
        row.insert(QStringLiteral("width"), d.width);
        row.insert(QStringLiteral("height"), d.height);
        out.append(row);
    }
    return out;
}

QString localPlaybookDiskPath()
{
    QString base = qEnvironmentVariable("LOCALAPPDATA").trimmed();
    if (base.isEmpty()) {
        base = QDir::homePath() + QStringLiteral("/AppData/Local");
    }
    return QDir::toNativeSeparators(QDir(base).filePath(QStringLiteral("Playfast/agent_playbook.json")));
}

int readPlaybookEntryCountFromDisk(const QString &filePath)
{
    QFile f(filePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        return 0;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (doc.isObject()) {
        const QJsonValue entries = doc.object().value(QStringLiteral("entries"));
        return entries.isArray() ? static_cast<int>(entries.toArray().size()) : 0;
    }
    if (doc.isArray()) {
        return static_cast<int>(doc.array().size());
    }
    return 0;
}

} // namespace

AgentController::AgentController(QObject *parent, bool localMode)
    : QObject(parent),
      m_localMode(localMode),
      m_reducer(makeDesktopReducerOptions(localMode), [this]() -> std::pair<std::string, std::string> {
          const QJsonObject cfg = m_settings.buildRemoteConfigPayload(true);
          QByteArray compact = QJsonDocument(cfg).toJson(QJsonDocument::Compact);
          std::string json(compact.constData(), static_cast<size_t>(compact.size()));
          wipeQByteArray(compact);
          return {std::move(json), m_settings.deviceTarget.toStdString()};
      })
{
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.load(settings, m_localMode);
    if (m_localMode) {
        m_offlineLocalPlaybookCount = readPlaybookEntryCountFromDisk(localPlaybookDiskPath());
    }
    syncReducerSettingsMeta();
    syncCachesFromState(true);

    m_expiryTimer.setInterval(120);
    connect(&m_expiryTimer, &QTimer::timeout, this, &AgentController::tickExpiry);
    m_expiryTimer.start();
}

AgentController::~AgentController()
{
    stopNativeTts();
    ++(*m_fetchGen);
}

void AgentController::setSendCallback(SendLineFn fn)
{
    m_sendLine = std::move(fn);
}

void AgentController::reloadSettingsFromDisk()
{
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.load(settings, m_localMode);
    if (m_localMode) {
        refreshLocalPlaybookCountFromDisk();
    }
    syncReducerSettingsMeta();
    if (m_reducer.state().session_connected || (m_reducer.state().host_available && m_settings.isConfigured())) {
        applyEffects(m_reducer.sync_updated_config());
    }
    emit settingsChanged();
    emit overlayChanged();
}

void AgentController::refreshLocalPlaybookCountFromDisk()
{
    if (!m_localMode) {
        return;
    }
    const int next = readPlaybookEntryCountFromDisk(localPlaybookDiskPath());
    if (next != m_offlineLocalPlaybookCount) {
        m_offlineLocalPlaybookCount = next;
        emit stateChanged();
    }
}

void AgentController::syncReducerSettingsMeta()
{
    const bool configured = m_settings.isConfigured();
    m_reducer.update_settings_meta(configured, m_settings.virtualCursor, m_settings.routeRepliesToCaptions,
                                   m_settings.ttsEnabled, m_settings.displayTarget.toStdString());
}

bool AgentController::fastIsRealtime() const
{
    return pf::client::is_realtime_dialect(m_settings.dialect.toStdString());
}

namespace {

pf::client::AgentModelThinkingProfile activeFastProfile(const AgentSettings &s)
{
    std::string dialect = s.dialect.toStdString();
    std::string tf = "auto";
    std::string url = s.url.toStdString();
    std::string model = (s.fastModel.isEmpty() ? s.model : s.fastModel).toStdString();
    for (const auto &ch : s.channels) {
        if (QString::fromStdString(ch.id) == s.fastProviderId) {
            dialect = ch.dialect;
            tf = ch.thinking_format;
            url = ch.base_url;
            break;
        }
    }
    return pf::client::infer_model_thinking_profile(model, dialect, tf, url);
}

pf::client::AgentModelThinkingProfile activeSlowProfile(const AgentSettings &s)
{
    if (s.slowMode != QStringLiteral("custom") || s.slowProviderId.isEmpty() || s.slowModel.isEmpty()) {
        return activeFastProfile(s);
    }
    std::string dialect = "deepseek";
    std::string tf = "auto";
    std::string url;
    for (const auto &ch : s.channels) {
        if (QString::fromStdString(ch.id) == s.slowProviderId) {
            dialect = ch.dialect;
            tf = ch.thinking_format;
            url = ch.base_url;
            break;
        }
    }
    return pf::client::infer_model_thinking_profile(s.slowModel.toStdString(), dialect, tf, url);
}

QString badgeForDialect(const std::string &d)
{
    if (d == "openai_realtime") return QStringLiteral("Realtime");
    if (d == "gemini_live") return QStringLiteral("Live");
    if (d == "openai_responses") return QStringLiteral("Responses");
    if (d == "anthropic_messages") return QStringLiteral("Anthropic");
    return QStringLiteral("VLM");
}

void snapActiveBrainEfforts(AgentSettings &s)
{
    const auto fp = activeFastProfile(s);
    if (fp.supports_thinking && !fp.supported_efforts.empty()) {
        s.fastReasoningEffort =
            QString::fromStdString(pf::client::snap_effort_to_profile(s.fastReasoningEffort.toStdString(), fp, false));
    }
    const auto sp = activeSlowProfile(s);
    if (sp.supports_thinking && !sp.supported_efforts.empty()) {
        s.slowReasoningEffort =
            QString::fromStdString(pf::client::snap_effort_to_profile(s.slowReasoningEffort.toStdString(), sp, true));
    }
}

bool remoteDisplaysEqual(const std::vector<pf::client::AgentRemoteDisplay> &a,
                         const std::vector<pf::client::AgentRemoteDisplay> &b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].device != b[i].device || a[i].width != b[i].width || a[i].height != b[i].height) {
            return false;
        }
    }
    return true;
}

} // namespace

QStringList AgentController::fastSupportedEfforts() const
{
    const auto prof = activeFastProfile(m_settings);
    QStringList out;
    for (const auto &ef : prof.supported_efforts) out.append(QString::fromStdString(ef));
    return out;
}

QString AgentController::fastMinEnabledEffort() const
{
    return QString::fromStdString(activeFastProfile(m_settings).min_enabled_effort);
}

bool AgentController::fastSupportsThinking() const
{
    return activeFastProfile(m_settings).supports_thinking;
}

bool AgentController::fastSupportsDisable() const
{
    return activeFastProfile(m_settings).supports_disable;
}

QStringList AgentController::slowSupportedEfforts() const
{
    const auto prof = activeSlowProfile(m_settings);
    QStringList out;
    for (const auto &ef : prof.supported_efforts) out.append(QString::fromStdString(ef));
    return out;
}

QString AgentController::slowMinEnabledEffort() const
{
    return QString::fromStdString(activeSlowProfile(m_settings).min_enabled_effort);
}

QString AgentController::snapEffort(const QString &effort, const QStringList &supportedEfforts,
                                    const QString &minEnabledEffort, bool isSlowSlot) const
{
    pf::client::AgentModelThinkingProfile prof;
    prof.supports_thinking = !supportedEfforts.isEmpty();
    prof.min_enabled_effort = minEnabledEffort.isEmpty() ? std::string("low") : minEnabledEffort.toStdString();
    for (const QString &e : supportedEfforts) {
        prof.supported_efforts.push_back(e.toStdString());
    }
    return QString::fromStdString(pf::client::snap_effort_to_profile(effort.toStdString(), prof, isSlowSlot));
}

bool AgentController::slowSupportsThinking() const
{
    return activeSlowProfile(m_settings).supports_thinking;
}

bool AgentController::slowSupportsDisable() const
{
    return activeSlowProfile(m_settings).supports_disable;
}

QVariantMap AgentController::inferModelThinkingProfile(const QString &model, const QString &dialect,
                                                       const QString &thinkingFormat, const QString &baseUrl) const
{
    const auto prof = pf::client::infer_model_thinking_profile(
        model.toStdString(), dialect.toStdString(), thinkingFormat.toStdString(), baseUrl.toStdString());
    QVariantMap m;
    m.insert(QStringLiteral("resolvedProtocol"), QString::fromStdString(prof.resolved_protocol));
    m.insert(QStringLiteral("resolvedFormat"), QString::fromStdString(prof.resolved_format));
    m.insert(QStringLiteral("supportsThinking"), prof.supports_thinking);
    m.insert(QStringLiteral("supportsDisable"), prof.supports_disable);
    m.insert(QStringLiteral("minEnabledEffort"), QString::fromStdString(prof.min_enabled_effort));
    QStringList effs;
    for (const auto &e : prof.supported_efforts) effs.append(QString::fromStdString(e));
    m.insert(QStringLiteral("supportedEfforts"), effs);
    return m;
}

QVariantList AgentController::fastModelPool() const
{
    QVariantList out;
    for (const auto &ch : m_settings.channels) {
        if (!ch.enabled) continue;
        const QString pid = QString::fromStdString(ch.id);
        const QString pname = QString::fromStdString(ch.name);
        const QString pdialect = QString::fromStdString(ch.dialect);
        const QString ptf = QString::fromStdString(ch.thinking_format);
        const bool isRt = pf::client::is_realtime_dialect(ch.dialect);
        const QString badge = badgeForDialect(ch.dialect);
        if (ch.models.empty() && isRt) {
            const QString pm = QString::fromStdString(pf::client::dialect_preset_model(ch.dialect));
            if (!pm.isEmpty()) {
                QVariantMap row;
                row.insert(QStringLiteral("key"), pid + QLatin1Char('/') + pm);
                row.insert(QStringLiteral("providerId"), pid);
                row.insert(QStringLiteral("providerName"), pname);
                row.insert(QStringLiteral("dialect"), pdialect);
                row.insert(QStringLiteral("thinkingFormat"), ptf);
                row.insert(QStringLiteral("badge"), badge);
                row.insert(QStringLiteral("model"), pm);
                row.insert(QStringLiteral("label"), pname + QStringLiteral(" / ") + pm);
                row.insert(QStringLiteral("isRealtime"), isRt);
                out.append(row);
            }
            continue;
        }
        for (const auto &m : ch.models) {
            const QString mid = QString::fromStdString(m);
            if (mid.isEmpty()) continue;
            QVariantMap row;
            row.insert(QStringLiteral("key"), pid + QLatin1Char('/') + mid);
            row.insert(QStringLiteral("providerId"), pid);
            row.insert(QStringLiteral("providerName"), pname);
            row.insert(QStringLiteral("dialect"), pdialect);
            row.insert(QStringLiteral("thinkingFormat"), ptf);
            row.insert(QStringLiteral("badge"), badge);
            row.insert(QStringLiteral("model"), mid);
            row.insert(QStringLiteral("label"), pname + QStringLiteral(" / ") + mid);
            row.insert(QStringLiteral("isRealtime"), isRt);
            out.append(row);
        }
    }
    return out;
}

QVariantList AgentController::slowModelPool() const
{
    QVariantList out;
    {
        QVariantMap follow;
        follow.insert(QStringLiteral("key"), QStringLiteral("follow_fast"));
        follow.insert(QStringLiteral("mode"), QStringLiteral("follow_fast"));
        follow.insert(QStringLiteral("providerId"), QString());
        follow.insert(QStringLiteral("providerName"), QString());
        follow.insert(QStringLiteral("model"), QString());
        follow.insert(QStringLiteral("label"), QStringLiteral("跟随快脑（同模型共享缓存）"));
        out.append(follow);
    }
    for (const auto &ch : m_settings.channels) {
        if (!ch.enabled || pf::client::is_realtime_dialect(ch.dialect)) continue;
        const QString pid = QString::fromStdString(ch.id);
        const QString pname = QString::fromStdString(ch.name);
        for (const auto &m : ch.models) {
            const QString mid = QString::fromStdString(m);
            if (mid.isEmpty()) continue;
            QVariantMap row;
            row.insert(QStringLiteral("key"), pid + QLatin1Char('/') + mid);
            row.insert(QStringLiteral("mode"), QStringLiteral("custom"));
            row.insert(QStringLiteral("providerId"), pid);
            row.insert(QStringLiteral("providerName"), pname);
            row.insert(QStringLiteral("model"), mid);
            row.insert(QStringLiteral("label"), pname + QStringLiteral(" / ") + mid);
            out.append(row);
        }
    }
    return out;
}

void AgentController::syncCachesFromState(bool forceAll)
{
    const auto &st = m_reducer.state();
    m_tasks = buildTasksModel(st.tasks);
    m_inkItems = buildInkModel(st.ink_items);
    m_ripples = buildRipplesModel(st.ripples);
    m_remoteDisplays = buildDisplaysModel(st.remote_displays);
    if (forceAll) {
        return;
    }
}

void AgentController::applyEffects(const std::vector<pf::client::AgentSideEffect> &fx)
{
    for (const auto &f : fx) {
        switch (f.kind) {
        case pf::client::AgentSideEffectKind::SendTunnel:
            if (m_sendLine) {
                if (f.tunnel_kind == PF_AGENT_MSG_WS_JSON) {
                    QByteArray line = QByteArrayLiteral("AI_WS ") +
                                      QByteArray(f.text.data(), static_cast<qsizetype>(f.text.size())) + '\n';
                    m_sendLine(line);
                } else if (f.tunnel_kind == PF_AGENT_MSG_RPC_REQUEST) {
                    QByteArray line = QByteArrayLiteral("AI_RPC ") +
                                      QByteArray(f.text.data(), static_cast<qsizetype>(f.text.size())) + '\n';
                    m_sendLine(line);
                    wipeQByteArray(line);
                }
            }
            break;
        case pf::client::AgentSideEffectKind::SetMicActive:
            if (m_sendLine) {
                m_sendLine(f.mic_on ? QByteArrayLiteral("AI_MIC 1\n") : QByteArrayLiteral("AI_MIC 0\n"));
            }
            break;
        case pf::client::AgentSideEffectKind::SpeakTts:
            speakNative(QString::fromStdString(f.text), static_cast<double>(f.tts_rate));
            break;
        case pf::client::AgentSideEffectKind::StopTts:
            stopNativeTts();
            break;
        }
    }
}

void AgentController::onRemoteConnected()
{
    syncReducerSettingsMeta();
    const auto fx = m_reducer.on_remote_connected();
    applyEffects(fx);
    syncCachesFromState();
    emit stateChanged();
}

void AgentController::onRemoteDisconnected()
{
    stopNativeTts();
    m_reducer.reset(false);
    syncCachesFromState();
    emit goalChanged();
    emit tasksChanged();
    emit overlayChanged();
    emit replyChanged();
    emit stateChanged();
    emit uiChanged();
    emit settingsChanged();
}

void AgentController::setBarVisible(bool visible)
{
    if (m_reducer.state().bar_visible == visible) return;
    const auto fx = m_reducer.set_bar_visible(visible);
    applyEffects(fx);
    emit uiChanged();
}

void AgentController::onTunnelMessage(quint32 kind, const QByteArray &jsonUtf8)
{
    const auto before = m_reducer.state();
    const auto fx = m_reducer.on_tunnel_message(
        kind, std::string_view(jsonUtf8.constData(), static_cast<size_t>(jsonUtf8.size())), nowMs());
    applyEffects(fx);
    const auto &after = m_reducer.state();
    if (m_localMode && after.session_connected && after.host_available) {
        m_offlineLocalPlaybookCount = after.playbook_count;
    }
    syncCachesFromState();

    if (before.save_notice != after.save_notice || before.save_notice_ok != after.save_notice_ok ||
        before.saving_config != after.saving_config ||
        !remoteDisplaysEqual(before.remote_displays, after.remote_displays)) {
        emit settingsChanged();
    }
    if (before.reply_seq != after.reply_seq || before.caption_seq != after.caption_seq ||
        before.reply_text != after.reply_text || before.caption_text != after.caption_text ||
        before.playbook_toast_id != after.playbook_toast_id ||
        before.playbook_toast_rule != after.playbook_toast_rule) {
        emit replyChanged();
    }
    if (before.goal_text != after.goal_text || before.goal_state != after.goal_state ||
        before.goal_bar_shown != after.goal_bar_shown) {
        emit goalChanged();
    }
    if (before.tasks.size() != after.tasks.size() || !m_tasks.isEmpty() || kind == PF_AGENT_MSG_WS_JSON) {
        emit tasksChanged();
    }
    if (before.cursor_visible != after.cursor_visible || before.cursor_nx != after.cursor_nx ||
        before.cursor_ny != after.cursor_ny || before.ink_items.size() != after.ink_items.size() ||
        before.ripples.size() != after.ripples.size()) {
        emit overlayChanged();
    }
    emit stateChanged();
}

void AgentController::onMicError()
{
    const auto fx = m_reducer.on_mic_error(nowMs());
    applyEffects(fx);
    emit replyChanged();
    emit stateChanged();
}

void AgentController::tickExpiry()
{
    const auto beforeReply = m_reducer.state().reply_text;
    const auto beforeCaption = m_reducer.state().caption_text;
    const auto beforeReplySeq = m_reducer.state().reply_seq;
    const auto beforeCaptionSeq = m_reducer.state().caption_seq;
    const auto beforePbToast = m_reducer.state().playbook_toast_id;
    const bool beforeCursor = m_reducer.state().cursor_visible;
    const size_t beforeInk = m_reducer.state().ink_items.size();
    const size_t beforeRipples = m_reducer.state().ripples.size();
    const auto beforeLabel = m_reducer.state().status_label;
    const auto beforeDetail = m_reducer.state().status_detail;

    if (!m_reducer.tick_expiry(nowMs())) {
        return;
    }
    const auto &after = m_reducer.state();
    syncCachesFromState();
    if (beforeReply != after.reply_text || beforeCaption != after.caption_text ||
        beforeReplySeq != after.reply_seq || beforeCaptionSeq != after.caption_seq ||
        beforePbToast != after.playbook_toast_id) {
        emit replyChanged();
    }
    if (beforeCursor != after.cursor_visible || beforeInk != after.ink_items.size() ||
        beforeRipples != after.ripples.size()) {
        emit overlayChanged();
    }
    if (beforeLabel != after.status_label || beforeDetail != after.status_detail) {
        emit stateChanged();
    }
}

void AgentController::sendText(const QString &text)
{
    const auto fx = m_reducer.send_text(text.toStdString(), nowMs());
    applyEffects(fx);
    emit replyChanged();
    emit stateChanged();
}

void AgentController::toggleLive()
{
    setLive(!m_reducer.state().live_on);
}

void AgentController::setLive(bool on)
{
    const auto fx = m_reducer.set_live(on, nowMs());
    applyEffects(fx);
    emit replyChanged();
    emit stateChanged();
}

void AgentController::stopTask(bool pauseLive)
{
    const auto fx = m_reducer.stop_task(pauseLive, nowMs());
    applyEffects(fx);
    syncCachesFromState();
    emit goalChanged();
    emit tasksChanged();
    emit stateChanged();
}

void AgentController::handleEscapeKey()
{
    const auto fx = m_reducer.handle_escape_key(nowMs());
    applyEffects(fx);
    syncCachesFromState();
    emit goalChanged();
    emit tasksChanged();
    emit stateChanged();
}

void AgentController::clearReply()
{
    m_reducer.clear_reply();
    emit replyChanged();
}

void AgentController::clearCaption()
{
    m_reducer.clear_caption();
    emit replyChanged();
}

void AgentController::clearInk()
{
    m_reducer.clear_ink();
    syncCachesFromState();
    emit overlayChanged();
}

void AgentController::clearCompletedTasks()
{
    const size_t before = m_reducer.state().tasks.size();
    m_reducer.clear_completed_tasks();
    if (m_reducer.state().tasks.size() != before) {
        syncCachesFromState();
        emit tasksChanged();
    }
}

void AgentController::rerunTask(const QString &title)
{
    sendText(title);
}

void AgentController::setGoalBarShown(bool shown)
{
    if (m_reducer.state().goal_bar_shown == shown) return;
    m_reducer.set_goal_bar_shown(shown);
    emit goalChanged();
}

void AgentController::setGoal(const QString &text, bool startNow)
{
    const auto fx = m_reducer.set_goal(text.toStdString(), startNow, nowMs());
    applyEffects(fx);
    emit goalChanged();
    emit replyChanged();
    emit stateChanged();
}

void AgentController::pauseGoal()
{
    const auto fx = m_reducer.pause_goal();
    applyEffects(fx);
    syncCachesFromState();
    emit goalChanged();
    emit tasksChanged();
    emit stateChanged();
}

void AgentController::resumeGoal()
{
    const auto fx = m_reducer.resume_goal(nowMs());
    applyEffects(fx);
    emit goalChanged();
    emit replyChanged();
    emit stateChanged();
}

void AgentController::toggleGoalRunning()
{
    const auto fx = m_reducer.toggle_goal_running(nowMs());
    applyEffects(fx);
    syncCachesFromState();
    emit goalChanged();
    emit tasksChanged();
    emit replyChanged();
    emit stateChanged();
}

void AgentController::clearGoal()
{
    const auto fx = m_reducer.clear_goal();
    applyEffects(fx);
    syncCachesFromState();
    emit goalChanged();
    emit tasksChanged();
    emit stateChanged();
}

void AgentController::syncPlayfastConfigPatch()
{
    const std::string patch = pf::client::build_playfast_patch_json(
        m_settings.maxStepsPerTask, m_settings.clickHoverMs, m_settings.clickHoldMs,
        m_settings.remoteEscStop, m_settings.playbookEnabled, m_settings.contextMaxTokens);
    applyEffects(m_reducer.push_partial_config(patch));
}

void AgentController::setMaxStepsPerTask(int steps)
{
    const int clamped = std::clamp(steps, pf::client::kMinMaxStepsPerTask, pf::client::kMaxMaxStepsPerTask);
    if (m_settings.maxStepsPerTask == clamped) return;
    m_settings.maxStepsPerTask = clamped;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s, m_localMode);
    syncPlayfastConfigPatch();
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::setContextMaxTokens(int tokens)
{
    const int clamped = pf::client::clamp_context_max_tokens(tokens);
    if (m_settings.contextMaxTokens == clamped) return;
    m_settings.contextMaxTokens = clamped;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s, m_localMode);
    syncPlayfastConfigPatch();
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::stageTaskLimits(int contextMaxTokens, int maxStepsPerTask)
{
    m_settings.contextMaxTokens = pf::client::clamp_context_max_tokens(contextMaxTokens);
    m_settings.maxStepsPerTask = std::clamp(maxStepsPerTask, pf::client::kMinMaxStepsPerTask, pf::client::kMaxMaxStepsPerTask);
}

void AgentController::setClickTiming(int hoverMs, int holdMs)
{
    const int normHover = std::clamp(hoverMs, pf::client::kMinClickMs, pf::client::kMaxClickMs);
    const int normHold = std::clamp(holdMs, pf::client::kMinClickMs, pf::client::kMaxClickMs);
    if (m_settings.clickHoverMs == normHover && m_settings.clickHoldMs == normHold) return;
    m_settings.clickHoverMs = normHover;
    m_settings.clickHoldMs = normHold;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s, m_localMode);
    syncPlayfastConfigPatch();
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::setGameClickMode(bool gameCompatible)
{
    if (gameCompatible) {
        setClickTiming(30, 45);
    } else {
        setClickTiming(10, 0);
    }
}

void AgentController::setRemoteEscStop(bool on)
{
    if (m_settings.remoteEscStop == on) return;
    m_settings.remoteEscStop = on;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s, m_localMode);
    syncPlayfastConfigPatch();
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::setVirtualCursor(bool on)
{
    if (m_settings.virtualCursor == on) return;
    m_settings.virtualCursor = on;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s, m_localMode);
    syncReducerSettingsMeta();
    applyEffects(m_reducer.push_partial_config(on ? R"({"virtual_cursor":true})" : R"({"virtual_cursor":false})"));
    emit settingsChanged();
    emit settingsPersisted();
    emit overlayChanged();
}

void AgentController::setRouteRepliesToCaptions(bool on)
{
    if (m_settings.routeRepliesToCaptions == on) return;
    m_settings.routeRepliesToCaptions = on;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s, m_localMode);
    syncReducerSettingsMeta();
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::setTtsEnabled(bool on)
{
    if (m_settings.ttsEnabled == on) return;
    m_settings.ttsEnabled = on;
    if (!on) stopNativeTts();
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s, m_localMode);
    syncReducerSettingsMeta();
    applyEffects(m_reducer.push_partial_config(on ? R"({"tts":{"enabled":true}})" : R"({"tts":{"enabled":false}})"));
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::setDeviceTarget(const QString &target)
{
    const QString norm = QString::fromStdString(pf::client::normalize_device_target(target.toStdString()));
    if (m_settings.deviceTarget == norm) return;
    m_settings.deviceTarget = norm;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s, m_localMode);
    applyEffects(m_reducer.push_device_target(norm.toStdString()));
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::setDisplayTarget(const QString &target)
{
    const QString norm = QString::fromStdString(pf::client::normalize_display_target(target.toStdString()));
    if (m_settings.displayTarget == norm) return;
    m_settings.displayTarget = norm;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s, m_localMode);
    syncReducerSettingsMeta();
    const QJsonObject payload{{QStringLiteral("display_target"), norm}};
    const QByteArray json = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    applyEffects(m_reducer.push_partial_config(std::string_view(json.constData(), static_cast<size_t>(json.size()))));
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::refreshRemoteDisplays()
{
    applyEffects(m_reducer.refresh_remote_displays());
}

void AgentController::saveConfig(const QString &dialect, const QString &url, const QString &model,
                                 const QString &apiKey, bool clearApiKey,
                                 const QString &asrMode, const QString &asrProfile,
                                 const QString &asrEndpoint, const QString &asrModel,
                                 const QString &asrApiKey, bool clearAsrApiKey,
                                 int captureMaxEdge, int captureJpegQuality, bool quick)
{
    if (!quick && (captureMaxEdge < pf::client::kMinCaptureEdge || captureMaxEdge > pf::client::kMaxCaptureEdge ||
                   captureJpegQuality < pf::client::kMinJpegQuality || captureJpegQuality > pf::client::kMaxJpegQuality)) {
        m_reducer.set_save_notice("请输入整数，最长边 640–3840，质量 30–95。", false);
        emit settingsChanged();
        return;
    }

    const QString normDialect = QString::fromStdString(pf::client::normalize_dialect(dialect.toStdString()));
    const QString cleanUrl = AgentSettings::cleanAsciiField(url);
    const QString cleanModel = AgentSettings::cleanAsciiField(model);
    const QString normAsrMode = QString::fromStdString(pf::client::normalize_asr_mode(asrMode.toStdString()));
    const QString cleanAsrEndpoint = AgentSettings::cleanAsciiField(asrEndpoint);

    const bool effAsrHasKey = !clearAsrApiKey && (!asrApiKey.trimmed().isEmpty() || m_settings.hasAsrApiKey());
    if (normAsrMode == QStringLiteral("http") &&
        pf::client::is_insecure_public_cleartext_endpoint(cleanAsrEndpoint.toStdString(), effAsrHasKey)) {
        QSettings disk(QStringLiteral("playfast"), QStringLiteral("playfast"));
        m_settings.load(disk, m_localMode);
        m_reducer.set_save_notice("安全拦截：公网 ASR 接口携带语音密钥时须使用 HTTPS（仅本机或内网支持明文 HTTP）。", false);
        emit settingsChanged();
        return;
    }

    if (!cleanUrl.isEmpty() || !cleanModel.isEmpty() || !apiKey.trimmed().isEmpty() || clearApiKey ||
        !m_settings.channels.empty()) {
        QString targetChId = m_settings.fastProviderId.isEmpty() ? QStringLiteral("ch_default")
                                                                 : m_settings.fastProviderId;
        const pf::client::AgentProviderChannel *curFastCh = nullptr;
        for (const auto &ch : m_settings.channels) {
            if (QString::fromStdString(ch.id) == targetChId) {
                curFastCh = &ch;
                break;
            }
        }

        // In Floating Bar quick-save mode, never overwrite an existing channel of a different protocol/URL!
        if (quick && curFastCh != nullptr) {
            const QString curChDialect = QString::fromStdString(curFastCh->dialect);
            const QString curChUrl = QString::fromStdString(curFastCh->base_url);
            const bool incompatible = (curChDialect != normDialect) ||
                                      (!curChUrl.isEmpty() && !cleanUrl.isEmpty() && curChUrl != cleanUrl);
            if (incompatible) {
                QString matchedId;
                for (const auto &ch : m_settings.channels) {
                    const QString cd = QString::fromStdString(ch.dialect);
                    const QString cu = QString::fromStdString(ch.base_url);
                    if (cd == normDialect && (cu == cleanUrl || (cu.isEmpty() && cleanUrl.isEmpty()))) {
                        matchedId = QString::fromStdString(ch.id);
                        break;
                    }
                }
                targetChId = matchedId; // empty string allocates a fresh channel without clobbering `curFastCh`
            }
        }

        bool existingChHasKey = false;
        QString existingName;
        QStringList mergedModels;
        if (!targetChId.isEmpty()) {
            for (const auto &ch : m_settings.channels) {
                if (QString::fromStdString(ch.id) == targetChId) {
                    existingChHasKey = ch.has_api_key();
                    existingName = QString::fromStdString(ch.name);
                    for (const auto &m : ch.models) mergedModels.append(QString::fromStdString(m));
                    break;
                }
            }
        }
        const bool effFastHasKey = !clearApiKey && (!apiKey.trimmed().isEmpty() || existingChHasKey);
        if (pf::client::is_insecure_public_cleartext_endpoint(cleanUrl.toStdString(), effFastHasKey)) {
            m_reducer.set_save_notice("安全拦截：公网接口携带 API 密钥时须使用 HTTPS / WSS（仅本机或局域网支持明文 HTTP）。", false);
            emit settingsChanged();
            return;
        }

        if (!cleanModel.isEmpty() && !mergedModels.contains(cleanModel)) {
            mergedModels.prepend(cleanModel);
        }
        const QString assignedId = m_settings.upsertChannel(
            targetChId, existingName, normDialect, cleanUrl, mergedModels, apiKey, clearApiKey, true);
        m_settings.fastProviderId = assignedId;
        if (!cleanModel.isEmpty()) {
            m_settings.fastModel = cleanModel;
        }
        m_settings.normalizeAndSync();
        snapActiveBrainEfforts(m_settings);
    } else {
        m_settings.dialect = normDialect;
        m_settings.url = cleanUrl;
        m_settings.model = cleanModel;
    }

    m_settings.asrMode = normAsrMode;
    m_settings.asrProfile = QString::fromStdString(pf::client::normalize_asr_profile(asrProfile.toStdString()));
    m_settings.asrEndpoint = cleanAsrEndpoint;
    m_settings.asrModel = AgentSettings::cleanAsciiField(asrModel);
    if (clearAsrApiKey) {
        m_settings.clearAsrApiKey();
    } else if (!asrApiKey.trimmed().isEmpty()) {
        m_settings.setAsrApiKey(asrApiKey);
    }

    if (!quick) {
        m_settings.captureMaxEdge = captureMaxEdge;
        m_settings.captureJpegQuality = captureJpegQuality;
    }

    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(settings, m_localMode);
    syncReducerSettingsMeta();
    const auto fx = m_reducer.sync_updated_config();
    applyEffects(fx);
    emit settingsChanged();
    emit settingsPersisted();
}

QString AgentController::saveProviderChannel(const QString &id, const QString &name, const QString &dialect,
                                             const QString &baseUrl, const QStringList &models,
                                             const QString &plainApiKey, bool clearApiKey, bool enabled,
                                             bool deferCommit, const QString &thinkingFormat)
{
    bool existingHasKey = false;
    for (const auto &ch : m_settings.channels) {
        if (QString::fromStdString(ch.id) == id.trimmed()) {
            existingHasKey = ch.has_api_key();
            break;
        }
    }
    const bool effHasKey = !clearApiKey && (!plainApiKey.trimmed().isEmpty() || existingHasKey);
    if (pf::client::is_insecure_public_cleartext_endpoint(baseUrl.toStdString(), effHasKey)) {
        m_reducer.set_save_notice("安全拦截：公网接口携带 API 密钥时须使用 HTTPS / WSS（仅本机或局域网支持明文 HTTP）。", false);
        emit settingsChanged();
        return {};
    }

    const QString assignedId =
        m_settings.upsertChannel(id, name, dialect, baseUrl, models, plainApiKey, clearApiKey, enabled, thinkingFormat);
    if (!deferCommit) {
        snapActiveBrainEfforts(m_settings);
        QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
        m_settings.save(settings, m_localMode);
        syncReducerSettingsMeta();
        applyEffects(m_reducer.sync_updated_config());
        emit settingsChanged();
        emit settingsPersisted();
    }
    return assignedId;
}

void AgentController::removeProviderChannel(const QString &id)
{
    if (!m_settings.removeChannel(id)) return;
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(settings, m_localMode);
    syncReducerSettingsMeta();
    applyEffects(m_reducer.sync_updated_config());
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::selectFastBrain(const QString &providerId, const QString &model)
{
    m_settings.fastProviderId = providerId.trimmed();
    m_settings.fastModel = AgentSettings::cleanAsciiField(model);
    m_settings.normalizeAndSync();
    snapActiveBrainEfforts(m_settings);
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(settings, m_localMode);
    syncReducerSettingsMeta();
    applyEffects(m_reducer.sync_updated_config());
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::setFastReasoningEffort(const QString &effort)
{
    const QString norm = QString::fromStdString(pf::client::normalize_fast_reasoning_effort(effort.toStdString()));
    if (m_settings.fastReasoningEffort == norm) return;
    m_settings.fastReasoningEffort = norm;
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(settings, m_localMode);
    applyEffects(m_reducer.sync_updated_config());
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::selectSlowBrain(const QString &mode, const QString &providerId, const QString &model,
                                      const QString &reasoningEffort)
{
    m_settings.slowMode = QString::fromStdString(pf::client::normalize_slow_mode(mode.toStdString()));
    m_settings.slowProviderId = providerId.trimmed();
    m_settings.slowModel = AgentSettings::cleanAsciiField(model);
    m_settings.slowReasoningEffort =
        QString::fromStdString(pf::client::normalize_slow_reasoning_effort(reasoningEffort.toStdString()));
    m_settings.normalizeAndSync();
    snapActiveBrainEfforts(m_settings);
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(settings, m_localMode);
    syncReducerSettingsMeta();
    applyEffects(m_reducer.sync_updated_config());
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::setSlowReasoningEffort(const QString &effort)
{
    const QString norm = QString::fromStdString(pf::client::normalize_slow_reasoning_effort(effort.toStdString()));
    if (m_settings.slowReasoningEffort == norm) return;
    m_settings.slowReasoningEffort = norm;
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(settings, m_localMode);
    applyEffects(m_reducer.sync_updated_config());
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::setPlaybookEnabled(bool on)
{
    if (m_settings.playbookEnabled == on) return;
    m_settings.playbookEnabled = on;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s, m_localMode);
    syncPlayfastConfigPatch();
    emit settingsChanged();
    emit settingsPersisted();
}

void AgentController::clearPlaybook()
{
    if (m_localMode && (!m_reducer.state().session_connected || !m_reducer.state().host_available)) {
        const QString filePath = localPlaybookDiskPath();
        const QFileInfo fi(filePath);
        QDir dir(fi.absolutePath());
        bool ok = dir.exists() || dir.mkpath(QStringLiteral("."));
        if (ok) {
            QSaveFile sf(filePath);
            if (sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                QJsonObject payload;
                payload.insert(QStringLiteral("schema"), 1);
                payload.insert(QStringLiteral("updated_at"),
                               static_cast<double>(QDateTime::currentMSecsSinceEpoch()) / 1000.0);
                payload.insert(QStringLiteral("entries"), QJsonArray{});
                sf.write(QJsonDocument(payload).toJson(QJsonDocument::Indented));
                ok = sf.commit();
            } else {
                ok = false;
            }
        }
        if (ok) {
            m_offlineLocalPlaybookCount = 0;
            m_reducer.set_save_notice("已清空本机经验记忆", true);
        } else {
            m_reducer.set_save_notice("清空本机经验记忆文件失败", false);
        }
        emit replyChanged();
        emit settingsChanged();
        emit stateChanged();
        return;
    }
    applyEffects(m_reducer.clear_playbook());
    emit replyChanged();
    emit settingsChanged();
    emit stateChanged();
}

void AgentController::undoPlaybookToast()
{
    applyEffects(m_reducer.undo_playbook_entry());
    emit replyChanged();
    emit stateChanged();
}

void AgentController::dismissPlaybookToast()
{
    if (!m_reducer.state().has_playbook_toast()) return;
    m_reducer.dismiss_playbook_toast();
    emit replyChanged();
}

void AgentController::fetchProviderModels(const QString &channelId, const QString &draftBaseUrl,
                                          const QString &draftPlainApiKey, bool skipSavedFallback,
                                          const QString &draftDialect)
{
    const std::string modelsUrl = pf::client::build_openai_models_url(draftBaseUrl.toStdString());
    if (modelsUrl.empty()) {
        m_fetchingModels = false;
        m_modelsFetchOk = false;
        m_modelsFetchStatus = QStringLiteral("请先填写有效的 HTTP(S) 接口地址（Realtime WebSocket 无需拉取列表）");
        emit modelsFetchChanged();
        emit modelsFetched(channelId, {}, false, m_modelsFetchStatus);
        return;
    }

    std::string resolvedDialect = draftDialect.trimmed().toStdString();
    if (resolvedDialect.empty() && !channelId.trimmed().isEmpty()) {
        for (const auto &ch : m_settings.channels) {
            if (QString::fromStdString(ch.id) == channelId.trimmed()) {
                resolvedDialect = ch.dialect;
                break;
            }
        }
    }
    const bool wantAnthropicAuth = (pf::client::normalize_dialect(resolvedDialect) == "anthropic_messages");

    QByteArray tokenUtf8 = AgentSettings::cleanAsciiField(draftPlainApiKey).toUtf8();
    if (tokenUtf8.isEmpty() && !skipSavedFallback && !channelId.trimmed().isEmpty()) {
        tokenUtf8 = m_settings.decryptChannelApiKeyUtf8(channelId);
    }
    if (pf::client::is_insecure_public_cleartext_endpoint(draftBaseUrl.toStdString(), !tokenUtf8.isEmpty())) {
        wipeQByteArray(tokenUtf8);
        m_fetchingModels = false;
        m_modelsFetchOk = false;
        m_modelsFetchStatus = QStringLiteral("安全拦截：公网接口携带 API 密钥时须使用 HTTPS（仅本机或局域网支持明文 HTTP）");
        emit modelsFetchChanged();
        emit modelsFetched(channelId, {}, false, m_modelsFetchStatus);
        return;
    }

    auto fetchGen = m_fetchGen;
    const quint64 gen = ++(*fetchGen);
    m_fetchingModels = true;
    m_modelsFetchOk = false;
    m_modelsFetchStatus = QStringLiteral("正在从渠道拉取模型列表…");
    m_fetchedModels.clear();
    emit modelsFetchChanged();

#ifdef Q_OS_WIN
    QPointer<AgentController> weakThis(this);
    std::thread([weakThis, fetchGen, gen, channelId, modelsUrl, tokenUtf8, wantAnthropicAuth]() mutable {
        bool ok = false;
        QString statusMsg;
        std::string respBody;

        const std::wstring wurl = QString::fromStdString(modelsUrl).toStdWString();
        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof(uc);
        wchar_t hostBuf[256]{};
        wchar_t pathBuf[1024]{};
        wchar_t extraBuf[1024]{};
        uc.lpszHostName = hostBuf;
        uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
        uc.lpszUrlPath = pathBuf;
        uc.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuf));
        uc.lpszExtraInfo = extraBuf;
        uc.dwExtraInfoLength = static_cast<DWORD>(std::size(extraBuf));

        if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
            statusMsg = QStringLiteral("接口地址格式无效");
        } else {
            HINTERNET hSession = WinHttpOpen(L"Playfast-ModelFetcher/1.0",
                                             WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            if (!hSession) {
                statusMsg = QStringLiteral("无法初始化网络请求");
            } else {
                WinHttpSetTimeouts(hSession, 6000, 8000, 10000, 12000);
                HINTERNET hConnect = WinHttpConnect(hSession, hostBuf, uc.nPort, 0);
                if (!hConnect) {
                    statusMsg = QStringLiteral("无法连接到该接口主机");
                } else {
                    const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
                    std::wstring reqTarget = pathBuf[0] ? std::wstring(pathBuf) : std::wstring(L"/v1/models");
                    if (extraBuf[0]) {
                        reqTarget += extraBuf;
                    }
                    HINTERNET hReq = WinHttpOpenRequest(
                        hConnect, L"GET", reqTarget.c_str(), nullptr,
                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
                    if (!hReq) {
                        statusMsg = QStringLiteral("无法创建 HTTP 请求");
                    } else {
                        const QString hostLower = QString::fromWCharArray(hostBuf).toLower();
                        const bool isGoogleHost = hostLower.contains(QStringLiteral("googleapis.com"))
                            || hostLower.contains(QStringLiteral("generativelanguage"));
                        const bool isAnthropicHost = hostLower == QStringLiteral("anthropic.com")
                            || hostLower.endsWith(QStringLiteral(".anthropic.com"));
                        std::wstring hdrs = L"Accept: application/json\r\n";
                        if (!tokenUtf8.isEmpty()) {
                            std::wstring tokW = QString::fromUtf8(tokenUtf8).toStdWString();
                            hdrs += L"Authorization: Bearer " + tokW + L"\r\n";
                            if (isGoogleHost) {
                                hdrs += L"x-goog-api-key: " + tokW + L"\r\n";
                            }
                            if (isAnthropicHost || wantAnthropicAuth) {
                                hdrs += L"x-api-key: " + tokW + L"\r\nanthropic-version: 2023-06-01\r\n";
                            }
                            if (!tokW.empty()) {
                                SecureZeroMemory(tokW.data(), tokW.size() * sizeof(wchar_t));
                            }
                        }
                        wipeQByteArray(tokenUtf8);
                        BOOL sent = WinHttpSendRequest(
                            hReq, hdrs.c_str(), static_cast<DWORD>(hdrs.size()),
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
                        if (!hdrs.empty()) {
                            SecureZeroMemory(hdrs.data(), hdrs.size() * sizeof(wchar_t));
                        }
                        if (sent && WinHttpReceiveResponse(hReq, nullptr)) {
                            DWORD statusCode = 0;
                            DWORD scSize = sizeof(statusCode);
                            WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                                WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSize,
                                                WINHTTP_NO_HEADER_INDEX);
                            constexpr size_t kMaxRespBytes = 2097152;
                            DWORD avail = 0;
                            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0 && respBody.size() < kMaxRespBytes) {
                                const size_t cur = respBody.size();
                                const DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(kMaxRespBytes - cur));
                                if (toRead == 0) break;
                                respBody.resize(cur + toRead);
                                DWORD readBytes = 0;
                                if (!WinHttpReadData(hReq, respBody.data() + cur, toRead, &readBytes)) {
                                    respBody.resize(cur);
                                    break;
                                }
                                respBody.resize(cur + readBytes);
                                if (readBytes == 0) break;
                            }
                            if (statusCode >= 200 && statusCode < 300) {
                                ok = true;
                            } else {
                                statusMsg = QStringLiteral("拉取失败 (HTTP %1)").arg(statusCode);
                            }
                        } else {
                            statusMsg = QStringLiteral("无法连接渠道接口，请检查地址或代理");
                        }
                        WinHttpCloseHandle(hReq);
                    }
                    WinHttpCloseHandle(hConnect);
                }
                WinHttpCloseHandle(hSession);
            }
        }
        wipeQByteArray(tokenUtf8);

        QStringList parsedList;
        if (ok) {
            const auto vec = pf::client::parse_openai_models_response(respBody);
            for (const auto &m : vec) {
                parsedList.append(QString::fromStdString(m));
            }
            if (parsedList.isEmpty()) {
                ok = false;
                statusMsg = QStringLiteral("接口返回为空，可直接在下方手动输入模型 ID 添加");
            } else {
                statusMsg = QStringLiteral("已拉取 %1 个模型，点击即可勾选启用").arg(parsedList.size());
            }
        }

        if (fetchGen->load() != gen) return;
        QCoreApplication *app = QCoreApplication::instance();
        if (!app || QCoreApplication::closingDown()) return;
        QMetaObject::invokeMethod(app, [weakThis, fetchGen, gen, channelId, parsedList, ok, statusMsg]() {
            AgentController *self = weakThis.data();
            if (!self || fetchGen->load() != gen) return;
            self->m_fetchingModels = false;
            self->m_modelsFetchOk = ok;
            self->m_modelsFetchStatus = statusMsg;
            self->m_fetchedModels.clear();
            for (const QString &m : parsedList) self->m_fetchedModels.append(m);
            emit self->modelsFetchChanged();
            emit self->modelsFetched(channelId, parsedList, ok, statusMsg);
        }, Qt::QueuedConnection);
    }).detach();
#else
    auto *nam = new QNetworkAccessManager(this);
    const QUrl qurl(QString::fromStdString(modelsUrl));
    QNetworkRequest req(qurl);
    req.setRawHeader("Accept", "application/json");
    if (!tokenUtf8.isEmpty()) {
        const QString hostLower = qurl.host().toLower();
        const bool isGoogleHost = hostLower.contains(QStringLiteral("googleapis.com"))
            || hostLower.contains(QStringLiteral("generativelanguage"));
        const bool isAnthropicHost = hostLower == QStringLiteral("anthropic.com")
            || hostLower.endsWith(QStringLiteral(".anthropic.com"));
        req.setRawHeader("Authorization", QByteArrayLiteral("Bearer ") + tokenUtf8);
        if (isGoogleHost) {
            req.setRawHeader("x-goog-api-key", tokenUtf8);
        }
        if (isAnthropicHost || wantAnthropicAuth) {
            req.setRawHeader("x-api-key", tokenUtf8);
            req.setRawHeader("anthropic-version", "2023-06-01");
        }
    }
    wipeQByteArray(tokenUtf8);
    QNetworkReply *reply = nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, nam, reply, fetchGen, gen, channelId]() {
        reply->deleteLater();
        nam->deleteLater();
        if (fetchGen->load() != gen) return;
        m_fetchingModels = false;
        const QByteArray raw = reply->readAll();
        QStringList parsedList;
        if (reply->error() == QNetworkReply::NoError) {
            const auto vec = pf::client::parse_openai_models_response(
                std::string_view(raw.constData(), static_cast<size_t>(raw.size())));
            for (const auto &m : vec) parsedList.append(QString::fromStdString(m));
        }
        m_modelsFetchOk = !parsedList.isEmpty();
        m_modelsFetchStatus = m_modelsFetchOk
            ? QStringLiteral("已拉取 %1 个模型，点击即可勾选启用").arg(parsedList.size())
            : QStringLiteral("未能拉取模型列表，请手动输入模型 ID");
        m_fetchedModels.clear();
        for (const QString &m : parsedList) m_fetchedModels.append(m);
        emit modelsFetchChanged();
        emit modelsFetched(channelId, parsedList, m_modelsFetchOk, m_modelsFetchStatus);
    });
#endif
}

void AgentController::clearSaveNotice()
{
    if (m_reducer.state().save_notice.empty()) return;
    m_reducer.clear_save_notice();
    emit settingsChanged();
}

void AgentController::speakNative(const QString &text, double rate)
{
    auto ttsGen = m_ttsGen;
    const quint64 gen = ++(*ttsGen);
#ifdef Q_OS_WIN
    const std::wstring wtext = text.toStdWString();
    const long sapiRate = std::clamp<long>(static_cast<long>((rate - 1.0) * 10.0), -10, 10);
    QPointer<AgentController> weakThis(this);
    applyEffects(m_reducer.on_tts_speaking_changed(true));

    std::thread([weakThis, ttsGen, gen, wtext, sapiRate]() {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return;
        ISpVoice *voice = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice,
                                       reinterpret_cast<void **>(&voice))) && voice) {
            voice->SetRate(sapiRate);
            if (ttsGen->load() == gen) {
                voice->Speak(wtext.c_str(), SPF_DEFAULT, nullptr);
            }
            voice->Release();
        }
        CoUninitialize();
        if (ttsGen->load() == gen) {
            if (QCoreApplication *app = QCoreApplication::instance(); app && !QCoreApplication::closingDown()) {
                QMetaObject::invokeMethod(app, [weakThis, ttsGen, gen]() {
                    AgentController *self = weakThis.data();
                    if (self && ttsGen->load() == gen) {
                        self->applyEffects(self->m_reducer.on_tts_speaking_changed(false));
                    }
                }, Qt::QueuedConnection);
            }
        }
    }).detach();
#else
    Q_UNUSED(text);
    Q_UNUSED(rate);
    Q_UNUSED(gen);
#endif
}

void AgentController::stopNativeTts()
{
    ++(*m_ttsGen);
}
