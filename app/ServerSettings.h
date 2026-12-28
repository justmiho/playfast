#pragma once

#include "CredentialBlob.h"
#include "playfast/builtin_server.h"
#include "playfast/server_key.h"

#include <QSettings>
#include <utility>

namespace ServerSettings {

inline QString builtinAddress()
{
    const auto addr = pf::builtin_server_address();
    return QString::fromUtf8(addr.data(), static_cast<qsizetype>(addr.size()));
}

inline QString builtinKey()
{
    const auto key = pf::builtin_server_key();
    return QString::fromUtf8(key.data(), static_cast<qsizetype>(key.size()));
}

inline bool hasBuiltin()
{
    return pf::has_builtin_server();
}

// 计算运行期实际生效的服务器配置：用户显式保存的配置优先；为空时回退到编译期内置配置（若存在）。
inline bool resolveEffective(const QString &userAddress, const QString &userKey,
                             const QString &defaultAddress, const QString &defaultKey,
                             QString &effectiveAddress, QString &effectiveKey,
                             bool &usingBuiltin)
{
    if (!userAddress.isEmpty()) {
        effectiveAddress = userAddress;
        effectiveKey = userKey;
        usingBuiltin = false;
        return true;
    }
    if (!defaultAddress.isEmpty() && !defaultKey.isEmpty()) {
        effectiveAddress = defaultAddress;
        effectiveKey = defaultKey;
        usingBuiltin = true;
        return true;
    }
    effectiveAddress.clear();
    effectiveKey.clear();
    usingBuiltin = false;
    return false;
}

inline bool resolveEffective(const QString &userAddress, const QString &userKey,
                             QString &effectiveAddress, QString &effectiveKey,
                             bool &usingBuiltin)
{
    return resolveEffective(userAddress, userKey, builtinAddress(), builtinKey(),
                            effectiveAddress, effectiveKey, usingBuiltin);
}

inline bool normalize(QString &address, QString &key)
{
    address = address.trimmed();
    key = key.trimmed();
    const auto at = address.indexOf('@');
    if (at >= 0) {
        const auto embedded = address.left(at).trimmed();
        address = address.mid(at + 1).trimmed();
        if (embedded.isEmpty() || (!key.isEmpty() && key != embedded))
            return false;
        key = embedded;
    }
    if (address.isEmpty())
        return key.isEmpty();
    for (const auto c : std::as_const(address)) {
        if (c == '@' || !c.isPrint() || c.isSpace())
            return false;
    }
    return pf::valid_server_key(key.toStdString());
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
