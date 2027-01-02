#include "PackageManager.h"
#include "playfast/client_common.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QProcess>
#include <QSettings>
#include <QVariantMap>

#include <algorithm>
#include <functional>
#include <thread>
#include <vector>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <bcrypt.h>
#  include <shellapi.h>
#  include <winhttp.h>
#  include <winsvc.h>
#endif

#include <cwctype>

namespace {

QString readManifestVersion(const QString &jsonPath)
{
    QFile f(jsonPath);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) {
        return {};
    }
    return doc.object().value(QStringLiteral("version")).toString().trimmed();
}

bool dirIsWritable(const QString &dirPath)
{
    QDir dir(dirPath);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        return false;
    }
    const QString probe = dir.filePath(QStringLiteral(".pf_write_probe_%1").arg(QCoreApplication::applicationPid()));
    QFile f(probe);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    f.close();
    QFile::remove(probe);
    return true;
}

QStringList allPackageSearchRoots()
{
    QStringList roots;
    const QString exeDir = QCoreApplication::applicationDirPath();
    if (!exeDir.isEmpty()) {
        roots.push_back(QDir(exeDir).filePath(QStringLiteral("packages")));
    }
#if defined(_WIN32)
    const QString progData = qEnvironmentVariable("ProgramData");
    if (!progData.isEmpty()) {
        roots.push_back(QDir(progData).filePath(QStringLiteral("playfast/packages")));
    }
    const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
    if (!localApp.isEmpty()) {
        roots.push_back(QDir(localApp).filePath(QStringLiteral("playfast/packages")));
    }
#endif
    return roots;
}

bool isValidAiCoreDir(const QString &dirPath)
{
    const QDir d(dirPath);
    return QFileInfo::exists(d.filePath(QStringLiteral("python/python.exe")))
        && QDir(d.filePath(QStringLiteral("upstream/src/skydive_agent"))).exists();
}

bool isValidVoicePackDir(const QString &dirPath)
{
    const QDir d(dirPath);
    return QDir(d.filePath(QStringLiteral("site-packages"))).exists()
        || QDir(d.filePath(QStringLiteral("models"))).exists()
        || QFileInfo::exists(d.filePath(QStringLiteral("voice.json")));
}

#if defined(_WIN32)
bool computeFileSha256Hex(const QString &filePath, QString &outHex, QString &err)
{
    std::string hex;
    std::string error;
    const bool ok = pf::client::sha256_file_hex(filePath.toStdString(), hex, error);
    if (!ok) {
        err = QString::fromStdString(error);
        return false;
    }
    outHex = QString::fromStdString(hex);
    return true;
}

bool winHttpDownload(const QString &url, QByteArray *outMemory, const QString &destFilePath,
                     const std::shared_ptr<std::atomic<bool>> &cancelFlag,
                     const std::function<void(qint64 received, qint64 total)> &onProgress,
                     QString &err)
{
    const std::wstring wUrl = url.toStdWString();
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[512]{};
    wchar_t pathBuf[2048]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuf));
    if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &uc)) {
        err = QStringLiteral("下载地址格式无效：%1").arg(url);
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) {
        err = QStringLiteral("仅支持 HTTP/HTTPS 下载源");
        return false;
    }

    HINTERNET hSession = WinHttpOpen(L"Playfast/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        hSession = WinHttpOpen(L"Playfast/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!hSession) {
        err = QStringLiteral("WinHttpOpen 失败（错误码 %1）").arg(static_cast<qulonglong>(GetLastError()));
        return false;
    }
    WinHttpSetTimeouts(hSession, 15000, 15000, 30000, 60000);
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hSession, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    const std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), uc.nPort, 0);
    if (!hConnect) {
        const DWORD e = GetLastError();
        WinHttpCloseHandle(hSession);
        err = QStringLiteral("连接下载源失败（错误码 %1）").arg(static_cast<qulonglong>(e));
        return false;
    }

    const DWORD reqFlags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path.empty() ? L"/" : path.c_str(),
                                            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags);
    if (!hRequest) {
        const DWORD e = GetLastError();
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        err = QStringLiteral("创建下载请求失败（错误码 %1）").arg(static_cast<qulonglong>(e));
        return false;
    }

    auto cleanup = [&] {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
    };

    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
        || !WinHttpReceiveResponse(hRequest, nullptr)) {
        const DWORD e = GetLastError();
        cleanup();
        err = QStringLiteral("请求下载源失败（错误码 %1），可尝试切换下载源").arg(static_cast<qulonglong>(e));
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (statusCode < 200 || statusCode >= 300) {
        cleanup();
        err = QStringLiteral("下载源返回 HTTP %1，请确认已发布对应包或切换源").arg(statusCode);
        return false;
    }

    qint64 totalBytes = -1;
    wchar_t lenBuf[64]{};
    DWORD lenBufBytes = sizeof(lenBuf);
    if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                            lenBuf, &lenBufBytes, WINHTTP_NO_HEADER_INDEX)) {
        bool okLen = false;
        const qint64 parsed = QString::fromWCharArray(lenBuf).toLongLong(&okLen);
        if (okLen && parsed > 0) {
            totalBytes = parsed;
        }
    }

    QFile outFile;
    if (!destFilePath.isEmpty()) {
        outFile.setFileName(destFilePath);
        if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            cleanup();
            err = QStringLiteral("无法写入临时文件：%1").arg(destFilePath);
            return false;
        }
    } else if (outMemory) {
        outMemory->clear();
    }

    std::vector<char> chunk(65536);
    qint64 received = 0;
    for (;;) {
        if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
            if (outFile.isOpen()) {
                outFile.close();
                QFile::remove(destFilePath);
            }
            cleanup();
            err = QStringLiteral("已取消下载");
            return false;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
            const DWORD e = GetLastError();
            if (outFile.isOpen()) {
                outFile.close();
                QFile::remove(destFilePath);
            }
            cleanup();
            err = QStringLiteral("网络读取中断（错误码 %1）").arg(static_cast<qulonglong>(e));
            return false;
        }
        if (avail == 0) {
            break;
        }
        const DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(chunk.size()));
        DWORD got = 0;
        if (!WinHttpReadData(hRequest, chunk.data(), toRead, &got)) {
            const DWORD e = GetLastError();
            if (outFile.isOpen()) {
                outFile.close();
                QFile::remove(destFilePath);
            }
            cleanup();
            err = QStringLiteral("网络读取失败（错误码 %1）").arg(static_cast<qulonglong>(e));
            return false;
        }
        if (got == 0) {
            break;
        }
        if (outFile.isOpen()) {
            if (outFile.write(chunk.data(), static_cast<qint64>(got)) != static_cast<qint64>(got)) {
                outFile.close();
                QFile::remove(destFilePath);
                cleanup();
                err = QStringLiteral("磁盘写入失败，请检查可用空间");
                return false;
            }
        } else if (outMemory) {
            if (outMemory->size() + static_cast<qsizetype>(got) > 4 * 1024 * 1024) {
                cleanup();
                err = QStringLiteral("manifest.json 体积异常");
                return false;
            }
            outMemory->append(chunk.data(), static_cast<qsizetype>(got));
        }
        received += static_cast<qint64>(got);
        if (onProgress) {
            onProgress(received, totalBytes);
        }
    }

    if (outFile.isOpen()) {
        outFile.flush();
        outFile.close();
    }
    cleanup();
    return true;
}

bool extractZipArchive(const QString &zipPath, const QString &destDir, QString &err)
{
    QDir(destDir).removeRecursively();
    if (!QDir().mkpath(destDir)) {
        err = QStringLiteral("无法创建解压目录：%1").arg(destDir);
        return false;
    }

    // 优先使用 Windows 10/11 内置 bsdtar（解压速度快、内存极低）
    QProcess tar;
    tar.start(QStringLiteral("tar.exe"), {QStringLiteral("-xf"), zipPath, QStringLiteral("-C"), destDir});
    if (tar.waitForStarted(3000) && tar.waitForFinished(300000) && tar.exitStatus() == QProcess::NormalExit
        && tar.exitCode() == 0) {
        return true;
    }

    // 回退 PowerShell Expand-Archive
    QDir(destDir).removeRecursively();
    QDir().mkpath(destDir);
    QProcess ps;
    const QString script = QStringLiteral("Expand-Archive -LiteralPath '%1' -DestinationPath '%2' -Force")
                               .arg(QString(zipPath).replace(QLatin1Char('\''), QStringLiteral("''")),
                                    QString(destDir).replace(QLatin1Char('\''), QStringLiteral("''")));
    ps.start(QStringLiteral("powershell.exe"),
             {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"), QStringLiteral("-Command"), script});
    if (!ps.waitForStarted(5000) || !ps.waitForFinished(300000) || ps.exitStatus() != QProcess::NormalExit
        || ps.exitCode() != 0) {
        err = QStringLiteral("解压数据包失败：%1").arg(QString::fromLocal8Bit(ps.readAllStandardError()).trimmed());
        return false;
    }
    return true;
}
#endif

} // namespace

PackageManager::PackageManager(bool installedBuild, QObject *parent)
    : QObject(parent)
    , m_installedBuild(installedBuild)
    , m_alive(std::make_shared<std::atomic<bool>>(true))
    , m_postMutex(std::make_shared<std::mutex>())
{
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    m_sourceId = settings.value(QStringLiteral("packages/sourceId"), QStringLiteral("github")).toString().trimmed();
    m_customSourceUrl = settings.value(QStringLiteral("packages/customSourceUrl")).toString().trimmed();
    if (m_sourceId != QStringLiteral("github") && m_sourceId != QStringLiteral("ghfast")
        && m_sourceId != QStringLiteral("ghproxy") && m_sourceId != QStringLiteral("custom")) {
        m_sourceId = QStringLiteral("github");
    }
    m_packagesDir = chooseWritablePackagesDir();
    refreshStatus();
    sweepStaleUpdateTempDirs(QDir::tempPath());
}

PackageManager::~PackageManager()
{
    {
        const std::lock_guard<std::mutex> lock(*m_postMutex);
        m_alive->store(false, std::memory_order_release);
    }
    if (m_aiCore.cancelFlag) m_aiCore.cancelFlag->store(true, std::memory_order_release);
    if (m_voicePack.cancelFlag) m_voicePack.cancelFlag->store(true, std::memory_order_release);
    if (m_appUpdateCancelFlag) m_appUpdateCancelFlag->store(true, std::memory_order_release);
}

bool PackageManager::supported() const
{
#if defined(_WIN32)
    return true;
#else
    return false;
#endif
}

QVariantList PackageManager::sourcePresets() const
{
    auto item = [](const QString &id, const QString &label, const QString &desc) {
        QVariantMap m;
        m.insert(QStringLiteral("id"), id);
        m.insert(QStringLiteral("label"), label);
        m.insert(QStringLiteral("desc"), desc);
        return m;
    };
    return {
        item(QStringLiteral("github"), tr("GitHub 官方源"), tr("github.com/justmiho/playfast")),
        item(QStringLiteral("ghfast"), tr("国内镜像 (ghfast)"), tr("ghfast.top 加速节点")),
        item(QStringLiteral("ghproxy"), tr("国内镜像 (gh-proxy)"), tr("gh-proxy.com 加速节点")),
        item(QStringLiteral("custom"), tr("自定义源"), tr("自建静态服或内网镜像地址")),
    };
}

QString PackageManager::resolveBaseUrl(const QString &sourceId, const QString &customUrl)
{
    return QString::fromStdString(pf::client::resolve_update_base_url(sourceId.toStdString(), customUrl.toStdString()));
}

QString PackageManager::joinUrl(const QString &baseUrl, const QString &relativeOrAbsolute)
{
    return QString::fromStdString(pf::client::join_update_url(baseUrl.toStdString(), relativeOrAbsolute.toStdString()));
}

QString PackageManager::effectiveSourceUrl() const
{
    return resolveBaseUrl(m_sourceId, m_customSourceUrl);
}

PackageManager::PkgSlot *PackageManager::slotFor(const QString &packageId)
{
    if (packageId == QStringLiteral("ai-core")) return &m_aiCore;
    if (packageId == QStringLiteral("voice-pack")) return &m_voicePack;
    return nullptr;
}

QString PackageManager::chooseWritablePackagesDir() const
{
#if defined(_WIN32)
    QStringList candidates;
    if (m_installedBuild) {
        const QString progData = qEnvironmentVariable("ProgramData");
        if (!progData.isEmpty()) {
            candidates.push_back(QDir(progData).filePath(QStringLiteral("playfast/packages")));
        }
        const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
        if (!localApp.isEmpty()) {
            candidates.push_back(QDir(localApp).filePath(QStringLiteral("playfast/packages")));
        }
    } else {
        const QString exeDir = QCoreApplication::applicationDirPath();
        if (!exeDir.isEmpty()) {
            candidates.push_back(QDir(exeDir).filePath(QStringLiteral("packages")));
        }
        const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
        if (!localApp.isEmpty()) {
            candidates.push_back(QDir(localApp).filePath(QStringLiteral("playfast/packages")));
        }
    }
    for (const QString &cand : candidates) {
        if (dirIsWritable(cand)) {
            return QDir::toNativeSeparators(QDir::cleanPath(cand));
        }
    }
    return candidates.isEmpty() ? QString() : QDir::toNativeSeparators(QDir::cleanPath(candidates.first()));
#else
    return {};
#endif
}

void PackageManager::postUi(std::function<void()> fn)
{
    const std::lock_guard<std::mutex> lock(*m_postMutex);
    if (!m_alive->load(std::memory_order_acquire)) {
        return;
    }
    QMetaObject::invokeMethod(this, [fn = std::move(fn)]() { fn(); }, Qt::QueuedConnection);
}

void PackageManager::setDownloadSource(const QString &sourceId, const QString &customUrl)
{
    const QString normId = (sourceId == QStringLiteral("ghfast") || sourceId == QStringLiteral("ghproxy")
                            || sourceId == QStringLiteral("custom"))
        ? sourceId
        : QStringLiteral("github");
    const QString normCustom = customUrl.trimmed();
    if (m_sourceId == normId && m_customSourceUrl == normCustom) {
        return;
    }
    m_sourceId = normId;
    m_customSourceUrl = normCustom;
    QSettings settings(QStringLiteral("playfast"), QStringLiteral("playfast"));
    settings.setValue(QStringLiteral("packages/sourceId"), m_sourceId);
    settings.setValue(QStringLiteral("packages/customSourceUrl"), m_customSourceUrl);
    if (!m_appUpdateCheckBusy && !m_appUpdateDownloading && m_appUpdateAvailable) {
        m_appUpdateAvailable = false;
        m_appUpdateVersion.clear();
        m_appUpdateFileName.clear();
        m_appUpdateSha256.clear();
        m_appUpdateDownloadUrl.clear();
        m_appUpdateBytes = 0;
        m_appUpdateError = false;
        m_appUpdateStatus.clear();
        emit appUpdateChanged();
    }
    emit sourceChanged();
}

void PackageManager::refreshStatus()
{
    m_aiCore.installed = false;
    m_aiCore.version.clear();
    m_aiCore.path.clear();

    m_voicePack.installed = false;
    m_voicePack.version.clear();
    m_voicePack.path.clear();

    const QStringList roots = allPackageSearchRoots();
    for (const QString &root : roots) {
        const QString aiDir = QDir(root).filePath(QStringLiteral("ai-core"));
        if (!m_aiCore.installed && isValidAiCoreDir(aiDir)) {
            m_aiCore.installed = true;
            m_aiCore.path = QDir::toNativeSeparators(QDir::cleanPath(aiDir));
            m_aiCore.version = readManifestVersion(QDir(aiDir).filePath(QStringLiteral("core.json")));
            if (m_aiCore.version.isEmpty()) m_aiCore.version = QStringLiteral("installed");
        }
        const QString vpDir = QDir(root).filePath(QStringLiteral("voice-pack"));
        if (!m_voicePack.installed && isValidVoicePackDir(vpDir)) {
            m_voicePack.installed = true;
            m_voicePack.path = QDir::toNativeSeparators(QDir::cleanPath(vpDir));
            m_voicePack.version = readManifestVersion(QDir(vpDir).filePath(QStringLiteral("voice.json")));
            if (m_voicePack.version.isEmpty()) m_voicePack.version = QStringLiteral("installed");
        }
    }

    // 兼容旧版内置 components/miniskydive 目录
    if (!m_aiCore.installed) {
        const QString exeDir = QCoreApplication::applicationDirPath();
        if (!exeDir.isEmpty()) {
            const QString legacy = QDir(exeDir).filePath(QStringLiteral("components/miniskydive"));
            if (isValidAiCoreDir(legacy)) {
                m_aiCore.installed = true;
                m_aiCore.path = QDir::toNativeSeparators(QDir::cleanPath(legacy));
                m_aiCore.version = readManifestVersion(QDir(legacy).filePath(QStringLiteral("core.json")));
                if (m_aiCore.version.isEmpty()) m_aiCore.version = QStringLiteral("bundled");
            }
        }
    }

    emit stateChanged();
}

void PackageManager::installPackage(const QString &packageId)
{
#if !defined(_WIN32)
    Q_UNUSED(packageId);
    return;
#else
    PkgSlot *slot = slotFor(packageId);
    if (!slot || slot->busy) {
        return;
    }
    const QString baseUrl = effectiveSourceUrl();
    if (baseUrl.isEmpty()) {
        slot->error = true;
        slot->status = tr("请先填写自定义下载源地址");
        emit stateChanged();
        return;
    }
    const QString targetRoot = chooseWritablePackagesDir();
    if (targetRoot.isEmpty()) {
        slot->error = true;
        slot->status = tr("找不到可写的数据包存储目录");
        emit stateChanged();
        return;
    }
    m_packagesDir = targetRoot;

    auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
    slot->busy = true;
    slot->error = false;
    slot->progress = 0.0;
    slot->status = tr("正在获取版本清单…");
    slot->cancelFlag = cancelFlag;
    emit stateChanged();

    const QString pkgId = packageId;
    std::thread([this, pkgId, baseUrl, targetRoot, cancelFlag] {
        auto updateProgress = [&](double p, const QString &msg) {
            postUi([this, pkgId, p, msg] {
                if (PkgSlot *s = slotFor(pkgId)) {
                    s->progress = p;
                    s->status = msg;
                    emit stateChanged();
                }
            });
        };
        auto finishWithError = [&](const QString &msg) {
            const bool cancelled = cancelFlag->load(std::memory_order_acquire);
            postUi([this, pkgId, msg, cancelled] {
                if (PkgSlot *s = slotFor(pkgId)) {
                    s->busy = false;
                    s->error = !cancelled;
                    s->progress = 0.0;
                    s->status = msg;
                    s->cancelFlag.reset();
                    emit stateChanged();
                }
            });
        };

        QByteArray manifestBytes;
        QString err;
        const QString manifestUrl = joinUrl(baseUrl, QStringLiteral("manifest.json"));
        if (!winHttpDownload(manifestUrl, &manifestBytes, QString(), cancelFlag, {}, err)) {
            finishWithError(err);
            return;
        }

        const auto pack = pf::client::parse_manifest_data_pack(
            std::string_view(manifestBytes.constData(), static_cast<size_t>(manifestBytes.size())),
            baseUrl.toStdString(), pkgId.toStdString());
        if (!pack.ok) {
            finishWithError(QString::fromStdString(pack.error_message));
            return;
        }
        const QString fileName = QString::fromStdString(pack.file_name);
        const QString expectedSha = QString::fromStdString(pack.sha256);
        const QString pkgVersion = QString::fromStdString(pack.version);
        const qint64 declaredSize = static_cast<qint64>(pack.size_bytes);
        const QString pkgUrl = QString::fromStdString(pack.download_url);
        QDir().mkpath(targetRoot);
        const QString partZip = QDir(targetRoot).filePath(QStringLiteral(".%1.zip.part").arg(pkgId));
        const QString stagingDir = QDir(targetRoot).filePath(QStringLiteral(".%1.staging").arg(pkgId));
        const QString finalDir = QDir(targetRoot).filePath(pkgId);

        qint64 lastReportedPct = -1;
        updateProgress(0.02, tr("正在下载 %1…").arg(fileName));
        const bool dlOk = winHttpDownload(
            pkgUrl, nullptr, partZip, cancelFlag,
            [&](qint64 got, qint64 total) {
                const qint64 effTotal = total > 0 ? total : declaredSize;
                if (effTotal > 0) {
                    const double ratio = std::clamp(static_cast<double>(got) / static_cast<double>(effTotal), 0.0, 1.0);
                    const qint64 pct = static_cast<qint64>(ratio * 100.0);
                    if (pct != lastReportedPct) {
                        lastReportedPct = pct;
                        const double mbGot = static_cast<double>(got) / (1024.0 * 1024.0);
                        const double mbTot = static_cast<double>(effTotal) / (1024.0 * 1024.0);
                        updateProgress(0.05 + ratio * 0.75,
                                       tr("正在下载 %1 / %2 MB (%3%)")
                                           .arg(mbGot, 0, 'f', 1)
                                           .arg(mbTot, 0, 'f', 1)
                                           .arg(pct));
                    }
                }
            },
            err);
        if (!dlOk) {
            QFile::remove(partZip);
            finishWithError(err);
            return;
        }

        if (!expectedSha.isEmpty()) {
            updateProgress(0.84, tr("正在校验 SHA-256…"));
            QString actualSha;
            if (!computeFileSha256Hex(partZip, actualSha, err)) {
                QFile::remove(partZip);
                finishWithError(err);
                return;
            }
            if (actualSha.compare(expectedSha, Qt::CaseInsensitive) != 0) {
                QFile::remove(partZip);
                finishWithError(tr("数据包 SHA-256 校验失败，已自动丢弃"));
                return;
            }
        }

        updateProgress(0.90, tr("正在解压数据包…"));
        if (!extractZipArchive(partZip, stagingDir, err)) {
            QFile::remove(partZip);
            QDir(stagingDir).removeRecursively();
            finishWithError(err);
            return;
        }
        QFile::remove(partZip);

        // 原子替换旧目录
        const QString backupDir = QDir(targetRoot).filePath(QStringLiteral(".%1.old").arg(pkgId));
        QDir(backupDir).removeRecursively();
        if (QDir(finalDir).exists()) {
            QDir().rename(finalDir, backupDir);
        }
        if (!QDir().rename(stagingDir, finalDir)) {
            // 回滚旧版
            if (QDir(backupDir).exists()) {
                QDir().rename(backupDir, finalDir);
            }
            QDir(stagingDir).removeRecursively();
            finishWithError(tr("替换数据包目录失败，请确认 AI 助手当前未占用文件"));
            return;
        }
        QDir(backupDir).removeRecursively();

        postUi([this, pkgId, pkgVersion] {
            if (PkgSlot *s = slotFor(pkgId)) {
                s->busy = false;
                s->error = false;
                s->progress = 1.0;
                s->status = pkgVersion.isEmpty() ? tr("安装完成，已就绪") : tr("安装完成（v%1），已就绪").arg(pkgVersion);
                s->cancelFlag.reset();
            }
            refreshStatus();
        });
    }).detach();
#endif
}

void PackageManager::cancelDownload(const QString &packageId)
{
    PkgSlot *slot = slotFor(packageId);
    if (!slot || !slot->busy || !slot->cancelFlag) {
        return;
    }
    slot->cancelFlag->store(true, std::memory_order_release);
    slot->status = tr("正在取消…");
    emit stateChanged();
}

void PackageManager::removePackage(const QString &packageId)
{
    PkgSlot *slot = slotFor(packageId);
    if (!slot || slot->busy) {
        return;
    }
    if (slot->path.isEmpty()) {
        refreshStatus();
        return;
    }
    const QString target = slot->path;
    if (!QDir(target).removeRecursively()) {
        slot->error = true;
        slot->status = tr("卸载失败：文件可能正被使用，请先断开远端会话再试");
        emit stateChanged();
        return;
    }
    slot->error = false;
    slot->status = tr("已移除数据包");
    refreshStatus();
}

namespace {

#if defined(_WIN32)
std::wstring quoteWinCliArg(const QString &arg)
{
    const std::wstring w = QDir::toNativeSeparators(arg).toStdWString();
    std::wstring out = L"\"";
    out += w;
    if (!out.empty() && out.back() == L'\\') {
        out.push_back(L'\\');
    }
    out.push_back(L'"');
    return out;
}

bool isCurrentProcessElevatedWin()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &token)) {
        return false;
    }

    bool elevated = false;
    TOKEN_ELEVATION elev{};
    DWORD retLen = 0;
    if (GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &retLen) && elev.TokenIsElevated != 0) {
        alignas(TOKEN_MANDATORY_LABEL) unsigned char ilBuf[256]{};
        DWORD ilLen = sizeof(ilBuf);
        if (GetTokenInformation(token, TokenIntegrityLevel, ilBuf, ilLen, &ilLen)
            && ilLen >= sizeof(TOKEN_MANDATORY_LABEL)) {
            const auto *tml = reinterpret_cast<const TOKEN_MANDATORY_LABEL *>(ilBuf);
            if (tml->Label.Sid != nullptr && IsValidSid(tml->Label.Sid)) {
                const PUCHAR subCountPtr = GetSidSubAuthorityCount(tml->Label.Sid);
                if (subCountPtr != nullptr && *subCountPtr > 0) {
                    const DWORD ilRid = *GetSidSubAuthority(tml->Label.Sid, static_cast<DWORD>(*subCountPtr - 1));
                    if (ilRid >= SECURITY_MANDATORY_HIGH_RID) {
                        HANDLE impToken = nullptr;
                        if (DuplicateToken(token, SecurityImpersonation, &impToken)) {
                            SID_IDENTIFIER_AUTHORITY ntAuthority = SECURITY_NT_AUTHORITY;
                            PSID adminSid = nullptr;
                            BOOL isAdmin = FALSE;
                            if (AllocateAndInitializeSid(&ntAuthority,
                                                         2,
                                                         SECURITY_BUILTIN_DOMAIN_RID,
                                                         DOMAIN_ALIAS_RID_ADMINS,
                                                         0,
                                                         0,
                                                         0,
                                                         0,
                                                         0,
                                                         0,
                                                         &adminSid)) {
                                if (CheckTokenMembership(impToken, adminSid, &isAdmin) && isAdmin != FALSE) {
                                    elevated = true;
                                }
                                FreeSid(adminSid);
                            }
                            CloseHandle(impToken);
                        }
                    }
                }
            }
        }
    }

    CloseHandle(token);
    return elevated;
}

bool isPlayfastServicePresentWin(bool requireRunningFromAppDir, const QString &appDir)
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        return false;
    }
    const DWORD access = requireRunningFromAppDir ? (SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG) : SERVICE_QUERY_STATUS;
    SC_HANDLE svc = OpenServiceW(scm, L"PlayfastService", access);
    if (svc == nullptr) {
        CloseServiceHandle(scm);
        return false;
    }
    bool match = !requireRunningFromAppDir;
    if (requireRunningFromAppDir) {
        SERVICE_STATUS_PROCESS ssp{};
        DWORD needed = 0;
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)
            && ssp.dwCurrentState != SERVICE_STOPPED) {
            DWORD cfgBytes = 0;
            QueryServiceConfigW(svc, nullptr, 0, &cfgBytes);
            if (cfgBytes > 0) {
                std::vector<unsigned char> buf(cfgBytes);
                auto *cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW *>(buf.data());
                if (QueryServiceConfigW(svc, cfg, cfgBytes, &cfgBytes) && cfg->lpBinaryPathName != nullptr) {
                    QString bin = QString::fromWCharArray(cfg->lpBinaryPathName).trimmed();
                    if (bin.startsWith(QLatin1Char('"'))) {
                        bin.remove(0, 1);
                    }
                    bin = QDir::cleanPath(QDir::fromNativeSeparators(bin)).toLower();
                    QString prefix = QDir::cleanPath(QDir::fromNativeSeparators(appDir)).toLower();
                    if (!prefix.endsWith(QLatin1Char('/'))) {
                        prefix.append(QLatin1Char('/'));
                    }
                    if (bin.startsWith(prefix)) {
                        match = true;
                    }
                }
            }
        }
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return match;
}

bool isWindowsPidAlive(DWORD pid)
{
    if (pid == 0) {
        return false;
    }
    if (pid == GetCurrentProcessId()) {
        return true;
    }
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (h != nullptr) {
        const bool alive = (WaitForSingleObject(h, 0) == WAIT_TIMEOUT);
        CloseHandle(h);
        return alive;
    }
    return GetLastError() == ERROR_ACCESS_DENIED;
}
#endif

} // namespace

int PackageManager::compareVersions(const QString &lhs, const QString &rhs)
{
    return pf::client::compare_versions(lhs.toStdString(), rhs.toStdString());
}

int PackageManager::sweepStaleUpdateTempDirs(const QString &tempRootDir)
{
    int removed = 0;
#if defined(_WIN32)
    if (tempRootDir.isEmpty()) {
        return 0;
    }
    QDir root(tempRootDir);
    if (!root.exists()) {
        return 0;
    }
    const QString prefix = QStringLiteral("playfast_update_stage_");
    const QFileInfoList entries =
        root.entryInfoList({QStringLiteral("playfast_update_stage_*")}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : entries) {
        const QString name = fi.fileName();
        if (!name.startsWith(prefix)) {
            continue;
        }
        const QString rest = name.mid(prefix.size());
        const qsizetype sep = rest.indexOf(QLatin1Char('_'));
        const QString pidToken = (sep >= 0) ? rest.left(sep) : rest;
        bool okPid = false;
        const ulong pidVal = pidToken.toULong(&okPid);
        if (!okPid || pidVal == 0) {
            continue;
        }
        if (isWindowsPidAlive(static_cast<DWORD>(pidVal))) {
            continue;
        }
        if (QDir(fi.absoluteFilePath()).removeRecursively()) {
            ++removed;
        }
    }
#else
    Q_UNUSED(tempRootDir);
#endif
    return removed;
}

void PackageManager::checkForAppUpdates(const QString &currentVersion)
{
#if !defined(_WIN32)
    m_appUpdateCheckBusy = false;
    m_appUpdateAvailable = false;
    m_appUpdateError = false;
    m_appUpdateStatus = tr("当前已是最新版本（v%1）").arg(currentVersion);
    emit appUpdateChanged();
#else
    if (m_appUpdateCheckBusy || m_appUpdateDownloading) {
        return;
    }
    const QString baseUrl = effectiveSourceUrl();
    if (baseUrl.isEmpty()) {
        m_appUpdateAvailable = false;
        m_appUpdateError = true;
        m_appUpdateStatus = tr("请先在下载源中填写有效的自定义更新源地址");
        emit appUpdateChanged();
        return;
    }

    auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
    m_appUpdateCancelFlag = cancelFlag;
    m_appUpdateCheckBusy = true;
    m_appUpdateError = false;
    m_appUpdateStatus = tr("正在检查更新…");
    emit appUpdateChanged();

    const bool installedBuild = m_installedBuild;
    const QString curVer = currentVersion.trimmed();
    const bool hasInstalledAiCore = m_aiCore.installed;
    const QString localAiVer = m_aiCore.version;

    std::thread([this, baseUrl, installedBuild, curVer, hasInstalledAiCore, localAiVer, cancelFlag] {
        QByteArray manifestBytes;
        QString err;
        const QString manifestUrl = joinUrl(baseUrl, QStringLiteral("manifest.json"));
        if (!winHttpDownload(manifestUrl, &manifestBytes, QString(), cancelFlag, {}, err)) {
            postUi([this, err] {
                m_appUpdateCheckBusy = false;
                m_appUpdateAvailable = false;
                m_appUpdateError = true;
                m_appUpdateStatus = err;
                m_appUpdateCancelFlag.reset();
                emit appUpdateChanged();
            });
            return;
        }

        const std::string pkgKey = installedBuild ? "installer" : "portable";
        const std::string modeLabelUtf8 = installedBuild ? "安装版" : "便携版";
        const auto checkRes = pf::client::check_manifest_update(
            std::string_view(manifestBytes.constData(), static_cast<size_t>(manifestBytes.size())),
            baseUrl.toStdString(), curVer.toStdString(), pkgKey, "", "", modeLabelUtf8);

        if (checkRes.status == pf::client::ManifestUpdateStatus::Error) {
            const QString errText = QString::fromStdString(checkRes.error_message);
            postUi([this, errText] {
                m_appUpdateCheckBusy = false;
                m_appUpdateAvailable = false;
                m_appUpdateError = true;
                m_appUpdateStatus = errText;
                m_appUpdateCancelFlag.reset();
                emit appUpdateChanged();
            });
            return;
        }

        if (checkRes.status == pf::client::ManifestUpdateStatus::UpToDate) {
            postUi([this, curVer] {
                m_appUpdateCheckBusy = false;
                m_appUpdateAvailable = false;
                m_appUpdateVersion.clear();
                m_appUpdateFileName.clear();
                m_appUpdateSha256.clear();
                m_appUpdateDownloadUrl.clear();
                m_appUpdateBytes = 0;
                m_appUpdateError = false;
                m_appUpdateStatus = tr("当前已是最新版本（v%1）").arg(curVer);
                m_appUpdateCancelFlag.reset();
                emit appUpdateChanged();
            });
            return;
        }

        const QString remoteVer = QString::fromStdString(checkRes.version);
        const QString fileName = QString::fromStdString(checkRes.file_name);
        const QString expectedSha = QString::fromStdString(checkRes.sha256);
        const qint64 declaredSize = static_cast<qint64>(checkRes.size_bytes);
        const QString downloadUrl = QString::fromStdString(checkRes.download_url);
        const QString modeLabel = installedBuild ? tr("安装版") : tr("便携版");
        QString statusText = (declaredSize > 0)
            ? tr("发现新版本 v%1（%2，%3 MB）")
                  .arg(remoteVer, modeLabel, QString::number(static_cast<double>(declaredSize) / (1024.0 * 1024.0), 'f', 1))
            : tr("发现新版本 v%1（%2）").arg(remoteVer, modeLabel);

        const QString remoteAiVer = QString::fromStdString(checkRes.ai_core_version);
        if (hasInstalledAiCore && !localAiVer.isEmpty() && localAiVer != QStringLiteral("installed")
            && localAiVer != QStringLiteral("bundled") && !remoteAiVer.isEmpty()
            && compareVersions(localAiVer, remoteAiVer) < 0) {
            statusText += tr("；AI 组件包亦有 v%1 可在「AI 助手」页按需更新").arg(remoteAiVer);
        }

        postUi([this, remoteVer, fileName, expectedSha, declaredSize, downloadUrl, statusText] {
            m_appUpdateCheckBusy = false;
            m_appUpdateAvailable = true;
            m_appUpdateError = false;
            m_appUpdateVersion = remoteVer;
            m_appUpdateFileName = fileName;
            m_appUpdateSha256 = expectedSha;
            m_appUpdateBytes = declaredSize;
            m_appUpdateDownloadUrl = downloadUrl;
            m_appUpdateStatus = statusText;
            m_appUpdateCancelFlag.reset();
            emit appUpdateChanged();
        });
    }).detach();
#endif
}

void PackageManager::startAppUpdate()
{
#if !defined(_WIN32)
    return;
#else
    if (!m_appUpdateAvailable || m_appUpdateCheckBusy || m_appUpdateDownloading) {
        return;
    }
    if (m_appUpdateDownloadUrl.isEmpty() || m_appUpdateFileName.isEmpty()
        || !pf::client::is_valid_sha256_hex(m_appUpdateSha256.toStdString())) {
        m_appUpdateError = true;
        m_appUpdateStatus = tr("更新信息不完整，请重新检查更新");
        emit appUpdateChanged();
        return;
    }

    static std::atomic<uint64_t> s_stageSeq{0};
    const uint64_t seq = ++s_stageSeq;
    const QString stagingDir = QDir::cleanPath(
        QDir(QDir::tempPath())
            .filePath(QStringLiteral("playfast_update_stage_%1_%2").arg(QCoreApplication::applicationPid()).arg(seq)));

    QDir(stagingDir).removeRecursively();
    if (!QDir().mkpath(stagingDir)) {
        m_appUpdateError = true;
        m_appUpdateStatus = tr("无法创建临时更新目录：%1").arg(stagingDir);
        emit appUpdateChanged();
        return;
    }

    auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
    m_appUpdateCancelFlag = cancelFlag;
    m_appUpdateDownloading = true;
    m_appUpdateError = false;
    m_appUpdateProgress = 0.01;
    m_appUpdateStatus = tr("正在连接下载源获取 v%1…").arg(m_appUpdateVersion);
    emit appUpdateChanged();

    const bool installedBuild = m_installedBuild;
    const QString targetVer = m_appUpdateVersion;
    const QString fileName = QFileInfo(m_appUpdateFileName).fileName();
    const QString expectedSha = m_appUpdateSha256;
    const qint64 declaredSize = m_appUpdateBytes;
    const QString downloadUrl = m_appUpdateDownloadUrl;
    const QString appExePath = QCoreApplication::applicationFilePath();
    const QString appDirPath = QCoreApplication::applicationDirPath();

    std::thread([this,
                 stagingDir,
                 installedBuild,
                 targetVer,
                 fileName,
                 expectedSha,
                 declaredSize,
                 downloadUrl,
                 appExePath,
                 appDirPath,
                 cancelFlag] {
        auto updateProgress = [&](double p, const QString &msg) {
            postUi([this, p, msg] {
                if (m_appUpdateDownloading) {
                    m_appUpdateProgress = p;
                    m_appUpdateStatus = msg;
                    emit appUpdateChanged();
                }
            });
        };
        auto failAndClean = [&](const QString &msg, bool wasCancelled) {
            QDir(stagingDir).removeRecursively();
            postUi([this, msg, wasCancelled] {
                m_appUpdateDownloading = false;
                m_appUpdateProgress = 0.0;
                m_appUpdateError = !wasCancelled;
                m_appUpdateStatus = msg;
                m_appUpdateCancelFlag.reset();
                emit appUpdateChanged();
            });
        };

        const QString partPath = QDir(stagingDir).filePath(fileName + QStringLiteral(".part"));
        const QString finalPayloadPath = QDir(stagingDir).filePath(fileName);
        QString err;
        qint64 lastPct = -1;

        const bool dlOk = winHttpDownload(
            downloadUrl,
            nullptr,
            partPath,
            cancelFlag,
            [&](qint64 got, qint64 total) {
                const qint64 effTotal = total > 0 ? total : declaredSize;
                if (effTotal > 0) {
                    const double ratio = std::clamp(static_cast<double>(got) / static_cast<double>(effTotal), 0.0, 1.0);
                    const qint64 pct = static_cast<qint64>(ratio * 100.0);
                    if (pct != lastPct) {
                        lastPct = pct;
                        const double mbGot = static_cast<double>(got) / (1024.0 * 1024.0);
                        const double mbTot = static_cast<double>(effTotal) / (1024.0 * 1024.0);
                        updateProgress(0.03 + ratio * 0.77,
                                       tr("正在下载 v%1：%2 / %3 MB (%4%)")
                                           .arg(targetVer)
                                           .arg(mbGot, 0, 'f', 1)
                                           .arg(mbTot, 0, 'f', 1)
                                           .arg(pct));
                    }
                }
            },
            err);

        if (!dlOk) {
            const bool cancelled = cancelFlag->load(std::memory_order_acquire);
            failAndClean(cancelled ? tr("已取消下载，临时文件已清理") : err, cancelled);
            return;
        }

        if (declaredSize > 0) {
            const qint64 actualBytes = QFileInfo(partPath).size();
            if (actualBytes != declaredSize) {
                failAndClean(tr("更新包大小与清单不一致（期望 %1 字节，实际 %2 字节），已安全丢弃并清理")
                                 .arg(declaredSize)
                                 .arg(actualBytes),
                             false);
                return;
            }
        }

        updateProgress(0.84, tr("正在校验更新包 SHA-256 完整性…"));
        QString actualSha;
        if (!computeFileSha256Hex(partPath, actualSha, err)) {
            failAndClean(err, false);
            return;
        }
        if (actualSha.compare(expectedSha, Qt::CaseInsensitive) != 0) {
            failAndClean(tr("更新包 SHA-256 校验失败，已自动丢弃并清理临时文件"), false);
            return;
        }

        QFile::remove(finalPayloadPath);
        if (!QFile::rename(partPath, finalPayloadPath)) {
            failAndClean(tr("重命名已校验更新包失败"), false);
            return;
        }

        if (installedBuild) {
            updateProgress(0.95, tr("校验通过，正在启动静默升级…"));
            postUi([this, stagingDir, finalPayloadPath] {
                applyDownloadedAppUpdateOnUi(stagingDir, finalPayloadPath, QString());
            });
            return;
        }

        // 便携版：后台先解压并准备独立临时升级运行器，校验通过后再退出替换
        updateProgress(0.90, tr("正在解压便携版更新包…"));
        const QString extractedDir = QDir(stagingDir).filePath(QStringLiteral("extracted"));
        if (!extractZipArchive(finalPayloadPath, extractedDir, err)) {
            failAndClean(err, false);
            return;
        }
        // 解压成功后立即删除原始 zip，减少临时磁盘占用
        QFile::remove(finalPayloadPath);

        if (cancelFlag->load(std::memory_order_acquire)) {
            failAndClean(tr("已取消更新，临时文件已清理"), true);
            return;
        }

        QString effectiveRoot = extractedDir;
        if (!QFileInfo::exists(QDir(effectiveRoot).filePath(QStringLiteral("playfast.exe")))) {
            const QFileInfoList subDirs =
                QDir(extractedDir).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
            if (subDirs.size() == 1
                && QFileInfo::exists(QDir(subDirs.first().absoluteFilePath()).filePath(QStringLiteral("playfast.exe")))) {
                effectiveRoot = subDirs.first().absoluteFilePath();
            } else {
                failAndClean(tr("便携版更新包结构无效（未包含 playfast.exe），已清理临时文件"), false);
                return;
            }
        }

        const QString runnerDir = QDir(stagingDir).filePath(QStringLiteral("runner"));
        if (!QDir().mkpath(runnerDir)) {
            failAndClean(tr("无法准备便携版临时升级器目录"), false);
            return;
        }
        const QString updaterExe = QDir(runnerDir).filePath(QStringLiteral("playfast_updater.exe"));
        if (!QFile::copy(appExePath, updaterExe)) {
            failAndClean(tr("无法复制便携版临时升级器"), false);
            return;
        }
        // 附带复制 app-local MSVC 运行库 DLL，确保裸机临时目录中可独立运行
        const QFileInfoList crtDlls = QDir(appDirPath).entryInfoList(
            {QStringLiteral("vcruntime*.dll"), QStringLiteral("msvcp*.dll"), QStringLiteral("concrt*.dll")},
            QDir::Files);
        for (const QFileInfo &dll : crtDlls) {
            QFile::copy(dll.absoluteFilePath(), QDir(runnerDir).filePath(dll.fileName()));
        }

        updateProgress(0.97, tr("准备就绪，正在替换并重启…"));
        postUi([this, stagingDir, updaterExe, effectiveRoot] {
            applyDownloadedAppUpdateOnUi(stagingDir, updaterExe, effectiveRoot);
        });
    }).detach();
#endif
}

void PackageManager::cancelAppUpdate()
{
    if ((m_appUpdateDownloading || m_appUpdateCheckBusy) && m_appUpdateCancelFlag) {
        m_appUpdateCancelFlag->store(true, std::memory_order_release);
        m_appUpdateStatus = tr("正在取消并清理临时文件…");
        emit appUpdateChanged();
    }
}

void PackageManager::applyDownloadedAppUpdateOnUi(const QString &stagingDir,
                                                  const QString &payloadPath,
                                                  const QString &extractedRootDir)
{
#if !defined(_WIN32)
    Q_UNUSED(stagingDir);
    Q_UNUSED(payloadPath);
    Q_UNUSED(extractedRootDir);
#else
    const QString appDir = QCoreApplication::applicationDirPath();
    const DWORD selfPid = static_cast<DWORD>(QCoreApplication::applicationPid());

    bool needElevation = false;
    if (!isCurrentProcessElevatedWin()) {
        if (!dirIsWritable(appDir)) {
            needElevation = true;
        } else if (m_installedBuild) {
            needElevation = isPlayfastServicePresentWin(false, appDir);
        } else {
            needElevation = isPlayfastServicePresentWin(true, appDir);
        }
    }

    std::wstring params;
    if (m_installedBuild) {
        params = L"--silent --update --relaunch --wait-pid " + std::to_wstring(selfPid)
            + L" --dir " + quoteWinCliArg(appDir)
            + L" --cleanup-dir " + quoteWinCliArg(stagingDir);
    } else {
        params = L"--apply-portable-update --relaunch --wait-pid " + std::to_wstring(selfPid)
            + L" --source " + quoteWinCliArg(extractedRootDir)
            + L" --target " + quoteWinCliArg(appDir)
            + L" --staging " + quoteWinCliArg(stagingDir);
    }

    const std::wstring exeW = QDir::toNativeSeparators(payloadPath).toStdWString();
    const std::wstring tempWorkW = QDir::toNativeSeparators(QDir::tempPath()).toStdWString();

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = needElevation ? L"runas" : nullptr;
    sei.lpFile = exeW.c_str();
    sei.lpParameters = params.c_str();
    sei.lpDirectory = tempWorkW.c_str();
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        const DWORD err = GetLastError();
        QDir(stagingDir).removeRecursively();
        m_appUpdateDownloading = false;
        m_appUpdateProgress = 0.0;
        m_appUpdateError = true;
        m_appUpdateCancelFlag.reset();
        if (err == ERROR_CANCELLED) {
            m_appUpdateStatus = tr("已取消管理员授权，临时更新包已清理");
        } else {
            m_appUpdateStatus = tr("启动升级程序失败（错误码 %1），临时更新包已清理").arg(static_cast<qulonglong>(err));
        }
        emit appUpdateChanged();
        return;
    }

    if (sei.hProcess != nullptr) {
        CloseHandle(sei.hProcess);
    }

    m_appUpdateDownloading = false;
    m_appUpdateAvailable = false;
    m_appUpdateProgress = 1.0;
    m_appUpdateError = false;
    m_appUpdateStatus = tr("正在应用更新并重启…");
    m_appUpdateCancelFlag.reset();
    emit appUpdateChanged();
    emit appUpdateQuitRequested();
#endif
}
