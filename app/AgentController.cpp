#include "AgentController.h"

#include "playfast/agent.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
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

pf::client::AgentReducerOptions makeDesktopReducerOptions()
{
    pf::client::AgentReducerOptions opts;
    opts.msg_ws_json = PF_AGENT_MSG_WS_JSON;
    opts.msg_rpc_request = PF_AGENT_MSG_RPC_REQUEST;
    opts.msg_rpc_response = PF_AGENT_MSG_RPC_RESPONSE;
    opts.msg_host_status = PF_AGENT_MSG_HOST_STATUS;
    opts.require_local_config = false;
    opts.hydrate_on_bar_visible = true;
    opts.initial_bar_visible = false;
    opts.messages.host_unavailable = "当前未连接到被控端 MiniSkydive 服务，请连接后再试。";
    opts.messages.mic_error = "无法打开本机麦克风，请检查 Windows 隐私 → 麦克风设置。";
    opts.messages.uipi_error =
        "目标窗口为管理员权限（Windows UIPI 拦截）。请在被控端 Playfast「设置 → 后台被控与管理员权限控制」安装并启用 SYSTEM 后台服务，或以管理员权限运行被控端。";
    opts.messages.config_saved_offline = "已保存到本机，连接后自动生效";
    opts.messages.config_applying = "正在应用…";
    opts.messages.config_applied = "设置已生效";
    opts.messages.stale_task_note = "连接已断开，任务已中断。";
    opts.messages.goal_staged_offline = "当前未连接到被控端 MiniSkydive 服务，目标已暂存。";
    opts.messages.goal_resume_offline = "当前未连接到被控端 MiniSkydive 服务，请连接后再试。";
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

} // namespace

AgentController::AgentController(QObject *parent)
    : QObject(parent),
      m_reducer(makeDesktopReducerOptions(), [this]() -> std::pair<std::string, std::string> {
          const QJsonObject cfg = m_settings.buildRemoteConfigPayload(true);
          QByteArray compact = QJsonDocument(cfg).toJson(QJsonDocument::Compact);
          std::string json(compact.constData(), static_cast<size_t>(compact.size()));
          wipeQByteArray(compact);
          return {std::move(json), m_settings.deviceTarget.toStdString()};
      })
{
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.load(settings);
    syncReducerSettingsMeta();
    syncCachesFromState(true);

    m_expiryTimer.setInterval(120);
    connect(&m_expiryTimer, &QTimer::timeout, this, &AgentController::tickExpiry);
    m_expiryTimer.start();
}

AgentController::~AgentController()
{
    stopNativeTts();
}

void AgentController::setSendCallback(SendLineFn fn)
{
    m_sendLine = std::move(fn);
}

void AgentController::syncReducerSettingsMeta()
{
    const bool configured = !m_settings.url.isEmpty() || m_settings.hasApiKey();
    m_reducer.update_settings_meta(configured, m_settings.virtualCursor, m_settings.routeRepliesToCaptions,
                                   m_settings.ttsEnabled, m_settings.displayTarget.toStdString());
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
    syncCachesFromState();

    if (before.save_notice != after.save_notice || before.save_notice_ok != after.save_notice_ok ||
        before.saving_config != after.saving_config ||
        before.remote_displays.size() != after.remote_displays.size() || kind == PF_AGENT_MSG_RPC_RESPONSE) {
        emit settingsChanged();
    }
    if (before.reply_seq != after.reply_seq || before.caption_seq != after.caption_seq ||
        before.reply_text != after.reply_text || before.caption_text != after.caption_text) {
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
        beforeReplySeq != after.reply_seq || beforeCaptionSeq != after.caption_seq) {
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
        m_settings.maxStepsPerTask, m_settings.clickHoverMs, m_settings.clickHoldMs, m_settings.remoteEscStop);
    applyEffects(m_reducer.push_partial_config(patch));
}

void AgentController::setMaxStepsPerTask(int steps)
{
    const int clamped = std::clamp(steps, pf::client::kMinMaxStepsPerTask, pf::client::kMaxMaxStepsPerTask);
    if (m_settings.maxStepsPerTask == clamped) return;
    m_settings.maxStepsPerTask = clamped;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    syncPlayfastConfigPatch();
    emit settingsChanged();
}

void AgentController::setClickTiming(int hoverMs, int holdMs)
{
    const int normHover = std::clamp(hoverMs, pf::client::kMinClickMs, pf::client::kMaxClickMs);
    const int normHold = std::clamp(holdMs, pf::client::kMinClickMs, pf::client::kMaxClickMs);
    if (m_settings.clickHoverMs == normHover && m_settings.clickHoldMs == normHold) return;
    m_settings.clickHoverMs = normHover;
    m_settings.clickHoldMs = normHold;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    syncPlayfastConfigPatch();
    emit settingsChanged();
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
    m_settings.save(s);
    syncPlayfastConfigPatch();
    emit settingsChanged();
}

void AgentController::setVirtualCursor(bool on)
{
    if (m_settings.virtualCursor == on) return;
    m_settings.virtualCursor = on;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    syncReducerSettingsMeta();
    applyEffects(m_reducer.push_partial_config(on ? R"({"virtual_cursor":true})" : R"({"virtual_cursor":false})"));
    emit settingsChanged();
    emit overlayChanged();
}

void AgentController::setRouteRepliesToCaptions(bool on)
{
    if (m_settings.routeRepliesToCaptions == on) return;
    m_settings.routeRepliesToCaptions = on;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    syncReducerSettingsMeta();
    emit settingsChanged();
}

void AgentController::setTtsEnabled(bool on)
{
    if (m_settings.ttsEnabled == on) return;
    m_settings.ttsEnabled = on;
    if (!on) stopNativeTts();
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    syncReducerSettingsMeta();
    applyEffects(m_reducer.push_partial_config(on ? R"({"tts":{"enabled":true}})" : R"({"tts":{"enabled":false}})"));
    emit settingsChanged();
}

void AgentController::setDeviceTarget(const QString &target)
{
    const QString norm = QString::fromStdString(pf::client::normalize_device_target(target.toStdString()));
    if (m_settings.deviceTarget == norm) return;
    m_settings.deviceTarget = norm;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    applyEffects(m_reducer.push_device_target(norm.toStdString()));
    emit settingsChanged();
}

void AgentController::setDisplayTarget(const QString &target)
{
    const QString norm = QString::fromStdString(pf::client::normalize_display_target(target.toStdString()));
    if (m_settings.displayTarget == norm) return;
    m_settings.displayTarget = norm;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    syncReducerSettingsMeta();
    const QJsonObject payload{{QStringLiteral("display_target"), norm}};
    const QByteArray json = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    applyEffects(m_reducer.push_partial_config(std::string_view(json.constData(), static_cast<size_t>(json.size()))));
    emit settingsChanged();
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

    m_settings.dialect = QString::fromStdString(pf::client::normalize_dialect(dialect.toStdString()));
    m_settings.url = AgentSettings::cleanAsciiField(url);
    m_settings.model = AgentSettings::cleanAsciiField(model);
    if (clearApiKey) {
        m_settings.clearApiKey();
    } else if (!apiKey.trimmed().isEmpty()) {
        m_settings.setApiKey(apiKey);
    }

    m_settings.asrMode = QString::fromStdString(pf::client::normalize_asr_mode(asrMode.toStdString()));
    m_settings.asrProfile = QString::fromStdString(pf::client::normalize_asr_profile(asrProfile.toStdString()));
    m_settings.asrEndpoint = AgentSettings::cleanAsciiField(asrEndpoint);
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
    m_settings.save(settings);
    syncReducerSettingsMeta();
    const auto fx = m_reducer.sync_updated_config();
    applyEffects(fx);
    emit settingsChanged();
}

void AgentController::clearSaveNotice()
{
    if (m_reducer.state().save_notice.empty()) return;
    m_reducer.clear_save_notice();
    emit settingsChanged();
}

void AgentController::speakNative(const QString &text, double rate)
{
    const quint64 gen = ++m_ttsGen;
#ifdef Q_OS_WIN
    const std::wstring wtext = text.toStdWString();
    const long sapiRate = std::clamp<long>(static_cast<long>((rate - 1.0) * 10.0), -10, 10);
    QObject *guard = this;
    applyEffects(m_reducer.on_tts_speaking_changed(true));

    std::thread([this, guard, gen, wtext, sapiRate]() {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return;
        ISpVoice *voice = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice,
                                       reinterpret_cast<void **>(&voice))) && voice) {
            voice->SetRate(sapiRate);
            if (m_ttsGen.load() == gen) {
                voice->Speak(wtext.c_str(), SPF_DEFAULT, nullptr);
            }
            voice->Release();
        }
        CoUninitialize();
        if (m_ttsGen.load() == gen) {
            QMetaObject::invokeMethod(guard, [this, gen]() {
                if (m_ttsGen.load() == gen) {
                    applyEffects(m_reducer.on_tts_speaking_changed(false));
                }
            }, Qt::QueuedConnection);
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
    ++m_ttsGen;
}
