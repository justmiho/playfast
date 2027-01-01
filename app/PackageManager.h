#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>

#include <atomic>
#include <memory>
#include <mutex>

class PackageManager : public QObject {
    Q_OBJECT

    Q_PROPERTY(bool supported READ supported CONSTANT)
    Q_PROPERTY(QString packagesDir READ packagesDir NOTIFY stateChanged)
    Q_PROPERTY(QString sourceId READ sourceId NOTIFY sourceChanged)
    Q_PROPERTY(QString customSourceUrl READ customSourceUrl NOTIFY sourceChanged)
    Q_PROPERTY(QString effectiveSourceUrl READ effectiveSourceUrl NOTIFY sourceChanged)
    Q_PROPERTY(QVariantList sourcePresets READ sourcePresets CONSTANT)

    Q_PROPERTY(bool aiCoreInstalled READ aiCoreInstalled NOTIFY stateChanged)
    Q_PROPERTY(QString aiCoreVersion READ aiCoreVersion NOTIFY stateChanged)
    Q_PROPERTY(QString aiCorePath READ aiCorePath NOTIFY stateChanged)
    Q_PROPERTY(bool aiCoreBusy READ aiCoreBusy NOTIFY stateChanged)
    Q_PROPERTY(bool aiCoreError READ aiCoreError NOTIFY stateChanged)
    Q_PROPERTY(double aiCoreProgress READ aiCoreProgress NOTIFY stateChanged)
    Q_PROPERTY(QString aiCoreStatus READ aiCoreStatus NOTIFY stateChanged)

    Q_PROPERTY(bool voicePackInstalled READ voicePackInstalled NOTIFY stateChanged)
    Q_PROPERTY(QString voicePackVersion READ voicePackVersion NOTIFY stateChanged)
    Q_PROPERTY(QString voicePackPath READ voicePackPath NOTIFY stateChanged)
    Q_PROPERTY(bool voicePackBusy READ voicePackBusy NOTIFY stateChanged)
    Q_PROPERTY(bool voicePackError READ voicePackError NOTIFY stateChanged)
    Q_PROPERTY(double voicePackProgress READ voicePackProgress NOTIFY stateChanged)
    Q_PROPERTY(QString voicePackStatus READ voicePackStatus NOTIFY stateChanged)

public:
    explicit PackageManager(bool installedBuild, QObject *parent = nullptr);
    ~PackageManager() override;

    bool supported() const;
    QString packagesDir() const { return m_packagesDir; }
    QString sourceId() const { return m_sourceId; }
    QString customSourceUrl() const { return m_customSourceUrl; }
    QString effectiveSourceUrl() const;
    QVariantList sourcePresets() const;

    bool aiCoreInstalled() const { return m_aiCore.installed; }
    QString aiCoreVersion() const { return m_aiCore.version; }
    QString aiCorePath() const { return m_aiCore.path; }
    bool aiCoreBusy() const { return m_aiCore.busy; }
    bool aiCoreError() const { return m_aiCore.error; }
    double aiCoreProgress() const { return m_aiCore.progress; }
    QString aiCoreStatus() const { return m_aiCore.status; }

    bool voicePackInstalled() const { return m_voicePack.installed; }
    QString voicePackVersion() const { return m_voicePack.version; }
    QString voicePackPath() const { return m_voicePack.path; }
    bool voicePackBusy() const { return m_voicePack.busy; }
    bool voicePackError() const { return m_voicePack.error; }
    double voicePackProgress() const { return m_voicePack.progress; }
    QString voicePackStatus() const { return m_voicePack.status; }

    Q_INVOKABLE void refreshStatus();
    Q_INVOKABLE void setDownloadSource(const QString &sourceId, const QString &customUrl = QString());
    Q_INVOKABLE void installPackage(const QString &packageId);
    Q_INVOKABLE void cancelDownload(const QString &packageId);
    Q_INVOKABLE void removePackage(const QString &packageId);

    // 主程序手动检查更新与一键升级（1C 模式：仅用户手动触发，不后台自动轮询，升级/取消/失败零残留清理）
    bool appUpdateCheckBusy() const { return m_appUpdateCheckBusy; }
    bool appUpdateDownloading() const { return m_appUpdateDownloading; }
    bool appUpdateAvailable() const { return m_appUpdateAvailable; }
    bool appUpdateError() const { return m_appUpdateError; }
    double appUpdateProgress() const { return m_appUpdateProgress; }
    QString appUpdateVersion() const { return m_appUpdateVersion; }
    QString appUpdateStatus() const { return m_appUpdateStatus; }
    qint64 appUpdateBytes() const { return m_appUpdateBytes; }

    void checkForAppUpdates(const QString &currentVersion);
    void startAppUpdate();
    void cancelAppUpdate();

    // Pure helpers exposed for unit tests.
    static QString resolveBaseUrl(const QString &sourceId, const QString &customUrl);
    static QString joinUrl(const QString &baseUrl, const QString &relativeOrAbsolute);
    static int compareVersions(const QString &lhs, const QString &rhs);
    static int sweepStaleUpdateTempDirs(const QString &tempRootDir);

signals:
    void stateChanged();
    void sourceChanged();
    void appUpdateChanged();
    void appUpdateQuitRequested();

private:
    struct PkgSlot {
        bool installed = false;
        QString version;
        QString path;
        bool busy = false;
        bool error = false;
        double progress = 0.0;
        QString status;
        std::shared_ptr<std::atomic<bool>> cancelFlag;
    };

    PkgSlot *slotFor(const QString &packageId);
    QString chooseWritablePackagesDir() const;
    void postUi(std::function<void()> fn);
    void applyDownloadedAppUpdateOnUi(const QString &stagingDir,
                                      const QString &payloadPath,
                                      const QString &extractedRootDir);

    bool m_installedBuild = false;
    QString m_packagesDir;
    QString m_sourceId = QStringLiteral("github");
    QString m_customSourceUrl;

    PkgSlot m_aiCore;
    PkgSlot m_voicePack;

    bool m_appUpdateCheckBusy = false;
    bool m_appUpdateDownloading = false;
    bool m_appUpdateAvailable = false;
    bool m_appUpdateError = false;
    double m_appUpdateProgress = 0.0;
    QString m_appUpdateVersion;
    QString m_appUpdateFileName;
    QString m_appUpdateSha256;
    QString m_appUpdateDownloadUrl;
    QString m_appUpdateStatus;
    qint64 m_appUpdateBytes = 0;
    std::shared_ptr<std::atomic<bool>> m_appUpdateCancelFlag;

    std::shared_ptr<std::atomic<bool>> m_alive;
    std::shared_ptr<std::mutex> m_postMutex;
};
