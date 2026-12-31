#include "AgentController.h"

#include "playfast/agent.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>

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

QString inkColorHex(const QString &name)
{
    static const QHash<QString, QString> kPalette = {
        {QStringLiteral("coral"), QStringLiteral("#FF685C")},
        {QStringLiteral("amber"), QStringLiteral("#FFB547")},
        {QStringLiteral("gold"), QStringLiteral("#F5C451")},
        {QStringLiteral("sky"), QStringLiteral("#38BDF8")},
        {QStringLiteral("cyan"), QStringLiteral("#22D3EE")},
        {QStringLiteral("mint"), QStringLiteral("#34D399")},
        {QStringLiteral("emerald"), QStringLiteral("#10B981")},
        {QStringLiteral("green"), QStringLiteral("#22C55E")},
        {QStringLiteral("rose"), QStringLiteral("#F472B6")},
        {QStringLiteral("pink"), QStringLiteral("#EC4899")},
        {QStringLiteral("red"), QStringLiteral("#EF4444")},
        {QStringLiteral("violet"), QStringLiteral("#A78BFA")},
        {QStringLiteral("purple"), QStringLiteral("#9333EA")},
        {QStringLiteral("blue"), QStringLiteral("#3B82F6")},
        {QStringLiteral("orange"), QStringLiteral("#FB923C")},
        {QStringLiteral("yellow"), QStringLiteral("#FACC15")},
        {QStringLiteral("white"), QStringLiteral("#F8FAFC")},
        {QStringLiteral("ink"), QStringLiteral("#162235")},
        {QStringLiteral("black"), QStringLiteral("#111827")},
        {QStringLiteral("gray"), QStringLiteral("#94A3B8")},
        {QStringLiteral("grey"), QStringLiteral("#94A3B8")},
        {QStringLiteral("brown"), QStringLiteral("#92400E")},
    };
    const QString key = name.trimmed().toLower();
    if (key.startsWith(QLatin1Char('#')) && (key.size() == 7 || key.size() == 4)) {
        return key;
    }
    return kPalette.value(key, QStringLiteral("#38BDF8"));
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

} // namespace

AgentController::AgentController(QObject *parent)
    : QObject(parent)
{
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.load(settings);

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

void AgentController::onRemoteConnected()
{
    m_remoteActive = true;
    if (m_hostAvailable) {
        if (!m_sessionConnected) {
            m_statusLabel = QStringLiteral("Paused");
            m_statusDetail.clear();
            if (m_barVisible || !m_settings.url.isEmpty() || m_settings.hasApiKey()) {
                hydrateRemoteConfig();
                refreshRemoteDisplays();
            }
        }
    } else {
        m_sessionConnected = false;
        m_liveOn = false;
        m_statusLabel = QStringLiteral("Connecting");
        m_statusDetail.clear();
    }
    emit stateChanged();
}

void AgentController::onRemoteDisconnected()
{
    stopNativeTts();
    m_remoteActive = false;
    m_hostAvailable = false;
    m_sessionConnected = false;
    m_barVisible = false;
    m_liveOn = false;
    m_sessionId.clear();
    m_statusLabel = QStringLiteral("Offline");
    m_statusDetail.clear();
    m_remoteDisplays.clear();
    m_saving = false;
    m_pendingConfigRpcId = 0;
    m_pendingDisplaysRpcId = 0;
    endStaleTasks();
    clearInk();
    clearReply();
    clearCaption();
    emit stateChanged();
    emit uiChanged();
    emit settingsChanged();
}

void AgentController::setBarVisible(bool visible)
{
    if (m_barVisible == visible) return;
    m_barVisible = visible;
    emit uiChanged();
    // Lazily start MiniSkydive on the host when user opens the bar for the first time.
    if (m_barVisible && m_remoteActive && m_hostAvailable && !m_sessionConnected) {
        hydrateRemoteConfig();
        refreshRemoteDisplays();
    }
}

bool AgentController::busy() const
{
    if (hasActiveTask()) return true;
    auto isWorking = [](const QString &raw) {
        const QString s = raw.trimmed().toLower();
        return s == QStringLiteral("working") || s == QStringLiteral("thinking") || s == QStringLiteral("planning")
            || s == QStringLiteral("action") || s == QStringLiteral("search") || s == QStringLiteral("tool");
    };
    return isWorking(m_statusLabel) || isWorking(m_statusDetail);
}

QString AgentController::statusBadge() const
{
    const QString raw = (m_statusDetail.isEmpty() ? m_statusLabel : m_statusDetail).trimmed().toLower();
    if (raw == QStringLiteral("listening")) return tr("监听中");
    if (raw == QStringLiteral("live")) return tr("在线");
    if (raw == QStringLiteral("hearing")) return tr("识别中");
    if (raw == QStringLiteral("thinking")) return tr("思考中");
    if (raw == QStringLiteral("planning")) return tr("规划中");
    if (raw == QStringLiteral("working") || raw == QStringLiteral("action")) return tr("执行中");
    if (raw == QStringLiteral("search")) return tr("检索中");
    if (raw == QStringLiteral("tool")) return tr("工具");
    if (raw == QStringLiteral("paused")) return tr("已暂停");
    if (raw == QStringLiteral("idle")) return tr("待机");
    if (raw == QStringLiteral("connecting")) return tr("同步中");
    if (raw == QStringLiteral("reconnecting")) return tr("重连中");
    if (!m_hostAvailable) return tr("离线");
    return m_liveOn ? tr("监听中") : tr("已暂停");
}

QString AgentController::statusColor() const
{
    if (!m_hostAvailable) return QStringLiteral("#F59E0B");
    if (busy()) return QStringLiteral("#22D3EE");
    const QString raw = m_statusLabel.trimmed().toLower();
    if (raw == QStringLiteral("hearing")) return QStringLiteral("#38BDF8");
    if (m_liveOn) return QStringLiteral("#10B981");
    return QStringLiteral("#94A3B8");
}

bool AgentController::hasActiveTask() const
{
    for (const QVariant &item : m_tasks) {
        if (item.toMap().value(QStringLiteral("state")).toString() == QStringLiteral("active")) {
            return true;
        }
    }
    return false;
}

void AgentController::sendWsJson(const QJsonObject &obj)
{
    if (!m_remoteActive || !m_sendLine) return;
    QByteArray line = QByteArrayLiteral("AI_WS ") + QJsonDocument(obj).toJson(QJsonDocument::Compact) + '\n';
    m_sendLine(line);
}

int AgentController::sendRpc(const QString &method, const QString &path, const QJsonObject &body)
{
    if (!m_remoteActive || !m_sendLine) return 0;
    const int id = m_nextRpcId++;
    QJsonObject req;
    req.insert(QStringLiteral("id"), id);
    req.insert(QStringLiteral("method"), method);
    req.insert(QStringLiteral("path"), path);
    if (!body.isEmpty()) req.insert(QStringLiteral("body"), body);
    QByteArray line = QByteArrayLiteral("AI_RPC ") + QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n';
    const bool ok = m_sendLine(line);
    wipeQByteArray(line);
    return ok ? id : 0;
}

void AgentController::hydrateRemoteConfig()
{
    if (!m_remoteActive || !m_hostAvailable) return;
    QJsonObject cfg = m_settings.buildRemoteConfigPayload(true);
    m_pendingConfigRpcId = sendRpc(QStringLiteral("POST"), QStringLiteral("/v1/config"), cfg);
    if (!m_settings.deviceTarget.isEmpty()) {
        QJsonObject dev;
        dev.insert(QStringLiteral("device_target"), m_settings.deviceTarget);
        sendRpc(QStringLiteral("POST"), QStringLiteral("/v1/device"), dev);
    }
}

void AgentController::refreshRemoteDisplays()
{
    if (!m_remoteActive || !m_hostAvailable) return;
    m_pendingDisplaysRpcId = sendRpc(QStringLiteral("GET"), QStringLiteral("/v1/displays"));
}

void AgentController::onTunnelMessage(quint32 kind, const QByteArray &jsonUtf8)
{
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonUtf8, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return;
    const QJsonObject obj = doc.object();

    if (kind == PF_AGENT_MSG_HOST_STATUS) {
        const bool avail = obj.value(QStringLiteral("available")).toBool(false);
        m_hostAvailable = avail;
        if (!avail) {
            m_sessionConnected = false;
            m_statusLabel = QStringLiteral("Offline");
            m_statusDetail.clear();
            const QString msg = obj.value(QStringLiteral("error")).toString();
            if (!msg.isEmpty()) showSay(msg, true);
        } else {
            m_statusLabel = QStringLiteral("Paused");
            m_statusDetail.clear();
            if (m_barVisible || !m_settings.url.isEmpty() || m_settings.hasApiKey()) {
                hydrateRemoteConfig();
                refreshRemoteDisplays();
            }
        }
        emit stateChanged();
        return;
    }

    if (kind == PF_AGENT_MSG_RPC_RESPONSE) {
        handleRpcResponse(obj);
        return;
    }

    if (kind == PF_AGENT_MSG_WS_JSON) {
        handleWsEvent(obj);
    }
}

void AgentController::onMicError()
{
    if (m_liveOn) {
        setLive(false);
    }
    showSay(tr("无法打开本机麦克风，请检查 Windows 隐私 → 麦克风设置。"), true);
}

void AgentController::handleRpcResponse(const QJsonObject &resp)
{
    const int id = resp.value(QStringLiteral("id")).toInt();
    const int status = resp.value(QStringLiteral("status")).toInt();
    const QJsonObject body = resp.value(QStringLiteral("body")).toObject();

    if (id != 0 && id == m_pendingConfigRpcId) {
        m_pendingConfigRpcId = 0;
        const bool ok = (status >= 200 && status < 300);
        if (m_saving) {
            m_saving = false;
            m_saveNoticeOk = ok;
            m_saveNotice = ok ? tr("设置已生效") : tr("已保存到本机，远端同步失败");
            emit settingsChanged();
        }
        if (ok) {
            m_sessionConnected = true;
            emit stateChanged();
        }
        return;
    }

    if (id != 0 && id == m_pendingDisplaysRpcId) {
        m_pendingDisplaysRpcId = 0;
        if (status >= 200 && status < 300) {
            const QJsonArray arr = body.value(QStringLiteral("displays")).toArray();
            QVariantList out;
            for (const QJsonValue &v : arr) {
                const QJsonObject d = v.toObject();
                QVariantMap row;
                row.insert(QStringLiteral("id"), QString::number(d.value(QStringLiteral("id")).toInt()));
                row.insert(QStringLiteral("device"), d.value(QStringLiteral("device")).toString());
                row.insert(QStringLiteral("width"), d.value(QStringLiteral("width")).toInt());
                row.insert(QStringLiteral("height"), d.value(QStringLiteral("height")).toInt());
                out.append(row);
            }
            m_remoteDisplays = std::move(out);
            emit settingsChanged();
        }
    }
}

void AgentController::handleWsEvent(const QJsonObject &msg)
{
    const QString etype = msg.value(QStringLiteral("type")).toString();
    const QJsonObject d = msg.value(QStringLiteral("data")).toObject();

    if (etype == QStringLiteral("session.created")) {
        m_sessionConnected = true;
        m_sessionId = d.value(QStringLiteral("session")).toString();
        m_statusLabel = m_liveOn ? QStringLiteral("Listening") : QStringLiteral("Paused");
        m_statusDetail.clear();
        endStaleTasks();
        emit stateChanged();
        return;
    }

    if (etype == QStringLiteral("live.state")) {
        const bool on = d.value(QStringLiteral("on")).toBool(false);
        m_liveOn = on;
        if (m_sendLine) {
            m_sendLine(on ? QByteArrayLiteral("AI_MIC 1\n") : QByteArrayLiteral("AI_MIC 0\n"));
        }
        if (!busy()) {
            m_statusLabel = on ? QStringLiteral("Listening") : QStringLiteral("Paused");
            m_statusDetail.clear();
        }
        emit stateChanged();
        return;
    }

    if (etype == QStringLiteral("computer.label.updated")) {
        QString label = d.value(QStringLiteral("label")).toString();
        QString detail = d.value(QStringLiteral("detail")).toString();
        if (label.isEmpty()) label = m_liveOn ? QStringLiteral("Listening") : QStringLiteral("Paused");
        const QString eff = detail.isEmpty() ? label : detail;
        if (!m_liveOn && (eff.compare(QStringLiteral("idle"), Qt::CaseInsensitive) == 0
                          || eff.compare(QStringLiteral("listening"), Qt::CaseInsensitive) == 0)) {
            label = QStringLiteral("Paused");
            detail.clear();
        }
        m_statusLabel = label;
        m_statusDetail = detail;
        emit stateChanged();
        return;
    }

    if (etype == QStringLiteral("live.activity")) {
        if (d.value(QStringLiteral("active")).toBool(false)) {
            m_statusLabel = QStringLiteral("Hearing");
            m_statusDetail.clear();
            emit stateChanged();
        }
        return;
    }

    if (etype == QStringLiteral("live.transcript")) {
        const QString txt = d.value(QStringLiteral("text")).toString().trimmed();
        if (!txt.isEmpty()) {
            showSay(QStringLiteral("🎙 ") + txt, false);
        }
        return;
    }

    if (etype == QStringLiteral("say")) {
        const QString txt = d.value(QStringLiteral("text")).toString().trimmed();
        if (!txt.isEmpty()) {
            showSay(txt, false);
        }
        return;
    }

    if (etype == QStringLiteral("task.updated")) {
        upsertTask(d);
        return;
    }

    if (etype == QStringLiteral("ink.draw")) {
        const QString shape = d.value(QStringLiteral("shape")).toString().trimmed().toLower();
        if (shape == QStringLiteral("clear")) {
            clearInk();
            return;
        }
        if (shape == QStringLiteral("caption")) {
            const QString txt = d.value(QStringLiteral("text")).toString().trimmed();
            const qint64 ttl = std::clamp<qint64>(d.value(QStringLiteral("ttl_ms")).toInteger(6500), 1500, 30000);
            if (!txt.isEmpty()) {
                m_captionText = txt;
                m_captionExpiryMs = nowMs() + ttl;
                emit replyChanged();
            }
            return;
        }
        QVariantMap item;
        item.insert(QStringLiteral("shape"), shape);
        item.insert(QStringLiteral("color"), inkColorHex(d.value(QStringLiteral("color")).toString()));
        item.insert(QStringLiteral("width"), d.value(QStringLiteral("width")).toDouble(4.0));
        item.insert(QStringLiteral("text"), d.value(QStringLiteral("text")).toString());
        const qint64 ttl = std::clamp<qint64>(d.value(QStringLiteral("ttl_ms")).toInteger(5500), 1000, 25000);
        item.insert(QStringLiteral("expiresAt"), nowMs() + ttl);

        const double fw = std::max(1.0, d.value(QStringLiteral("frame_width")).toDouble(1000.0));
        const double fh = std::max(1.0, d.value(QStringLiteral("frame_height")).toDouble(1000.0));
        const QJsonArray pts = d.value(QStringLiteral("points")).toArray();
        QVariantList normPts;
        for (const QJsonValue &pv : pts) {
            const QJsonArray pair = pv.toArray();
            if (pair.size() >= 2) {
                QVariantMap p;
                double x = pair[0].toDouble();
                double y = pair[1].toDouble();
                if (x > 1.5 || y > 1.5) {
                    x /= fw;
                    y /= fh;
                }
                p.insert(QStringLiteral("x"), std::clamp(x, 0.0, 1.0));
                p.insert(QStringLiteral("y"), std::clamp(y, 0.0, 1.0));
                normPts.append(p);
            }
        }
        item.insert(QStringLiteral("points"), normPts);
        if (d.contains(QStringLiteral("x")) && d.contains(QStringLiteral("y"))) {
            double x = d.value(QStringLiteral("x")).toDouble();
            double y = d.value(QStringLiteral("y")).toDouble();
            if (x > 1.5 || y > 1.5) {
                x /= fw;
                y /= fh;
            }
            item.insert(QStringLiteral("nx"), std::clamp(x, 0.0, 1.0));
            item.insert(QStringLiteral("ny"), std::clamp(y, 0.0, 1.0));
        }
        if (m_inkItems.size() >= 40) m_inkItems.removeFirst();
        m_inkItems.append(item);
        emit overlayChanged();
        return;
    }

    if (etype == QStringLiteral("cursor.move")) {
        if (d.contains(QStringLiteral("nx")) && d.contains(QStringLiteral("ny"))) {
            m_cursorNx = std::clamp(d.value(QStringLiteral("nx")).toDouble(), 0.0, 1.0);
            m_cursorNy = std::clamp(d.value(QStringLiteral("ny")).toDouble(), 0.0, 1.0);
            m_cursorVerb = d.value(QStringLiteral("verb")).toString(QStringLiteral("move"));
            m_cursorVisible = true;
            m_cursorExpiryMs = nowMs() + 4500;
            emit overlayChanged();
        }
        return;
    }

    if (etype == QStringLiteral("touch.ripple")) {
        if (d.contains(QStringLiteral("nx")) && d.contains(QStringLiteral("ny"))) {
            QVariantMap r;
            r.insert(QStringLiteral("nx"), std::clamp(d.value(QStringLiteral("nx")).toDouble(), 0.0, 1.0));
            r.insert(QStringLiteral("ny"), std::clamp(d.value(QStringLiteral("ny")).toDouble(), 0.0, 1.0));
            r.insert(QStringLiteral("startedAt"), nowMs());
            r.insert(QStringLiteral("expiresAt"), nowMs() + 650);
            if (m_ripples.size() >= 8) m_ripples.removeFirst();
            m_ripples.append(r);
            emit overlayChanged();
        }
        return;
    }

    if (etype == QStringLiteral("tts.speak")) {
        const QString txt = d.value(QStringLiteral("text")).toString().trimmed();
        const double rate = d.value(QStringLiteral("rate")).toDouble(1.0);
        if (m_settings.ttsEnabled && !txt.isEmpty()) {
            speakNative(txt, rate);
        }
        return;
    }

    if (etype == QStringLiteral("tts.stop")) {
        stopNativeTts();
        return;
    }

    if (etype == QStringLiteral("error")) {
        const QString code = d.value(QStringLiteral("code")).toString();
        QString errMsg = d.value(QStringLiteral("message")).toString().trimmed();
        if (code == QStringLiteral("uipi")) {
            errMsg = tr("目标窗口为管理员权限（Windows UIPI 拦截）。请在被控端 Playfast「设置 → 后台被控与管理员权限控制」安装并启用 SYSTEM 后台服务，或以管理员权限运行被控端。");
        }
        if (!errMsg.isEmpty()) {
            showSay(errMsg.left(240), true);
        }
    }
}

void AgentController::showSay(const QString &text, bool isWarning)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return;
    const bool isVoice = trimmed.startsWith(QStringLiteral("🎙"));
    const QString clean = isVoice ? trimmed.mid(1).trimmed() : trimmed;

    if (!isWarning && m_settings.routeRepliesToCaptions && clean.size() <= 140 && clean.count(QLatin1Char('\n')) <= 3) {
        m_replyText.clear();
        m_replyWarning = false;
        m_replyVoice = false;
        m_replyExpiryMs = 0;
        m_captionText = clean;
        m_captionExpiryMs = nowMs() + 6500;
    } else {
        m_captionText.clear();
        m_captionExpiryMs = 0;
        m_replyText = clean;
        m_replyWarning = isWarning;
        m_replyVoice = isVoice;
        const qint64 durMs = std::clamp<qint64>(clean.size() * 100, 8000, 40000);
        m_replyExpiryMs = nowMs() + durMs;
    }
    emit replyChanged();
}

void AgentController::upsertTask(const QJsonObject &data)
{
    const QString rawId = data.value(QStringLiteral("task_id")).toVariant().toString();
    if (rawId.isEmpty()) return;
    const QString key = m_sessionId.isEmpty() ? rawId : (m_sessionId + QLatin1Char('/') + rawId);
    const QString title = data.value(QStringLiteral("title")).toString();
    const QString state = data.value(QStringLiteral("state")).toString(QStringLiteral("active"));
    QStringList notes;
    for (const QJsonValue &nv : data.value(QStringLiteral("notes")).toArray()) {
        const QString s = nv.toString().trimmed();
        if (!s.isEmpty()) notes.append(s);
    }

    for (int i = 0; i < m_tasks.size(); ++i) {
        QVariantMap row = m_tasks[i].toMap();
        if (row.value(QStringLiteral("key")).toString() == key) {
            if (!title.isEmpty()) row.insert(QStringLiteral("title"), title);
            row.insert(QStringLiteral("state"), state);
            row.insert(QStringLiteral("notes"), notes);
            m_tasks[i] = row;
            emit tasksChanged();
            emit stateChanged();
            return;
        }
    }

    QVariantMap row;
    row.insert(QStringLiteral("key"), key);
    row.insert(QStringLiteral("taskId"), rawId);
    row.insert(QStringLiteral("title"), title);
    row.insert(QStringLiteral("state"), state);
    row.insert(QStringLiteral("notes"), notes);
    row.insert(QStringLiteral("at"), QDateTime::currentSecsSinceEpoch());
    m_tasks.prepend(row);
    while (m_tasks.size() > 50) m_tasks.removeLast();
    emit tasksChanged();
    emit stateChanged();
}

void AgentController::endStaleTasks()
{
    bool changed = false;
    for (int i = 0; i < m_tasks.size(); ++i) {
        QVariantMap row = m_tasks[i].toMap();
        if (row.value(QStringLiteral("state")).toString() == QStringLiteral("active")) {
            row.insert(QStringLiteral("state"), QStringLiteral("stopped"));
            QStringList notes = row.value(QStringLiteral("notes")).toStringList();
            const QString note = tr("连接已断开，任务已中断。");
            if (!notes.contains(note)) notes.append(note);
            row.insert(QStringLiteral("notes"), notes);
            m_tasks[i] = row;
            changed = true;
        }
    }
    if (changed) emit tasksChanged();
}

void AgentController::tickExpiry()
{
    const qint64 now = nowMs();
    bool replyDirty = false;
    if (!m_replyText.isEmpty() && m_replyExpiryMs > 0 && now >= m_replyExpiryMs) {
        m_replyText.clear();
        m_replyWarning = false;
        m_replyVoice = false;
        m_replyExpiryMs = 0;
        replyDirty = true;
    }
    if (!m_captionText.isEmpty() && m_captionExpiryMs > 0 && now >= m_captionExpiryMs) {
        m_captionText.clear();
        m_captionExpiryMs = 0;
        replyDirty = true;
    }
    if (replyDirty) emit replyChanged();

    bool overlayDirty = false;
    if (m_cursorVisible && m_cursorExpiryMs > 0 && now >= m_cursorExpiryMs) {
        m_cursorVisible = false;
        m_cursorExpiryMs = 0;
        overlayDirty = true;
    }
    if (!m_inkItems.isEmpty()) {
        QVariantList kept;
        kept.reserve(m_inkItems.size());
        for (const QVariant &v : m_inkItems) {
            if (v.toMap().value(QStringLiteral("expiresAt")).toLongLong() > now) {
                kept.append(v);
            } else {
                overlayDirty = true;
            }
        }
        if (overlayDirty) m_inkItems = std::move(kept);
    }
    if (!m_ripples.isEmpty()) {
        QVariantList kept;
        bool removed = false;
        for (const QVariant &v : m_ripples) {
            if (v.toMap().value(QStringLiteral("expiresAt")).toLongLong() > now) {
                kept.append(v);
            } else {
                removed = true;
            }
        }
        if (removed) {
            m_ripples = std::move(kept);
            overlayDirty = true;
        }
    }
    if (overlayDirty) emit overlayChanged();
}

void AgentController::sendText(const QString &text)
{
    const QString cleaned = text.trimmed();
    if (cleaned.isEmpty()) return;
    if (!m_remoteActive || !m_hostAvailable) {
        showSay(tr("当前未连接到被控端 MiniSkydive 服务，请连接后再试。"), true);
        return;
    }
    if (!m_sessionConnected) {
        hydrateRemoteConfig();
    }
    QJsonObject data;
    data.insert(QStringLiteral("text"), cleaned);
    QJsonObject msg;
    msg.insert(QStringLiteral("type"), QStringLiteral("input.text.append"));
    msg.insert(QStringLiteral("data"), data);
    sendWsJson(msg);
}

void AgentController::toggleLive()
{
    setLive(!m_liveOn);
}

void AgentController::setLive(bool on)
{
    if (!m_remoteActive || !m_hostAvailable) {
        if (on) showSay(tr("当前未连接到被控端 MiniSkydive 服务。"), true);
        return;
    }
    if (on && !m_sessionConnected) {
        hydrateRemoteConfig();
    }
    m_liveOn = on;
    if (m_sendLine) {
        m_sendLine(on ? QByteArrayLiteral("AI_MIC 1\n") : QByteArrayLiteral("AI_MIC 0\n"));
    }
    QJsonObject msg;
    msg.insert(QStringLiteral("type"), on ? QStringLiteral("live.start") : QStringLiteral("live.stop"));
    msg.insert(QStringLiteral("data"), QJsonObject{});
    sendWsJson(msg);
    if (!busy()) {
        m_statusLabel = on ? QStringLiteral("Listening") : QStringLiteral("Paused");
        m_statusDetail.clear();
    }
    emit stateChanged();
}

void AgentController::stopTask(bool pauseLive)
{
    stopNativeTts();
    if (!m_remoteActive || !m_hostAvailable) return;
    QJsonObject data;
    data.insert(QStringLiteral("scope"), pauseLive ? QStringLiteral("escape") : QStringLiteral("user"));
    QJsonObject msg;
    msg.insert(QStringLiteral("type"), QStringLiteral("computer.input.nack"));
    msg.insert(QStringLiteral("data"), data);
    sendWsJson(msg);
    if (pauseLive && m_liveOn) {
        m_liveOn = false;
        if (m_sendLine) m_sendLine(QByteArrayLiteral("AI_MIC 0\n"));
        m_statusLabel = QStringLiteral("Paused");
        m_statusDetail.clear();
        emit stateChanged();
    }
}

void AgentController::handleEscapeKey()
{
    const qint64 now = nowMs();
    const bool isDouble = (m_lastEscMs > 0 && (now - m_lastEscMs) <= 600);
    m_lastEscMs = now;
    stopTask(isDouble);
}

void AgentController::clearReply()
{
    if (m_replyText.isEmpty() && !m_replyWarning) return;
    m_replyText.clear();
    m_replyWarning = false;
    m_replyVoice = false;
    m_replyExpiryMs = 0;
    emit replyChanged();
}

void AgentController::clearCaption()
{
    if (m_captionText.isEmpty()) return;
    m_captionText.clear();
    m_captionExpiryMs = 0;
    emit replyChanged();
}

void AgentController::clearInk()
{
    if (m_inkItems.isEmpty() && !m_cursorVisible && m_ripples.isEmpty()) return;
    m_inkItems.clear();
    m_cursorVisible = false;
    m_cursorExpiryMs = 0;
    m_ripples.clear();
    emit overlayChanged();
}

void AgentController::clearCompletedTasks()
{
    QVariantList activeOnly;
    for (const QVariant &v : m_tasks) {
        if (v.toMap().value(QStringLiteral("state")).toString() == QStringLiteral("active")) {
            activeOnly.append(v);
        }
    }
    if (activeOnly.size() != m_tasks.size()) {
        m_tasks = std::move(activeOnly);
        emit tasksChanged();
    }
}

void AgentController::rerunTask(const QString &title)
{
    sendText(title);
}

void AgentController::setVirtualCursor(bool on)
{
    if (m_settings.virtualCursor == on) return;
    m_settings.virtualCursor = on;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    if (m_remoteActive && m_hostAvailable) {
        QJsonObject payload;
        payload.insert(QStringLiteral("virtual_cursor"), on);
        sendRpc(QStringLiteral("POST"), QStringLiteral("/v1/config"), payload);
    }
    emit settingsChanged();
    emit overlayChanged();
}

void AgentController::setRouteRepliesToCaptions(bool on)
{
    if (m_settings.routeRepliesToCaptions == on) return;
    m_settings.routeRepliesToCaptions = on;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    emit settingsChanged();
}

void AgentController::setTtsEnabled(bool on)
{
    if (m_settings.ttsEnabled == on) return;
    m_settings.ttsEnabled = on;
    if (!on) stopNativeTts();
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    if (m_remoteActive && m_hostAvailable) {
        QJsonObject tts;
        tts.insert(QStringLiteral("enabled"), on);
        QJsonObject payload;
        payload.insert(QStringLiteral("tts"), tts);
        sendRpc(QStringLiteral("POST"), QStringLiteral("/v1/config"), payload);
    }
    emit settingsChanged();
}

void AgentController::setDeviceTarget(const QString &target)
{
    const QString norm = (target == QStringLiteral("android")) ? QStringLiteral("android") : QStringLiteral("windows");
    if (m_settings.deviceTarget == norm) return;
    m_settings.deviceTarget = norm;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    if (m_remoteActive && m_hostAvailable) {
        QJsonObject dev;
        dev.insert(QStringLiteral("device_target"), norm);
        sendRpc(QStringLiteral("POST"), QStringLiteral("/v1/device"), dev);
    }
    emit settingsChanged();
}

void AgentController::setDisplayTarget(const QString &target)
{
    const QString norm = target.trimmed().isEmpty() ? QStringLiteral("auto") : target.trimmed();
    if (m_settings.displayTarget == norm) return;
    m_settings.displayTarget = norm;
    QSettings s(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_settings.save(s);
    if (m_remoteActive && m_hostAvailable) {
        QJsonObject payload;
        payload.insert(QStringLiteral("display_target"), norm);
        sendRpc(QStringLiteral("POST"), QStringLiteral("/v1/config"), payload);
    }
    emit settingsChanged();
}

void AgentController::saveConfig(const QString &dialect, const QString &url, const QString &model,
                                 const QString &apiKey, bool clearApiKey,
                                 const QString &asrMode, const QString &asrProfile,
                                 const QString &asrEndpoint, const QString &asrModel,
                                 const QString &asrApiKey, bool clearAsrApiKey,
                                 int captureMaxEdge, int captureJpegQuality, bool quick)
{
    if (!quick && (captureMaxEdge < 640 || captureMaxEdge > 3840 || captureJpegQuality < 30 || captureJpegQuality > 95)) {
        m_saveNoticeOk = false;
        m_saveNotice = tr("请输入整数，最长边 640–3840，质量 30–95。");
        emit settingsChanged();
        return;
    }

    if (dialect == QStringLiteral("deepseek") || dialect == QStringLiteral("openai_realtime")
        || dialect == QStringLiteral("gemini_live")) {
        m_settings.dialect = dialect;
    }
    m_settings.url = AgentSettings::cleanAsciiField(url);
    m_settings.model = AgentSettings::cleanAsciiField(model);
    if (clearApiKey) {
        m_settings.clearApiKey();
    } else if (!apiKey.trimmed().isEmpty()) {
        m_settings.setApiKey(apiKey);
    }

    if (asrMode == QStringLiteral("local") || asrMode == QStringLiteral("http")) {
        m_settings.asrMode = asrMode;
    }
    if (!asrProfile.trimmed().isEmpty()) {
        m_settings.asrProfile = asrProfile.trimmed();
    }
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

    if (m_remoteActive && m_hostAvailable) {
        m_saving = true;
        m_saveNotice = tr("正在应用…");
        m_saveNoticeOk = true;
        hydrateRemoteConfig();
    } else {
        m_saving = false;
        m_saveNoticeOk = true;
        m_saveNotice = tr("已保存到本机，连接后自动生效");
    }
    emit settingsChanged();
}

void AgentController::clearSaveNotice()
{
    if (m_saveNotice.isEmpty()) return;
    m_saveNotice.clear();
    emit settingsChanged();
}

void AgentController::speakNative(const QString &text, double rate)
{
    const quint64 gen = ++m_ttsGen;
#ifdef Q_OS_WIN
    const std::wstring wtext = text.toStdWString();
    const long sapiRate = std::clamp<long>(static_cast<long>((rate - 1.0) * 10.0), -10, 10);
    QObject *guard = this;
    QJsonObject startMsg;
    startMsg.insert(QStringLiteral("type"), QStringLiteral("tts.state"));
    startMsg.insert(QStringLiteral("data"), QJsonObject{{QStringLiteral("speaking"), true}});
    sendWsJson(startMsg);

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
                    QJsonObject doneMsg;
                    doneMsg.insert(QStringLiteral("type"), QStringLiteral("tts.state"));
                    doneMsg.insert(QStringLiteral("data"), QJsonObject{{QStringLiteral("speaking"), false}});
                    sendWsJson(doneMsg);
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
