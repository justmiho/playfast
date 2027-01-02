#pragma once

#include "CredentialBlob.h"
#include "playfast/builtin_server.h"
#include "playfast/client_common.h"
#include "playfast/server_key.h"

#include <QSettings>
#include <string>
#include <utility>

namespace ServerSettings {

struct AccountConfig {
    QString serverHost;
    quint16 httpsPort = 443;
    quint16 udpPort = 36881;
    QString httpsAddress;             // 规范化服务器地址（如 "pf.example.com" 或 "http://127.0.0.1:36882"）
    QString udpServerAddress;         // "<host>:<udpPort>"
    QString username;
    QString role;
    QString sessionToken;             // DPAPI protected on disk
    QString controllerSignalToken;    // DPAPI protected on disk (pfc_...)
    QString hostDeviceSignalToken;    // DPAPI protected on disk (pfc_...)
    QString accountE2eeKeyHex;        // DPAPI protected on disk (64 lowercase hex)

    bool isLoggedIn() const
    {
        return !serverHost.isEmpty() && !httpsAddress.isEmpty() && !sessionToken.isEmpty()
            && !controllerSignalToken.isEmpty();
    }
};

inline QString builtinAddress()
{
    const auto addr = pf::builtin_server_address();
    return QString::fromUtf8(addr.data(), static_cast<qsizetype>(addr.size()));
}

inline bool hasBuiltin()
{
    return pf::has_builtin_server();
}

inline void clearAccount(QSettings &settings)
{
    settings.remove(QStringLiteral("wan/accountHost"));
    settings.remove(QStringLiteral("wan/accountHttpsPort"));
    settings.remove(QStringLiteral("wan/accountUdpPort"));
    settings.remove(QStringLiteral("wan/accountHttpsAddress"));
    settings.remove(QStringLiteral("wan/accountUdpAddress"));
    settings.remove(QStringLiteral("wan/accountPinnedSpkiFp"));
    settings.remove(QStringLiteral("wan/accountUsername"));
    settings.remove(QStringLiteral("wan/accountRole"));
    settings.remove(QStringLiteral("wan/accountSessionProtected"));
    settings.remove(QStringLiteral("wan/accountCtrlSignalProtected"));
    settings.remove(QStringLiteral("wan/accountHostSignalProtected"));
    settings.remove(QStringLiteral("wan/accountE2eeProtected"));
    // 同时清理旧版静态 server.key 残留项
    settings.remove(QStringLiteral("wan/serverKey"));
    settings.remove(QStringLiteral("wan/serverKeyProtected"));
    settings.sync();
}

inline bool saveAccount(QSettings &settings, const AccountConfig &cfg)
{
    if (!cfg.isLoggedIn()) {
        clearAccount(settings);
        if (!cfg.httpsAddress.isEmpty()) {
            settings.setValue(QStringLiteral("wan/serverAddress"), cfg.httpsAddress);
        } else {
            settings.remove(QStringLiteral("wan/serverAddress"));
        }
        settings.sync();
        return settings.status() == QSettings::NoError;
    }

    const QByteArray ctxBase = ("playfast/acct/" + cfg.httpsAddress + "/" + cfg.username).toUtf8();
    const QByteArray sessBlob = credentialBlob(cfg.sessionToken.toUtf8(), ctxBase + "/sess", true);
    const QByteArray ctrlBlob = credentialBlob(cfg.controllerSignalToken.toUtf8(), ctxBase + "/ctrl", true);
    if (sessBlob.isEmpty() || ctrlBlob.isEmpty()) {
        return false;
    }

    QByteArray hostBlob;
    if (!cfg.hostDeviceSignalToken.isEmpty()) {
        hostBlob = credentialBlob(cfg.hostDeviceSignalToken.toUtf8(), ctxBase + "/host", true);
        if (hostBlob.isEmpty()) {
            return false;
        }
    }

    QByteArray e2eeBlob;
    if (!cfg.accountE2eeKeyHex.isEmpty()) {
        e2eeBlob = credentialBlob(cfg.accountE2eeKeyHex.toUtf8(), ctxBase + "/e2ee", true);
        if (e2eeBlob.isEmpty()) {
            return false;
        }
    }

    settings.setValue(QStringLiteral("wan/serverAddress"), cfg.httpsAddress);
    settings.setValue(QStringLiteral("wan/accountHost"), cfg.serverHost);
    settings.setValue(QStringLiteral("wan/accountHttpsPort"), static_cast<uint>(cfg.httpsPort));
    settings.setValue(QStringLiteral("wan/accountUdpPort"), static_cast<uint>(cfg.udpPort));
    settings.setValue(QStringLiteral("wan/accountHttpsAddress"), cfg.httpsAddress);
    settings.setValue(QStringLiteral("wan/accountUdpAddress"), cfg.udpServerAddress);
    settings.remove(QStringLiteral("wan/accountPinnedSpkiFp"));
    settings.setValue(QStringLiteral("wan/accountUsername"), cfg.username);
    settings.setValue(QStringLiteral("wan/accountRole"), cfg.role);
    settings.setValue(QStringLiteral("wan/accountSessionProtected"), sessBlob);
    settings.setValue(QStringLiteral("wan/accountCtrlSignalProtected"), ctrlBlob);
    if (!hostBlob.isEmpty()) {
        settings.setValue(QStringLiteral("wan/accountHostSignalProtected"), hostBlob);
    } else {
        settings.remove(QStringLiteral("wan/accountHostSignalProtected"));
    }
    if (!e2eeBlob.isEmpty()) {
        settings.setValue(QStringLiteral("wan/accountE2eeProtected"), e2eeBlob);
    } else {
        settings.remove(QStringLiteral("wan/accountE2eeProtected"));
    }
    settings.remove(QStringLiteral("wan/serverKey"));
    settings.remove(QStringLiteral("wan/serverKeyProtected"));
    settings.sync();
    return settings.status() == QSettings::NoError;
}

inline bool loadAccount(QSettings &settings, AccountConfig &out)
{
    out = {};
    out.httpsAddress = settings.value(QStringLiteral("wan/accountHttpsAddress")).toString().trimmed();
    if (out.httpsAddress.isEmpty()) {
        out.httpsAddress = settings.value(QStringLiteral("wan/serverAddress")).toString().trimmed();
        // 旧版 "<pfk_...>@<host:port>" 残留地址：仅保留 @ 右侧的服务器地址供用户直接登录账号
        const qsizetype atPos = out.httpsAddress.indexOf(QLatin1Char('@'));
        if (atPos >= 0) {
            out.httpsAddress = out.httpsAddress.mid(atPos + 1).trimmed();
        }
    }
    out.serverHost = settings.value(QStringLiteral("wan/accountHost")).toString().trimmed();
    out.httpsPort = static_cast<quint16>(settings.value(QStringLiteral("wan/accountHttpsPort"), 443).toUInt());
    out.udpPort = static_cast<quint16>(settings.value(QStringLiteral("wan/accountUdpPort"), 36881).toUInt());
    out.udpServerAddress = settings.value(QStringLiteral("wan/accountUdpAddress")).toString().trimmed();
    out.username = settings.value(QStringLiteral("wan/accountUsername")).toString().trimmed();
    out.role = settings.value(QStringLiteral("wan/accountRole"), QStringLiteral("user")).toString().trimmed();

    if (!settings.contains(QStringLiteral("wan/accountSessionProtected"))
        || !settings.contains(QStringLiteral("wan/accountCtrlSignalProtected"))) {
        return true; // 尚未登录账号（非损坏错误）
    }

    const QByteArray ctxBase = ("playfast/acct/" + out.httpsAddress + "/" + out.username).toUtf8();
    out.sessionToken = QString::fromUtf8(
        credentialBlob(settings.value(QStringLiteral("wan/accountSessionProtected")).toByteArray(), ctxBase + "/sess",
                       false));
    out.controllerSignalToken = QString::fromUtf8(
        credentialBlob(settings.value(QStringLiteral("wan/accountCtrlSignalProtected")).toByteArray(), ctxBase + "/ctrl",
                       false));
    if (out.sessionToken.isEmpty() || out.controllerSignalToken.isEmpty()
        || !pf::valid_server_key(out.controllerSignalToken.toStdString())) {
        out.sessionToken.clear();
        out.controllerSignalToken.clear();
        return false;
    }

    if (settings.contains(QStringLiteral("wan/accountHostSignalProtected"))) {
        out.hostDeviceSignalToken = QString::fromUtf8(credentialBlob(
            settings.value(QStringLiteral("wan/accountHostSignalProtected")).toByteArray(), ctxBase + "/host", false));
    }
    if (settings.contains(QStringLiteral("wan/accountE2eeProtected"))) {
        out.accountE2eeKeyHex = QString::fromUtf8(credentialBlob(
            settings.value(QStringLiteral("wan/accountE2eeProtected")).toByteArray(), ctxBase + "/e2ee", false));
    }
    if (out.udpServerAddress.isEmpty()) {
        out.udpServerAddress = out.httpsAddress;
    }
    return true;
}

// 兼容底层单元测试辅助接口
inline bool normalize(QString &address, QString &key)
{
    std::string addr = address.toStdString();
    std::string secret = key.toStdString();
    const bool ok = pf::client::normalize_server_address_and_key(addr, secret);
    if (ok) {
        address = QString::fromStdString(addr);
        key = QString::fromStdString(secret);
    }
    pf::client::secure_wipe(secret);
    return ok;
}

inline bool save(QSettings &settings, const QString &address, const QString &key)
{
    if (!key.isEmpty()) {
        const auto blob = credentialBlob(key.toUtf8(), "playfast/wan/" + address.toUtf8(), true);
        if (blob.isEmpty())
            return false;
        settings.setValue("wan/serverKeyProtected", blob);
    } else {
        settings.remove("wan/serverKeyProtected");
    }
    settings.setValue("wan/serverAddress", address);
    settings.remove("wan/serverKey");
    settings.sync();
    return settings.status() == QSettings::NoError;
}

inline bool load(QSettings &settings, QString &address, QString &key)
{
    auto host = settings.value("wan/serverAddress").toString().trimmed();
    QString secret;
    const bool legacy = host.contains('@') || settings.contains("wan/serverKey");
    if (settings.contains("wan/serverKeyProtected")) {
        const auto blob = settings.value("wan/serverKeyProtected").toByteArray();
        secret = QString::fromUtf8(credentialBlob(blob, "playfast/wan/" + host.toUtf8(), false));
        if (secret.isEmpty())
            return false;
    } else {
        secret = settings.value("wan/serverKey").toString();
    }
    if (!normalize(host, secret) || (legacy && !save(settings, host, secret)))
        return false;
    address = host;
    key = secret;
    return true;
}

} // namespace ServerSettings
