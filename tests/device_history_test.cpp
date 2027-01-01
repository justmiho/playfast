#include "DeviceHistory.h"
#include "ServerSettings.h"

#include <QCoreApplication>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    if (!directory.isValid()) return 1;
    QSettings settings(directory.filePath("history.ini"), QSettings::IniFormat);
    DeviceHistory history;
    const QString first = QStringLiteral("012345678"), second = QStringLiteral("1234567890");
    const QString code = QStringLiteral("u7Abc92Z"), changed = QStringLiteral("87zyXyX8");
    const QByteArray fingerprint(64, 'a');
    const auto event = [&](const QString &id, const QByteArray &encodedHost = {}, const QByteArray &platform = {}) {
        QByteArray line = "PF_AUTHENTICATED " + id.toLatin1() + ' ' + fingerprint;
        if (!encodedHost.isEmpty() || !platform.isEmpty()) {
            line += ' ';
            line += encodedHost.isEmpty() ? QByteArrayLiteral("-") : encodedHost;
            if (!platform.isEmpty())
                line += ' ' + platform;
        }
        return line + "\r\n";
    };
    if (DeviceHistory::validId("000000000") || DeviceHistory::validId("123456") || DeviceHistory::validId("12345678")
        || DeviceHistory::validCode("abcdefg!")
        || DeviceHistory::normalizePlatform("Windows") != QStringLiteral("windows")
        || DeviceHistory::normalizePlatform("mac") != QStringLiteral("macos")
        || DeviceHistory::normalizePlatform("Android") != QStringLiteral("android")
        || DeviceHistory::normalizePlatform("iOS") != QStringLiteral("ios")
        || !DeviceHistory::normalizePlatform("unknown").isEmpty()
        || DeviceHistory::normalizeCodec("H.264") != QStringLiteral("h264")
        || DeviceHistory::normalizeCodec("avc") != QStringLiteral("h264")
        || DeviceHistory::normalizeCodec("H.265") != QStringLiteral("hevc")
        || DeviceHistory::normalizeCodec("HEVC") != QStringLiteral("hevc")
        || DeviceHistory::normalizeCodec("AV1") != QStringLiteral("av1")
        || !DeviceHistory::normalizeCodec("vp9").isEmpty()
        || !DeviceHistory::normalizeCodec(QString()).isEmpty()
        || history.setPreferredFormat(first, QStringLiteral("hevc"), true)
        || history.confirm(first, code, "started") || history.confirm(first, code, event(second))
        || history.confirm(first, code, "PF_AUTHENTICATED 012345678 bad-fingerprint")
        || history.confirm(first, code, event(first), QString(64, 'b')) || !history.model().isEmpty()) return 2;
    if (!history.confirm(first, code, event(first, "Studio%20PC", "windows"))
        || !history.confirm(second, code, event(second, {}, "mac"))
        || history.setPreferredFormat(first, QStringLiteral("vp9"), false)
        || !history.setPreferredFormat(first, QStringLiteral("H.265"), true)
        || history.setPreferredFormat(first, QStringLiteral("hevc"), true)
        || !history.setPreferredFormat(second, QStringLiteral("av1"), false)
        || !history.setPreferredFormat(second, QStringLiteral("H.264"), false)
        || !history.confirm(first, changed, event(first)) || history.model().size() != 2) return 3;
    const auto firstRow = history.model().first().toMap();
    const auto secondRow = history.model().at(1).toMap();
    if (firstRow.value("deviceId") != first || firstRow.value("hostName") != QStringLiteral("Studio PC")
        || firstRow.value("platform") != QStringLiteral("windows")
        || secondRow.value("hostName").toString().size() != 0
        || secondRow.value("platform") != QStringLiteral("macos")
        || firstRow.size() != 7 || firstRow.value("hasUnlockSecret").toBool()
        || firstRow.contains("unlockSecret") || firstRow.contains("credential")
        || history.find(first)->pairingCode() != changed
        || history.find(first)->preferredCodec != QStringLiteral("hevc")
        || !history.find(first)->preferredChroma444
        || history.find(second)->preferredCodec != QStringLiteral("h264")
        || history.find(second)->preferredChroma444) return 4;
    history.save(settings);
    settings.sync();
    QFile file(settings.fileName());
    if (!file.open(QIODevice::ReadOnly)) return 5;
    const auto saved = file.readAll();
    if (saved.contains(changed.toUtf8()) || saved.contains(code.toUtf8())) return 6;
    DeviceHistory restored;
    restored.load(settings);
    const auto *device = restored.find(first);
    const auto *macDevice = restored.find(second);
    if (!device || device->hostName != QStringLiteral("Studio PC") || device->platform != QStringLiteral("windows")
        || device->preferredCodec != QStringLiteral("hevc") || !device->preferredChroma444
        || !macDevice || macDevice->platform != QStringLiteral("macos")
        || macDevice->preferredCodec != QStringLiteral("h264") || macDevice->preferredChroma444
        || restored.model() != history.model()
        || device->fingerprint != QString::fromLatin1(fingerprint)) return 7;
#ifdef Q_OS_WIN
    if (device->pairingCode() != changed) return 8;
    if (restored.invalidateCode(first, device->fingerprint, code)
        || !restored.invalidateCode(first, device->fingerprint, changed) || !device->pairingCode().isEmpty()) return 9;
    restored.save(settings);
    restored.load(settings);
    if (!restored.find(first) || !restored.find(first)->pairingCode().isEmpty()
        || restored.find(first)->preferredCodec != QStringLiteral("hevc")
        || !restored.find(first)->preferredChroma444
        || restored.model().size() != 2) return 10;
    // Local DPAPI unlock credential must round-trip without leaking plaintext to disk.
    const QString unlockPass = QStringLiteral("MySecret!Unlock#2026");
    if (!restored.setUnlockCredential(first, unlockPass, QStringLiteral("password"), true)) return 32;
    restored.save(settings);
    settings.sync();
    {
        QFile unlockFile(settings.fileName());
        if (!unlockFile.open(QIODevice::ReadOnly) || unlockFile.readAll().contains(unlockPass.toUtf8())) return 33;
    }
    DeviceHistory unlockRestored;
    unlockRestored.load(settings);
    const auto *uDev = unlockRestored.find(first);
    if (!uDev || !uDev->hasUnlockSecret() || uDev->unlockSecret() != unlockPass
        || uDev->unlockKind != QStringLiteral("password") || !uDev->autoUnlock) return 34;
    if (!unlockRestored.clearUnlockCredential(first) || unlockRestored.find(first)->hasUnlockSecret()) return 35;
#else
    if (!device->pairingCode().isEmpty()) return 8;
#endif
    if (restored.remove(QStringLiteral("999999999")) || restored.model().size() != 2) return 11;
    if (!restored.remove(first) || restored.find(first) != nullptr || restored.model().size() != 1
        || restored.model().first().toMap().value("deviceId") != second) return 12;
    restored.save(settings);
    settings.sync();
    DeviceHistory afterRemove;
    afterRemove.load(settings);
    if (afterRemove.find(first) != nullptr || afterRemove.find(second) == nullptr || afterRemove.model().size() != 1
        || afterRemove.find(second)->preferredCodec != QStringLiteral("h264")
        || afterRemove.find(second)->preferredChroma444)
        return 13;
    // Re-confirming a deleted device must start fresh with no stale saved format.
    if (!afterRemove.confirm(first, code, event(first, "Studio%20PC", "windows"))
        || !afterRemove.find(first)->preferredCodec.isEmpty()
        || afterRemove.find(first)->preferredChroma444
        || !afterRemove.remove(first))
        return 14;
    if (!afterRemove.remove(second) || !afterRemove.model().isEmpty()) return 15;
    afterRemove.save(settings);
    settings.sync();
    DeviceHistory afterRemoveAll;
    afterRemoveAll.load(settings);
    if (!afterRemoveAll.model().isEmpty()) return 16;

    // Backwards compatibility: legacy entries without preferredCodec/preferredChroma444 load cleanly.
    QSettings legacySettings(directory.filePath("legacy.ini"), QSettings::IniFormat);
    QVariantMap legacyRow;
    legacyRow.insert(QStringLiteral("deviceId"), first);
    legacyRow.insert(QStringLiteral("hostName"), QStringLiteral("Legacy PC"));
    legacyRow.insert(QStringLiteral("platform"), QStringLiteral("windows"));
    legacyRow.insert(QStringLiteral("fingerprint"), QString::fromLatin1(fingerprint));
    legacyRow.insert(QStringLiteral("lastConnected"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    legacySettings.setValue(QStringLiteral("history/devicesV1"), QVariantList{legacyRow});
    legacySettings.sync();
    DeviceHistory legacyLoaded;
    legacyLoaded.load(legacySettings);
    const auto *legacyDevice = legacyLoaded.find(first);
    if (!legacyDevice || legacyDevice->hostName != QStringLiteral("Legacy PC")
        || !legacyDevice->preferredCodec.isEmpty() || legacyDevice->preferredChroma444)
        return 17;
    QSettings wan(directory.filePath("wan.ini"), QSettings::IniFormat);
    const QString secret = "pfk_0123456789abcdef0123456789abcdef";
    for (bool embedded : {false, true}) {
        wan.clear();
        wan.setValue("wan/serverAddress", (embedded ? secret + "@" : QString()) + "127.0.0.1:36111");
        if (!embedded)
            wan.setValue("wan/serverKey", secret);
        QString host, key;
        if (!ServerSettings::load(wan, host, key) || host != "127.0.0.1:36111" || key != secret
            || wan.contains("wan/serverKey") || !wan.contains("wan/serverKeyProtected")) return 18;
        QFile wanFile(wan.fileName());
        if (!wanFile.open(QIODevice::ReadOnly) || wanFile.readAll().contains(secret.toUtf8())) return 19;
        wanFile.close();
        key.clear();
        if (!ServerSettings::load(wan, host, key) || key != secret) return 20;
        wan.setValue("wan/serverAddress", "different-server");
        if (ServerSettings::load(wan, host, key)) return 21;
        wan.setValue("wan/serverKeyProtected", "invalid blob");
        if (ServerSettings::load(wan, host, key)) return 22;
        if (!ServerSettings::save(wan, {}, {}) || wan.contains("wan/serverKeyProtected")) return 23;
    }

    // Effective server resolution: user settings stay empty when falling back to built-in server,
    // user override wins over built-in, and empty built-in yields no configured server.
    {
        QSettings emptyWan(directory.filePath("wan_empty.ini"), QSettings::IniFormat);
        QString userHost, userKey;
        if (!ServerSettings::load(emptyWan, userHost, userKey) || !userHost.isEmpty() || !userKey.isEmpty())
            return 24;

        QString effHost, effKey;
        bool usingBuiltin = true;
        if (ServerSettings::resolveEffective(userHost, userKey, QString(), QString(), effHost, effKey, usingBuiltin)
            || !effHost.isEmpty() || !effKey.isEmpty() || usingBuiltin)
            return 25;

        const QString builtinHost = QStringLiteral("builtin.example.com:36881");
        const QString builtinSecret = QStringLiteral("pfk_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
        if (!ServerSettings::resolveEffective(userHost, userKey, builtinHost, builtinSecret, effHost, effKey,
                                              usingBuiltin)
            || effHost != builtinHost || effKey != builtinSecret || !usingBuiltin)
            return 26;

        const QString customHost = QStringLiteral("custom.example.com:36881");
        if (!ServerSettings::save(emptyWan, customHost, secret)
            || !ServerSettings::load(emptyWan, userHost, userKey)
            || userHost != customHost || userKey != secret)
            return 27;

        if (!ServerSettings::resolveEffective(userHost, userKey, builtinHost, builtinSecret, effHost, effKey,
                                              usingBuiltin)
            || effHost != customHost || effKey != secret || usingBuiltin)
            return 28;

        if (!ServerSettings::save(emptyWan, {}, {})
            || !ServerSettings::load(emptyWan, userHost, userKey)
            || !userHost.isEmpty() || !userKey.isEmpty())
            return 29;

        if (!ServerSettings::resolveEffective(userHost, userKey, builtinHost, builtinSecret, effHost, effKey,
                                              usingBuiltin)
            || effHost != builtinHost || effKey != builtinSecret || !usingBuiltin)
            return 30;

        if (ServerSettings::hasBuiltin()
            != (!ServerSettings::builtinAddress().isEmpty() && !ServerSettings::builtinKey().isEmpty()))
            return 31;
    }
    return 0;
}
