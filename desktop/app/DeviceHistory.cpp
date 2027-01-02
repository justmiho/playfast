#include "DeviceHistory.h"
#include "CredentialBlob.h"

#include <QSettings>

namespace {
const QString settingsKey = QStringLiteral("history/devicesV1");

QByteArray pairingContext(const QString &id, const QString &fingerprint)
{
    return (QStringLiteral("playfast/") + id + '/' + fingerprint).toLatin1();
}

QByteArray unlockContext(const QString &id, const QString &fingerprint)
{
    return (QStringLiteral("playfast/unlock/") + id + '/' + fingerprint).toLatin1();
}

void syncRecordToStore(pf::client::DeviceHistoryStore &store, const QList<DeviceHistory::Device> &devices)
{
    store.clear();
    for (qsizetype i = devices.size() - 1; i >= 0; --i) {
        const auto &d = devices[i];
        pf::client::SavedDeviceRecord rec;
        rec.device_id = d.id.toStdString();
        rec.host_name = d.hostName.toStdString();
        rec.platform = d.platform.toStdString();
        rec.cert_fingerprint = d.fingerprint.toStdString();
        rec.last_connected_epoch_ms = d.lastConnected.isValid() ? d.lastConnected.toMSecsSinceEpoch() : 0;
        rec.preferred_codec = d.preferredCodec.toStdString();
        rec.preferred_chroma_444 = d.preferredChroma444;
        rec.last_direct_address = d.lastDirectAddress.toStdString();
        rec.encrypted_unlock_secret = d.protectedUnlockSecret.isEmpty()
            ? (d.sessionOnlyUnlockSecret.isEmpty() ? std::string() : std::string("mem"))
            : d.protectedUnlockSecret.toBase64().toStdString();
        rec.unlock_kind = d.unlockKind.toStdString();
        rec.auto_unlock = d.autoUnlock;
        store.upsert_confirmed(rec, false);
    }
}
}

void DeviceHistory::syncStore()
{
    syncRecordToStore(m_store, m_devices);
}

bool DeviceHistory::validId(const QString &id)
{
    return pf::client::is_valid_device_id_strict(id.toStdString());
}

bool DeviceHistory::validCode(const QString &code)
{
    return pf::client::is_valid_access_code(code.toStdString());
}

bool DeviceHistory::validOwnerSecret(const QString &code)
{
    if (code.size() != 32 || !code.startsWith(QStringLiteral("pfo_")))
        return false;
    for (qsizetype i = 4; i < code.size(); ++i) {
        const ushort ch = code.at(i).unicode();
        const bool ok = (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
        if (!ok)
            return false;
    }
    return true;
}

QString DeviceHistory::normalizePlatform(const QString &raw)
{
    return QString::fromStdString(pf::client::normalize_platform(raw.toStdString(), ""));
}

QString DeviceHistory::normalizeCodec(const QString &raw)
{
    return QString::fromStdString(pf::client::normalize_codec_name(raw.toStdString()));
}

QString DeviceHistory::normalizeUnlockKind(const QString &raw)
{
    return QString::fromStdString(pf::client::normalize_unlock_kind(raw.toStdString()));
}

QString DeviceHistory::Device::pairingCode() const
{
    if (protectedCode.isEmpty())
        return sessionOnlyCode;
    const QString code = QString::fromLatin1(credentialBlob(protectedCode, pairingContext(id, fingerprint), false));
    return DeviceHistory::validCode(code) ? code : QString();
}

bool DeviceHistory::Device::hasUnlockSecret() const
{
    return !protectedUnlockSecret.isEmpty() || !sessionOnlyUnlockSecret.isEmpty();
}

QString DeviceHistory::Device::unlockSecret() const
{
    if (protectedUnlockSecret.isEmpty())
        return sessionOnlyUnlockSecret;
    QByteArray plain = credentialBlob(protectedUnlockSecret, unlockContext(id, fingerprint), false);
    const QString out = QString::fromUtf8(plain);
    if (!plain.isEmpty()) {
        std::fill(plain.begin(), plain.end(), '\0');
    }
    return pf::client::is_valid_unlock_secret(out.toUtf8().toStdString()) ? out : QString();
}

bool DeviceHistory::confirm(const QString &expectedId, const QString &code, const QByteArray &event, const QString &expectedFingerprint)
{
    const auto peer = pf::client::parse_authenticated_event(std::string_view(event.constData(), static_cast<size_t>(event.size())));
    const bool isPairingCode = validCode(code);
    const bool isOwnerSecret = !isPairingCode && validOwnerSecret(code);
    if (!peer || !validId(expectedId) || QString::fromStdString(peer->device_id) != expectedId
        || (!isPairingCode && !isOwnerSecret))
        return false;
    const QString fingerprint = QString::fromStdString(peer->cert_fingerprint);
    if (!expectedFingerprint.isEmpty() && fingerprint != expectedFingerprint)
        return false;

    QString hostName = QString::fromStdString(peer->host_name);
    QString platform = QString::fromStdString(peer->platform);
    QByteArray existingProtectedCode;
    QString existingSessionOnlyCode;
    QString preferredCodec;
    bool preferredChroma444 = false;
    QString lastDirectAddress;
    QByteArray protectedUnlockSecret;
    QString sessionOnlyUnlockSecret;
    QString unlockKind = QStringLiteral("password");
    bool autoUnlock = true;
    if (const auto *existing = find(expectedId); existing && existing->fingerprint == fingerprint) {
        if (hostName.isEmpty())
            hostName = existing->hostName;
        if (platform.isEmpty())
            platform = existing->platform;
        existingProtectedCode = existing->protectedCode;
        existingSessionOnlyCode = existing->sessionOnlyCode;
        preferredCodec = existing->preferredCodec;
        preferredChroma444 = existing->preferredChroma444;
        lastDirectAddress = existing->lastDirectAddress;
        protectedUnlockSecret = existing->protectedUnlockSecret;
        sessionOnlyUnlockSecret = existing->sessionOnlyUnlockSecret;
        unlockKind = existing->unlockKind;
        autoUnlock = existing->autoUnlock;
    }

    m_devices.removeIf([&](const Device &device) { return device.id == expectedId; });
    QByteArray nextProtectedCode = existingProtectedCode;
    QString nextSessionOnlyCode = existingSessionOnlyCode;
    if (isPairingCode) {
        nextProtectedCode = credentialBlob(code.toLatin1(), pairingContext(expectedId, fingerprint), true);
        nextSessionOnlyCode = nextProtectedCode.isEmpty() ? code : QString();
    }
    m_devices.prepend({expectedId, hostName, platform, fingerprint, QDateTime::currentDateTimeUtc(),
                       nextProtectedCode, nextSessionOnlyCode, preferredCodec, preferredChroma444,
                       lastDirectAddress, protectedUnlockSecret, sessionOnlyUnlockSecret, unlockKind, autoUnlock});
    if (m_devices.size() > static_cast<qsizetype>(pf::client::kMaxSavedDevices))
        m_devices.removeLast();
    syncStore();
    return true;
}

void DeviceHistory::ensureAccountDeviceShell(const QString &id, const QString &hostName, const QString &platform,
                                             const QString &fingerprint)
{
    if (!validId(id) || fingerprint.isEmpty()) {
        return;
    }
    for (Device &d : m_devices) {
        if (d.id == id) {
            if (!hostName.isEmpty()) {
                d.hostName = hostName;
            }
            if (!platform.isEmpty()) {
                d.platform = normalizePlatform(platform);
            }
            if (d.fingerprint != fingerprint) {
                d.fingerprint = fingerprint;
                d.protectedCode.clear();
                d.sessionOnlyCode.clear();
            }
            syncStore();
            return;
        }
    }
    m_devices.append({id, hostName, normalizePlatform(platform), fingerprint, QDateTime(), {}, {}, {}, false, {}, {},
                      {}, QStringLiteral("password"), true});
    if (m_devices.size() > static_cast<qsizetype>(pf::client::kMaxSavedDevices)) {
        m_devices.removeLast();
    }
    syncStore();
}

bool DeviceHistory::setPreferredFormat(const QString &id, const QString &codec, bool chroma444)
{
    const QString normalized = normalizeCodec(codec);
    if (normalized.isEmpty())
        return false;
    for (Device &device : m_devices) {
        if (device.id == id) {
            if (device.preferredCodec == normalized && device.preferredChroma444 == chroma444)
                return false;
            device.preferredCodec = normalized;
            device.preferredChroma444 = chroma444;
            syncStore();
            return true;
        }
    }
    return false;
}

bool DeviceHistory::setDirectAddress(const QString &id, const QString &directAddress)
{
    const QString clean = directAddress.trimmed();
    if (!pf::client::is_valid_direct_ip_target(clean.toStdString()))
        return false;
    for (Device &device : m_devices) {
        if (device.id == id) {
            if (device.lastDirectAddress == clean)
                return false;
            device.lastDirectAddress = clean;
            syncStore();
            return true;
        }
    }
    return false;
}

bool DeviceHistory::setUnlockCredential(const QString &id, const QString &plainSecret, const QString &kind,
                                        bool autoUnlock)
{
    const QString normKind = normalizeUnlockKind(kind);
    for (Device &device : m_devices) {
        if (device.id == id) {
            if (!plainSecret.isEmpty()) {
                QByteArray utf8 = plainSecret.toUtf8();
                if (!pf::client::is_valid_unlock_secret(std::string_view(utf8.constData(), static_cast<size_t>(utf8.size())))) {
                    std::fill(utf8.begin(), utf8.end(), '\0');
                    return false;
                }
                const QByteArray enc = credentialBlob(utf8, unlockContext(device.id, device.fingerprint), true);
                std::fill(utf8.begin(), utf8.end(), '\0');
                device.protectedUnlockSecret = enc;
                device.sessionOnlyUnlockSecret = enc.isEmpty() ? plainSecret : QString();
            } else if (!device.hasUnlockSecret()) {
                return false;
            }
            device.unlockKind = normKind;
            device.autoUnlock = autoUnlock;
            syncStore();
            return true;
        }
    }
    return false;
}

bool DeviceHistory::clearUnlockCredential(const QString &id)
{
    for (Device &device : m_devices) {
        if (device.id == id) {
            const bool had = device.hasUnlockSecret();
            device.protectedUnlockSecret.clear();
            device.sessionOnlyUnlockSecret.clear();
            device.unlockKind = QStringLiteral("password");
            device.autoUnlock = true;
            if (had) {
                syncStore();
            }
            return had;
        }
    }
    return false;
}

bool DeviceHistory::invalidateCode(const QString &id, const QString &fingerprint, const QString &attemptedCode)
{
    for (Device &device : m_devices) {
        if (device.id == id && device.fingerprint == fingerprint && device.pairingCode() == attemptedCode) {
            device.protectedCode.clear();
            device.sessionOnlyCode.clear();
            return true;
        }
    }
    return false;
}

bool DeviceHistory::remove(const QString &id)
{
    const bool removed = m_devices.removeIf([&](const Device &device) { return device.id == id; }) > 0;
    if (removed) {
        syncStore();
    }
    return removed;
}

const DeviceHistory::Device *DeviceHistory::find(const QString &id) const
{
    for (const Device &device : m_devices) {
        if (device.id == id)
            return &device;
    }
    return nullptr;
}

pf::client::ReconnectRoute DeviceHistory::resolveReconnectRoute(const QString &id, bool hasConfiguredServer) const
{
    return m_store.resolve_reconnect_route(id.toStdString(), hasConfiguredServer);
}

QVariantList DeviceHistory::model() const
{
    QVariantList result;
    for (const Device &device : m_devices) {
        result.append(QVariantMap{{"deviceId", device.id},
                                  {"hostName", device.hostName},
                                  {"platform", device.platform},
                                  {"lastConnected", device.lastConnected.toLocalTime()},
                                  {"hasSavedPairingCode", !device.pairingCode().isEmpty()},
                                  {"lastDirectAddress", device.lastDirectAddress},
                                  {"hasUnlockSecret", device.hasUnlockSecret()},
                                  {"unlockKind", device.unlockKind},
                                  {"autoUnlock", device.autoUnlock}});
    }
    return result;
}

void DeviceHistory::load(const QSettings &settings)
{
    m_devices.clear();
    const QVariantList entries = settings.value(settingsKey).toList();
    for (const QVariant &entry : entries) {
        const QVariantMap row = entry.toMap();
        const QString id = row.value("deviceId").toString();
        const QString hostName = QString::fromStdString(pf::client::sanitize_host_name(row.value("hostName").toString().toStdString()));
        const QString platform = normalizePlatform(row.value("platform").toString());
        const QString fingerprint = row.value("fingerprint").toString();
        if (!validId(id) || !pf::client::is_valid_cert_fingerprint(fingerprint.toStdString(), false) || find(id))
            continue;
        const QString preferredCodec = normalizeCodec(row.value("preferredCodec").toString());
        const bool preferredChroma444 = !preferredCodec.isEmpty() && row.value("preferredChroma444").toBool();
        const QString directAddr = row.value("directAddress").toString().trimmed();
        const QByteArray unlockBlob = row.value("unlockCredential").toByteArray();
        const QString unlockKind = normalizeUnlockKind(row.value("unlockKind", QStringLiteral("password")).toString());
        const bool autoUnlock = row.value("autoUnlock", true).toBool();
        m_devices.append({id, hostName, platform, fingerprint, row.value("lastConnected").toDateTime(),
                          row.value("credential").toByteArray(), {}, preferredCodec, preferredChroma444, directAddr,
                          unlockBlob, {}, unlockKind, autoUnlock});
        if (m_devices.size() == static_cast<qsizetype>(pf::client::kMaxSavedDevices))
            break;
    }
    syncStore();
}

void DeviceHistory::save(QSettings &settings) const
{
    QVariantList entries;
    for (const Device &device : m_devices) {
        QVariantMap row{{"deviceId", device.id},
                        {"hostName", device.hostName},
                        {"platform", device.platform},
                        {"fingerprint", device.fingerprint},
                        {"lastConnected", device.lastConnected},
                        {"credential", device.protectedCode}};
        if (!device.preferredCodec.isEmpty()) {
            row.insert(QStringLiteral("preferredCodec"), device.preferredCodec);
            row.insert(QStringLiteral("preferredChroma444"), device.preferredChroma444);
        }
        if (!device.lastDirectAddress.isEmpty()) {
            row.insert(QStringLiteral("directAddress"), device.lastDirectAddress);
        }
        if (!device.protectedUnlockSecret.isEmpty()) {
            row.insert(QStringLiteral("unlockCredential"), device.protectedUnlockSecret);
            row.insert(QStringLiteral("unlockKind"), device.unlockKind);
            row.insert(QStringLiteral("autoUnlock"), device.autoUnlock);
        }
        entries.append(row);
    }
    settings.setValue(settingsKey, entries);
}
