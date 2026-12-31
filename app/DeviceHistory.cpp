#include "DeviceHistory.h"
#include "CredentialBlob.h"

#include <QRegularExpression>
#include <QSettings>
#include <QUrl>

namespace {
constexpr int maxDevices = 32;
const QString settingsKey = QStringLiteral("history/devicesV1");

bool validFingerprint(const QString &fingerprint)
{
    static const QRegularExpression pattern(QStringLiteral("\\A[0-9a-f]{64}\\z"));
    return pattern.match(fingerprint).hasMatch();
}

QString sanitizeHostName(const QString &raw)
{
    QString cleaned;
    cleaned.reserve(raw.size());
    for (const QChar ch : raw) {
        if (!ch.isNull() && ch.unicode() >= 0x20 && ch.unicode() != 0x7F) {
            cleaned.append(ch);
        }
    }
    cleaned = cleaned.trimmed();
    if (cleaned.size() > 128) {
        cleaned.truncate(128);
    }
    return cleaned;
}

QByteArray pairingContext(const QString &id, const QString &fingerprint)
{
    return (QStringLiteral("playfast/") + id + '/' + fingerprint).toLatin1();
}
}

bool DeviceHistory::validId(const QString &id)
{
    static const QRegularExpression pattern(QStringLiteral("\\A(?!0+\\z)[0-9]{9,32}\\z"));
    return pattern.match(id).hasMatch();
}

bool DeviceHistory::validCode(const QString &code)
{
    static const QRegularExpression pattern(QStringLiteral("\\A[0-9A-Za-z]{8}\\z"));
    return pattern.match(code).hasMatch();
}

QString DeviceHistory::normalizePlatform(const QString &raw)
{
    const QString lower = raw.trimmed().toLower();
    if (lower == QStringLiteral("windows") || lower == QStringLiteral("win") || lower == QStringLiteral("win32"))
        return QStringLiteral("windows");
    if (lower == QStringLiteral("macos") || lower == QStringLiteral("mac") || lower == QStringLiteral("osx")
        || lower == QStringLiteral("darwin"))
        return QStringLiteral("macos");
    if (lower == QStringLiteral("android"))
        return QStringLiteral("android");
    if (lower == QStringLiteral("ios") || lower == QStringLiteral("ipados") || lower == QStringLiteral("iphoneos"))
        return QStringLiteral("ios");
    return {};
}

QString DeviceHistory::normalizeCodec(const QString &raw)
{
    const QString lower = raw.trimmed().toLower();
    if (lower == QStringLiteral("h264") || lower == QStringLiteral("h.264") || lower == QStringLiteral("avc"))
        return QStringLiteral("h264");
    if (lower == QStringLiteral("hevc") || lower == QStringLiteral("h265") || lower == QStringLiteral("h.265"))
        return QStringLiteral("hevc");
    if (lower == QStringLiteral("av1"))
        return QStringLiteral("av1");
    return {};
}

QString DeviceHistory::Device::pairingCode() const
{
    if (protectedCode.isEmpty())
        return sessionOnlyCode;
    const QString code = QString::fromLatin1(credentialBlob(protectedCode, pairingContext(id, fingerprint), false));
    return DeviceHistory::validCode(code) ? code : QString();
}

bool DeviceHistory::confirm(const QString &expectedId, const QString &code, const QByteArray &event, const QString &expectedFingerprint)
{
    const auto parts = event.trimmed().split(' ');
    if (parts.size() < 3 || parts.size() > 5 || parts[0] != "PF_AUTHENTICATED" || !validId(expectedId)
        || parts[1] != expectedId.toLatin1() || !validCode(code))
        return false;
    const QString fingerprint = QString::fromLatin1(parts[2]);
    if (!validFingerprint(fingerprint) || (!expectedFingerprint.isEmpty() && fingerprint != expectedFingerprint))
        return false;
    QString hostName = (parts.size() >= 4 && parts[3] != "-")
        ? sanitizeHostName(QUrl::fromPercentEncoding(parts[3]))
        : QString();
    QString platform = parts.size() == 5
        ? normalizePlatform(QUrl::fromPercentEncoding(parts[4]))
        : QString();
    QString preferredCodec;
    bool preferredChroma444 = false;
    if (const auto *existing = find(expectedId); existing && existing->fingerprint == fingerprint) {
        if (hostName.isEmpty())
            hostName = existing->hostName;
        if (platform.isEmpty())
            platform = existing->platform;
        preferredCodec = existing->preferredCodec;
        preferredChroma444 = existing->preferredChroma444;
    }
    m_devices.removeIf([&](const Device &device) { return device.id == expectedId; });
    const auto secret = credentialBlob(code.toLatin1(), pairingContext(expectedId, fingerprint), true);
    m_devices.prepend({expectedId, hostName, platform, fingerprint, QDateTime::currentDateTimeUtc(), secret,
                       secret.isEmpty() ? code : QString(), preferredCodec, preferredChroma444});
    if (m_devices.size() > maxDevices)
        m_devices.removeLast();
    return true;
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
            return true;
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
    return m_devices.removeIf([&](const Device &device) { return device.id == id; }) > 0;
}

const DeviceHistory::Device *DeviceHistory::find(const QString &id) const
{
    for (const Device &device : m_devices) {
        if (device.id == id)
            return &device;
    }
    return nullptr;
}

QVariantList DeviceHistory::model() const
{
    QVariantList result;
    for (const Device &device : m_devices) {
        result.append(QVariantMap{{"deviceId", device.id},
                                  {"hostName", device.hostName},
                                  {"platform", device.platform},
                                  {"lastConnected", device.lastConnected.toLocalTime()}});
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
        const QString hostName = sanitizeHostName(row.value("hostName").toString());
        const QString platform = normalizePlatform(row.value("platform").toString());
        const QString fingerprint = row.value("fingerprint").toString();
        if (!validId(id) || !validFingerprint(fingerprint) || find(id))
            continue;
        const QString preferredCodec = normalizeCodec(row.value("preferredCodec").toString());
        const bool preferredChroma444 = !preferredCodec.isEmpty() && row.value("preferredChroma444").toBool();
        m_devices.append({id, hostName, platform, fingerprint, row.value("lastConnected").toDateTime(),
                          row.value("credential").toByteArray(), {}, preferredCodec, preferredChroma444});
        if (m_devices.size() == maxDevices)
            break;
    }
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
        entries.append(row);
    }
    settings.setValue(settingsKey, entries);
}
