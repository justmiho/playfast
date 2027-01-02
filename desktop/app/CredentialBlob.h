#pragma once

#include <QByteArray>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <dpapi.h>
#endif

inline QByteArray credentialBlob(const QByteArray &bytes, const QByteArray &context, bool protect)
{
#ifdef Q_OS_WIN
    if (bytes.isEmpty())
        return {};
    DATA_BLOB input{static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE *>(const_cast<char *>(bytes.constData()))};
    DATA_BLOB entropy{static_cast<DWORD>(context.size()), reinterpret_cast<BYTE *>(const_cast<char *>(context.constData()))};
    DATA_BLOB output{};
    const BOOL success = protect
        ? CryptProtectData(&input, L"Playfast", &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)
        : CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
    if (!success)
        return {};
    QByteArray result(reinterpret_cast<const char *>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return result;
#else
    Q_UNUSED(bytes); Q_UNUSED(context); Q_UNUSED(protect);
    return {};
#endif
}
