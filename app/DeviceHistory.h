#pragma once

#include "playfast/client_common.h"

#include <QDateTime>
#include <QList>
#include <QString>
#include <QVariantList>

class QSettings;

class DeviceHistory
{
public:
    struct Device {
        QString id;
        QString hostName;
        QString platform;
        QString fingerprint;
        QDateTime lastConnected;
        QByteArray protectedCode;
        QString sessionOnlyCode;
        QString preferredCodec;
        bool preferredChroma444 = false;
        QString lastDirectAddress;
        QByteArray protectedUnlockSecret;
        QString sessionOnlyUnlockSecret;
        QString unlockKind = QStringLiteral("password");
        bool autoUnlock = true;
        QString pairingCode() const;
        bool hasUnlockSecret() const;
        QString unlockSecret() const;
    };

    static bool validId(const QString &id);
    static bool validCode(const QString &code);
    static bool validOwnerSecret(const QString &code);
    static QString normalizePlatform(const QString &raw);
    static QString normalizeCodec(const QString &raw);
    static QString normalizeUnlockKind(const QString &raw);
    bool confirm(const QString &expectedId, const QString &code, const QByteArray &event, const QString &expectedFingerprint = {});
    void ensureAccountDeviceShell(const QString &id, const QString &hostName, const QString &platform,
                                  const QString &fingerprint);
    bool setPreferredFormat(const QString &id, const QString &codec, bool chroma444);
    bool setDirectAddress(const QString &id, const QString &directAddress);
    bool setUnlockCredential(const QString &id, const QString &plainSecret, const QString &kind, bool autoUnlock);
    bool clearUnlockCredential(const QString &id);
    bool invalidateCode(const QString &id, const QString &fingerprint, const QString &attemptedCode);
    bool remove(const QString &id);
    const Device *find(const QString &id) const;
    pf::client::ReconnectRoute resolveReconnectRoute(const QString &id, bool hasConfiguredServer) const;
    QVariantList model() const;
    void load(const QSettings &settings);
    void save(QSettings &settings) const;

private:
    void syncStore();

    pf::client::DeviceHistoryStore m_store;
    QList<Device> m_devices;
};
