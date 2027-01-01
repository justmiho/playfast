// 主程序手动检查更新、SHA-256 强制校验、便携版原子覆盖升级与零残留清理单元测试：
//   1. SemVer 2.0 / 预发布后缀 / 多位版本号 / 日期版本号比较；
//   2. 异常退出的历史 playfast_update_stage_<dead_pid>_* 临时目录自动扫尾（绝不误删存活进程目录）；
//   3. 本地回环 HTTP 更新源检查（已是最新 / 发现新版 / SHA-256 篡改包拦截并零残留删除临时目录）；
//   4. playfast.exe --apply-portable-update 全链路（覆盖新文件、清理旧版废弃文件与空目录、
//      保留用户私放文件与 packages/、不生成 .playfast_manifest、临时 staging 含升级器自身 100% 自删除）；
//   5. playfast.exe --cleanup-update-dir 重启后自洁扫尾测试。

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "PackageManager.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSettings>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

namespace fs = std::filesystem;

#define CHECK(cond)                                                                                    \
    do {                                                                                               \
        if (!(cond)) {                                                                                 \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            std::fflush(stderr);                                                                       \
            return 1;                                                                                  \
        }                                                                                              \
    } while (0)

namespace {

bool writeBytes(const QString &path, const QByteArray &data)
{
    const QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return f.write(data) == data.size();
}

bool waitUntil(int timeoutMs, const std::function<bool()> &pred)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (pred()) {
            return true;
        }
        Sleep(15);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return pred();
}

DWORD spawnExitedProcessAndGetDeadPid()
{
    wchar_t comspec[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"ComSpec", comspec, MAX_PATH) == 0) {
        wcscpy_s(comspec, L"C:\\Windows\\System32\\cmd.exe");
    }
    std::wstring cmd = L"\"";
    cmd += comspec;
    cmd += L"\" /d /c exit 0";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(comspec, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return 0;
    }
    const DWORD pid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hProcess);
    Sleep(30);
    return pid;
}

class MiniHttpServer {
public:
    QByteArray manifestJson;
    QByteArray payloadBytes;

    bool start()
    {
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            return false;
        }
        m_wsaStarted = true;
        m_listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (m_listenSock == INVALID_SOCKET) {
            return false;
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(m_listenSock, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
            return false;
        }
        int len = sizeof(addr);
        if (getsockname(m_listenSock, reinterpret_cast<sockaddr *>(&addr), &len) != 0) {
            return false;
        }
        m_port = ntohs(addr.sin_port);
        if (listen(m_listenSock, 8) != 0) {
            return false;
        }
        m_running.store(true, std::memory_order_release);
        m_thread = std::thread([this] { serveLoop(); });
        return true;
    }

    ~MiniHttpServer()
    {
        stop();
    }

    void stop()
    {
        m_running.store(false, std::memory_order_release);
        if (m_listenSock != INVALID_SOCKET) {
            closesocket(m_listenSock);
            m_listenSock = INVALID_SOCKET;
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
        if (m_wsaStarted) {
            WSACleanup();
            m_wsaStarted = false;
        }
    }

    QString baseUrl() const
    {
        return QStringLiteral("http://127.0.0.1:%1/").arg(m_port);
    }

private:
    void serveLoop()
    {
        while (m_running.load(std::memory_order_acquire)) {
            SOCKET client = accept(m_listenSock, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                break;
            }
            char reqBuf[2048]{};
            const int n = recv(client, reqBuf, sizeof(reqBuf) - 1, 0);
            if (n > 0) {
                const QByteArray req(reqBuf, n);
                QByteArray body;
                QByteArray contentType = "application/octet-stream";
                int status = 200;
                if (req.startsWith("GET /manifest.json ")) {
                    body = manifestJson;
                    contentType = "application/json; charset=utf-8";
                } else if (req.startsWith("GET /playfast-win64-0.2.0-portable.zip ")) {
                    body = payloadBytes;
                    contentType = "application/zip";
                } else {
                    status = 404;
                    body = "Not Found";
                }
                const QByteArray header = QByteArray("HTTP/1.1 ")
                    + (status == 200 ? QByteArray("200 OK\r\n") : QByteArray("404 Not Found\r\n"))
                    + "Content-Type: " + contentType + "\r\n"
                    + "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                    + "Connection: close\r\n\r\n";
                send(client, header.constData(), static_cast<int>(header.size()), 0);
                if (!body.isEmpty()) {
                    send(client, body.constData(), static_cast<int>(body.size()), 0);
                }
            }
            shutdown(client, SD_BOTH);
            closesocket(client);
        }
    }

    bool m_wsaStarted = false;
    SOCKET m_listenSock = INVALID_SOCKET;
    uint16_t m_port = 0;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
};

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);

    const QString sbRoot = QDir::cleanPath(
        QDir(QDir::tempPath())
            .filePath(QStringLiteral("pf_auto_upd_test_%1_%2")
                          .arg(QCoreApplication::applicationPid())
                          .arg(GetTickCount64())));
    QDir(sbRoot).removeRecursively();
    QDir().mkpath(sbRoot);

    struct SandboxGuard {
        QString root;
        ~SandboxGuard() { QDir(root).removeRecursively(); }
    } sbGuard{sbRoot};

    // 将 QSettings 重定向到沙盒 INI 目录，绝不污染本机注册表配置
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, QDir(sbRoot).filePath(QStringLiteral("settings")));

    // -----------------------------------------------------------------------
    // 1. SemVer 版本号比较测试
    // -----------------------------------------------------------------------
    CHECK(PackageManager::compareVersions(QStringLiteral("0.1.0"), QStringLiteral("0.1.0")) == 0);
    CHECK(PackageManager::compareVersions(QStringLiteral("v0.1.0"), QStringLiteral("0.1.0")) == 0);
    CHECK(PackageManager::compareVersions(QStringLiteral("0.1"), QStringLiteral("0.1.0")) == 0);
    CHECK(PackageManager::compareVersions(QStringLiteral("0.1.0"), QStringLiteral("0.2.0")) < 0);
    CHECK(PackageManager::compareVersions(QStringLiteral("0.2.0"), QStringLiteral("0.10.0")) < 0);
    CHECK(PackageManager::compareVersions(QStringLiteral("0.10.0"), QStringLiteral("0.2.0")) > 0);
    CHECK(PackageManager::compareVersions(QStringLiteral("0.1.0-dev"), QStringLiteral("0.1.0")) < 0);
    CHECK(PackageManager::compareVersions(QStringLiteral("0.2.0-beta.1"), QStringLiteral("0.1.0")) > 0);
    CHECK(PackageManager::compareVersions(QStringLiteral("0.2.0-beta.1"), QStringLiteral("0.2.0-beta.2")) < 0);
    CHECK(PackageManager::compareVersions(QStringLiteral("0.2.0"), QStringLiteral("0.2.0-rc.1")) > 0);
    CHECK(PackageManager::compareVersions(QStringLiteral("20261230"), QStringLiteral("20261231")) < 0);

    // -----------------------------------------------------------------------
    // 2. 孤儿临时更新目录自动清理测试（删已退出 PID，保留存活当前 PID）
    // -----------------------------------------------------------------------
    {
        const QString fakeTempRoot = QDir(sbRoot).filePath(QStringLiteral("fake_temp"));
        const DWORD deadPid = spawnExitedProcessAndGetDeadPid();
        CHECK(deadPid != 0);
        const QString deadStage =
            QDir(fakeTempRoot).filePath(QStringLiteral("playfast_update_stage_%1_1").arg(deadPid));
        const QString liveStage = QDir(fakeTempRoot)
                                      .filePath(QStringLiteral("playfast_update_stage_%1_1")
                                                    .arg(QCoreApplication::applicationPid()));
        CHECK(writeBytes(QDir(deadStage).filePath(QStringLiteral("stale.part")), QByteArrayLiteral("junk")));
        CHECK(writeBytes(QDir(liveStage).filePath(QStringLiteral("active.part")), QByteArrayLiteral("keep")));

        const int swept = PackageManager::sweepStaleUpdateTempDirs(fakeTempRoot);
        CHECK(swept == 1);
        CHECK(!QFileInfo::exists(deadStage));
        CHECK(QFileInfo::exists(liveStage));
    }

    // -----------------------------------------------------------------------
    // 3. 本地 HTTP 更新源检查与篡改包 SHA-256 拒绝并零残留清理测试
    // -----------------------------------------------------------------------
    {
        MiniHttpServer server;
        const QByteArray genuineZipBytes("genuine-zip-payload-for-sha256-test");
        const QString genuineSha =
            QString::fromLatin1(QCryptographicHash::hash(genuineZipBytes, QCryptographicHash::Sha256).toHex());

        QJsonObject portablePkg;
        portablePkg.insert(QStringLiteral("kind"), QStringLiteral("client-portable"));
        portablePkg.insert(QStringLiteral("version"), QStringLiteral("0.2.0"));
        portablePkg.insert(QStringLiteral("file"), QStringLiteral("playfast-win64-0.2.0-portable.zip"));
        portablePkg.insert(QStringLiteral("size"), static_cast<qint64>(genuineZipBytes.size()));
        portablePkg.insert(QStringLiteral("sha256"), genuineSha);

        QJsonObject pkgs;
        pkgs.insert(QStringLiteral("portable"), portablePkg);

        QJsonObject root;
        root.insert(QStringLiteral("schema"), 1);
        root.insert(QStringLiteral("version"), QStringLiteral("0.2.0"));
        root.insert(QStringLiteral("packages"), pkgs);

        server.manifestJson = QJsonDocument(root).toJson(QJsonDocument::Compact);
        // 故意返回被篡改的字节（大小相同但 SHA-256 不同）以验证校验拦截与临时文件 100% 清理
        server.payloadBytes = QByteArray("TAMPERED-zip-payload-for-sha256-tes");
        CHECK(server.payloadBytes.size() == genuineZipBytes.size());
        CHECK(server.start());

        PackageManager pm(/*installedBuild=*/false);
        pm.setDownloadSource(QStringLiteral("custom"), server.baseUrl());

        // 3a. 当前版本已是 0.2.0 -> 显示已是最新
        pm.checkForAppUpdates(QStringLiteral("0.2.0"));
        CHECK(waitUntil(5000, [&] { return !pm.appUpdateCheckBusy(); }));
        CHECK(!pm.appUpdateAvailable());
        CHECK(!pm.appUpdateError());
        CHECK(pm.appUpdateStatus().contains(QStringLiteral("最新")));

        // 3b. 当前版本 0.1.0 -> 发现新版本 0.2.0
        pm.checkForAppUpdates(QStringLiteral("0.1.0"));
        CHECK(waitUntil(5000, [&] { return !pm.appUpdateCheckBusy(); }));
        CHECK(pm.appUpdateAvailable());
        CHECK(!pm.appUpdateError());
        CHECK(pm.appUpdateVersion() == QStringLiteral("0.2.0"));

        // 3c. 下载被篡改包 -> SHA-256 校验拦截，且 %TEMP% 中零残留临时更新目录
        const QString selfStagePattern =
            QStringLiteral("playfast_update_stage_%1_*").arg(QCoreApplication::applicationPid());
        pm.startAppUpdate();
        CHECK(waitUntil(5000, [&] { return !pm.appUpdateDownloading(); }));
        CHECK(pm.appUpdateError());
        CHECK(pm.appUpdateStatus().contains(QStringLiteral("SHA-256")));
        const QFileInfoList leftoverStages =
            QDir(QDir::tempPath()).entryInfoList({selfStagePattern}, QDir::Dirs | QDir::NoDotAndDotDot);
        CHECK(leftoverStages.isEmpty());
    }

    // -----------------------------------------------------------------------
    // 4. playfast.exe --apply-portable-update & --cleanup-update-dir 全链路测试
    // -----------------------------------------------------------------------
    {
        const QString binDir = QCoreApplication::applicationDirPath();
        const QString playfastExe = QDir(binDir).filePath(QStringLiteral("playfast.exe"));
        CHECK(QFileInfo::exists(playfastExe));

        // 4a. 构造便携版 v1 目录（含旧版废弃文件、用户私放配置与 packages/ 数据包）
        const QString portableAppDir = QDir(sbRoot).filePath(QStringLiteral("portable_app"));
        CHECK(writeBytes(QDir(portableAppDir).filePath(QStringLiteral("playfast.exe")), QByteArrayLiteral("v1-exe")));
        CHECK(writeBytes(QDir(portableAppDir).filePath(QStringLiteral("obsolete_v1.dll")), QByteArrayLiteral("old")));
        CHECK(writeBytes(QDir(portableAppDir).filePath(QStringLiteral("old_qml/Legacy.qml")), QByteArrayLiteral("old")));
        CHECK(writeBytes(QDir(portableAppDir).filePath(QStringLiteral(".playfast_portable_files")),
                         QByteArrayLiteral("playfast.exe\nobsolete_v1.dll\nold_qml/Legacy.qml\n")));
        CHECK(writeBytes(QDir(portableAppDir).filePath(QStringLiteral("user_notes.txt")), QByteArrayLiteral("keep-me")));
        CHECK(writeBytes(QDir(portableAppDir).filePath(QStringLiteral("packages/ai-core/core.json")),
                         QByteArrayLiteral("{\"version\":\"0.1.0\"}")));

        // 4b. 构造临时更新目录（extracted/ 放新版文件，runner/ 放临时升级器）
        const QString stageDir = QDir(sbRoot).filePath(QStringLiteral("playfast_update_stage_e2e"));
        const QString extractedDir = QDir(stageDir).filePath(QStringLiteral("extracted"));
        const QString runnerDir = QDir(stageDir).filePath(QStringLiteral("runner"));
        QDir().mkpath(extractedDir);
        QDir().mkpath(runnerDir);

        CHECK(QFile::copy(playfastExe, QDir(extractedDir).filePath(QStringLiteral("playfast.exe"))));
        CHECK(writeBytes(QDir(extractedDir).filePath(QStringLiteral("new_v2.dll")), QByteArrayLiteral("v2-dll")));
        CHECK(writeBytes(QDir(extractedDir).filePath(QStringLiteral("bridge/host_bridge.py")),
                         QByteArrayLiteral("# v2 bridge\n")));

        const QString updaterExe = QDir(runnerDir).filePath(QStringLiteral("playfast_updater.exe"));
        CHECK(QFile::copy(playfastExe, updaterExe));
        const QFileInfoList crtDlls = QDir(binDir).entryInfoList(
            {QStringLiteral("vcruntime*.dll"), QStringLiteral("msvcp*.dll"), QStringLiteral("concrt*.dll")},
            QDir::Files);
        for (const QFileInfo &dll : crtDlls) {
            QFile::copy(dll.absoluteFilePath(), QDir(runnerDir).filePath(dll.fileName()));
        }

        QProcess proc;
        proc.setWorkingDirectory(QDir::tempPath());
        proc.start(updaterExe,
                   {QStringLiteral("--apply-portable-update"),
                    QStringLiteral("--source"),
                    QDir::toNativeSeparators(extractedDir),
                    QStringLiteral("--target"),
                    QDir::toNativeSeparators(portableAppDir),
                    QStringLiteral("--staging"),
                    QDir::toNativeSeparators(stageDir)});
        CHECK(proc.waitForStarted(5000));
        CHECK(proc.waitForFinished(15000));
        CHECK(proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0);

        // 验证新文件生效、旧版废弃文件与空目录清理干净、用户文件与 packages/ 完好无损、未写入 .playfast_manifest
        CHECK(QFileInfo::exists(QDir(portableAppDir).filePath(QStringLiteral("playfast.exe"))));
        CHECK(QFileInfo::exists(QDir(portableAppDir).filePath(QStringLiteral("new_v2.dll"))));
        CHECK(QFileInfo::exists(QDir(portableAppDir).filePath(QStringLiteral("bridge/host_bridge.py"))));
        CHECK(!QFileInfo::exists(QDir(portableAppDir).filePath(QStringLiteral("obsolete_v1.dll"))));
        CHECK(!QFileInfo::exists(QDir(portableAppDir).filePath(QStringLiteral("old_qml/Legacy.qml"))));
        CHECK(!QFileInfo::exists(QDir(portableAppDir).filePath(QStringLiteral("old_qml"))));
        CHECK(!QFileInfo::exists(QDir(portableAppDir).filePath(QStringLiteral(".playfast_manifest"))));
        CHECK(QFileInfo::exists(QDir(portableAppDir).filePath(QStringLiteral(".playfast_portable_files"))));
        CHECK(QFileInfo::exists(QDir(portableAppDir).filePath(QStringLiteral("user_notes.txt"))));
        CHECK(QFileInfo::exists(QDir(portableAppDir).filePath(QStringLiteral("packages/ai-core/core.json"))));

        // 等待后台自清理移除整个 stageDir（含 runner/playfast_updater.exe）
        CHECK(waitUntil(6000, [&] { return !QFileInfo::exists(stageDir); }));

        // 4c. 验证 --cleanup-update-dir 重启后自洁扫尾
        const QString postCleanDir = QDir(sbRoot).filePath(QStringLiteral("post_relaunch_cleanup"));
        CHECK(writeBytes(QDir(postCleanDir).filePath(QStringLiteral("residual.tmp")), QByteArrayLiteral("clean-me")));
        QProcess cleanProc;
        cleanProc.start(QDir(portableAppDir).filePath(QStringLiteral("playfast.exe")),
                        {QStringLiteral("--version"),
                         QStringLiteral("--cleanup-update-dir"),
                         QDir::toNativeSeparators(postCleanDir)});
        CHECK(cleanProc.waitForStarted(5000));
        CHECK(cleanProc.waitForFinished(10000));
        CHECK(cleanProc.exitCode() == 0);
        CHECK(!QFileInfo::exists(postCleanDir));

        // 4d. 验证便携版替换遇到文件锁定时自动回滚旧文件、清理临时目录且 --no-ui 不阻塞弹窗
        const QString lockedAppDir = QDir(sbRoot).filePath(QStringLiteral("portable_locked_app"));
        const QString lockedFilePath = QDir(lockedAppDir).filePath(QStringLiteral("locked.dll"));
        const QString firstFilePath = QDir(lockedAppDir).filePath(QStringLiteral("a_first.dll"));
        CHECK(writeBytes(firstFilePath, QByteArrayLiteral("v1-first")));
        CHECK(writeBytes(lockedFilePath, QByteArrayLiteral("v1-locked")));
        CHECK(writeBytes(QDir(lockedAppDir).filePath(QStringLiteral("playfast.exe")), QByteArrayLiteral("v1-exe")));

        const QString failStageDir = QDir(sbRoot).filePath(QStringLiteral("playfast_update_stage_fail"));
        const QString failExtracted = QDir(failStageDir).filePath(QStringLiteral("extracted"));
        const QString failRunner = QDir(failStageDir).filePath(QStringLiteral("runner"));
        QDir().mkpath(failExtracted);
        QDir().mkpath(failRunner);
        CHECK(writeBytes(QDir(failExtracted).filePath(QStringLiteral("a_first.dll")), QByteArrayLiteral("v2-first")));
        CHECK(writeBytes(QDir(failExtracted).filePath(QStringLiteral("locked.dll")), QByteArrayLiteral("v2-locked")));
        CHECK(writeBytes(QDir(failExtracted).filePath(QStringLiteral("z_extra.dll")), QByteArrayLiteral("v2-extra")));

        const QString failUpdaterExe = QDir(failRunner).filePath(QStringLiteral("playfast_updater.exe"));
        CHECK(QFile::copy(playfastExe, failUpdaterExe));
        for (const QFileInfo &dll : crtDlls) {
            QFile::copy(dll.absoluteFilePath(), QDir(failRunner).filePath(dll.fileName()));
        }

        const std::wstring lockedW = QDir::toNativeSeparators(lockedFilePath).toStdWString();
        HANDLE lockHandle = CreateFileW(lockedW.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(lockHandle != INVALID_HANDLE_VALUE);
        struct HandleGuard {
            HANDLE handle = INVALID_HANDLE_VALUE;
            void close()
            {
                if (handle != INVALID_HANDLE_VALUE) {
                    CloseHandle(handle);
                    handle = INVALID_HANDLE_VALUE;
                }
            }
            ~HandleGuard() { close(); }
        } lockGuard{lockHandle};

        QProcess failProc;
        failProc.setWorkingDirectory(QDir::tempPath());
        failProc.start(failUpdaterExe,
                       {QStringLiteral("--apply-portable-update"),
                        QStringLiteral("--no-ui"),
                        QStringLiteral("--source"),
                        QDir::toNativeSeparators(failExtracted),
                        QStringLiteral("--target"),
                        QDir::toNativeSeparators(lockedAppDir),
                        QStringLiteral("--staging"),
                        QDir::toNativeSeparators(failStageDir)});
        CHECK(failProc.waitForStarted(5000));
        CHECK(failProc.waitForFinished(15000));
        lockGuard.close();
        CHECK(failProc.exitStatus() == QProcess::NormalExit && failProc.exitCode() == 3);

        // 验证已替换的第一个文件完整回滚回 v1，且未残留多余新文件
        QFile verifyFirst(firstFilePath);
        CHECK(verifyFirst.open(QIODevice::ReadOnly));
        CHECK(verifyFirst.readAll() == QByteArrayLiteral("v1-first"));
        verifyFirst.close();
        QFile verifyLocked(lockedFilePath);
        CHECK(verifyLocked.open(QIODevice::ReadOnly));
        CHECK(verifyLocked.readAll() == QByteArrayLiteral("v1-locked"));
        verifyLocked.close();
        CHECK(!QFileInfo::exists(QDir(lockedAppDir).filePath(QStringLiteral("z_extra.dll"))));
        CHECK(waitUntil(6000, [&] { return !QFileInfo::exists(failStageDir); }));
    }

    std::printf("auto_update_test passed.\n");
    return 0;
}
