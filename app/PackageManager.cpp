#include "PackageManager.h"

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
#  include <winhttp.h>
#endif

namespace {

constexpr const char *kDefaultGithubBase = "https://github.com/justmiho/playfast/releases/latest/download/";
constexpr const char *kMirrorGhfastBase = "https://ghfast.top/https://github.com/justmiho/playfast/releases/latest/download/";
constexpr const char *kMirrorGhproxyBase = "https://gh-proxy.com/https://github.com/justmiho/playfast/releases/latest/download/";

QString normalizeBaseUrl(const QString &raw)
{
    QString s = raw.trimmed();
    while (s.endsWith(QLatin1Char('/'))) {
        s.chop(1);
    }
    if (!s.isEmpty()) {
        s.append(QLatin1Char('/'));
    }
    return s;
}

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
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        err = QStringLiteral("BCryptOpenAlgorithmProvider failed");
        return false;
    }
    DWORD objLen = 0, cbData = 0, hashLen = 0;
    if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cbData, 0) != 0
        || BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cbData, 0) != 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        err = QStringLiteral("BCryptGetProperty failed");
        return false;
    }
    std::vector<UCHAR> obj(objLen);
    std::vector<UCHAR> digest(hashLen);
    if (BCryptCreateHash(hAlg, &hHash, obj.data(), objLen, nullptr, 0, 0) != 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        err = QStringLiteral("BCryptCreateHash failed");
        return false;
    }

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        BCryptDestroyHash(hHash);
        BCryptCloseAlgorithmProvider(hAlg, 0);
        err = QStringLiteral("无法读取已下载文件进行校验");
        return false;
    }
    std::vector<char> buf(65536);
    while (!f.atEnd()) {
        const qint64 n = f.read(buf.data(), static_cast<qint64>(buf.size()));
        if (n < 0) {
            BCryptDestroyHash(hHash);
            BCryptCloseAlgorithmProvider(hAlg, 0);
            err = QStringLiteral("读取文件失败");
            return false;
        }
        if (n > 0 && BCryptHashData(hHash, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(n), 0) != 0) {
            BCryptDestroyHash(hHash);
            BCryptCloseAlgorithmProvider(hAlg, 0);
            err = QStringLiteral("SHA-256 计算失败");
            return false;
        }
    }
    const bool ok = (BCryptFinishHash(hHash, digest.data(), hashLen, 0) == 0);
    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!ok) {
        err = QStringLiteral("BCryptFinishHash failed");
        return false;
    }
    outHex = QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(digest.data()), static_cast<qsizetype>(digest.size())).toHex());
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
}

PackageManager::~PackageManager()
{
    {
        const std::lock_guard<std::mutex> lock(*m_postMutex);
        m_alive->store(false, std::memory_order_release);
    }
    if (m_aiCore.cancelFlag) m_aiCore.cancelFlag->store(true, std::memory_order_release);
    if (m_voicePack.cancelFlag) m_voicePack.cancelFlag->store(true, std::memory_order_release);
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
    if (sourceId == QStringLiteral("ghfast")) {
        return QString::fromLatin1(kMirrorGhfastBase);
    }
    if (sourceId == QStringLiteral("ghproxy")) {
        return QString::fromLatin1(kMirrorGhproxyBase);
    }
    if (sourceId == QStringLiteral("custom")) {
        return normalizeBaseUrl(customUrl);
    }
    return QString::fromLatin1(kDefaultGithubBase);
}

QString PackageManager::joinUrl(const QString &baseUrl, const QString &relativeOrAbsolute)
{
    const QString rel = relativeOrAbsolute.trimmed();
    if (rel.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)
        || rel.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)) {
        return rel;
    }
    const QString base = normalizeBaseUrl(baseUrl);
    if (base.isEmpty()) {
        return rel;
    }
    QString cleanRel = rel;
    while (cleanRel.startsWith(QLatin1Char('/'))) {
        cleanRel.remove(0, 1);
    }
    return base + cleanRel;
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
        slot->status = tr("请先填写自定义下载源地址");
        emit stateChanged();
        return;
    }
    const QString targetRoot = chooseWritablePackagesDir();
    if (targetRoot.isEmpty()) {
        slot->status = tr("找不到可写的数据包存储目录");
        emit stateChanged();
        return;
    }
    m_packagesDir = targetRoot;

    auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
    slot->busy = true;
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
            postUi([this, pkgId, msg] {
                if (PkgSlot *s = slotFor(pkgId)) {
                    s->busy = false;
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

        const QJsonDocument doc = QJsonDocument::fromJson(manifestBytes);
        if (!doc.isObject()) {
            finishWithError(tr("下载源返回的 manifest.json 格式无效"));
            return;
        }
        const QJsonObject root = doc.object();
        const QJsonObject pkgObj = root.value(QStringLiteral("packages")).toObject().value(pkgId).toObject();
        const QString fileName = pkgObj.value(QStringLiteral("file")).toString().trimmed();
        const QString expectedSha = pkgObj.value(QStringLiteral("sha256")).toString().trimmed().toLower();
        const QString pkgVersion = pkgObj.value(QStringLiteral("version")).toString(
            root.value(QStringLiteral("version")).toString()).trimmed();
        const qint64 declaredSize = static_cast<qint64>(pkgObj.value(QStringLiteral("size")).toDouble(0.0));
        if (fileName.isEmpty()) {
            finishWithError(tr("当前下载源的清单中未包含 %1 数据包").arg(pkgId));
            return;
        }

        const QString pkgUrl = joinUrl(baseUrl, fileName);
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
        slot->status = tr("卸载失败：文件可能正被使用，请先断开远端会话再试");
        emit stateChanged();
        return;
    }
    slot->status = tr("已移除数据包");
    refreshStatus();
}
