#pragma once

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
        QString pairingCode() const;
    };

    static bool validId(const QString &id);
    static bool validCode(const QString &code);
    static QString normalizePlatform(const QString &raw);
    static QString normalizeCodec(const QString &raw);
    bool confirm(const QString &expectedId, const QString &code, const QByteArray &event, const QString &expectedFingerprint = {});
    bool setPreferredFormat(const QString &id, const QString &codec, bool chroma444);
    bool invalidateCode(const QString &id, const QString &fingerprint, const QString &attemptedCode);
    bool remove(const QString &id);
    const Device *find(const QString &id) const;
    QVariantList model() const;
    void load(const QSettings &settings);
    void save(QSettings &settings) const;

private:
    QList<Device> m_devices;
};
