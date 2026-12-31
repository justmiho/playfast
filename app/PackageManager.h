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
    Q_PROPERTY(double aiCoreProgress READ aiCoreProgress NOTIFY stateChanged)
    Q_PROPERTY(QString aiCoreStatus READ aiCoreStatus NOTIFY stateChanged)

    Q_PROPERTY(bool voicePackInstalled READ voicePackInstalled NOTIFY stateChanged)
    Q_PROPERTY(QString voicePackVersion READ voicePackVersion NOTIFY stateChanged)
    Q_PROPERTY(QString voicePackPath READ voicePackPath NOTIFY stateChanged)
    Q_PROPERTY(bool voicePackBusy READ voicePackBusy NOTIFY stateChanged)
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
    double aiCoreProgress() const { return m_aiCore.progress; }
    QString aiCoreStatus() const { return m_aiCore.status; }

    bool voicePackInstalled() const { return m_voicePack.installed; }
    QString voicePackVersion() const { return m_voicePack.version; }
    QString voicePackPath() const { return m_voicePack.path; }
    bool voicePackBusy() const { return m_voicePack.busy; }
    double voicePackProgress() const { return m_voicePack.progress; }
    QString voicePackStatus() const { return m_voicePack.status; }

    Q_INVOKABLE void refreshStatus();
    Q_INVOKABLE void setDownloadSource(const QString &sourceId, const QString &customUrl = QString());
    Q_INVOKABLE void installPackage(const QString &packageId);
    Q_INVOKABLE void cancelDownload(const QString &packageId);
    Q_INVOKABLE void removePackage(const QString &packageId);

    // Pure helpers exposed for unit tests.
    static QString resolveBaseUrl(const QString &sourceId, const QString &customUrl);
    static QString joinUrl(const QString &baseUrl, const QString &relativeOrAbsolute);

signals:
    void stateChanged();
    void sourceChanged();

private:
    struct PkgSlot {
        bool installed = false;
        QString version;
        QString path;
        bool busy = false;
        double progress = 0.0;
        QString status;
        std::shared_ptr<std::atomic<bool>> cancelFlag;
    };

    PkgSlot *slotFor(const QString &packageId);
    QString chooseWritablePackagesDir() const;
    void postUi(std::function<void()> fn);

    bool m_installedBuild = false;
    QString m_packagesDir;
    QString m_sourceId = QStringLiteral("github");
    QString m_customSourceUrl;

    PkgSlot m_aiCore;
    PkgSlot m_voicePack;

    std::shared_ptr<std::atomic<bool>> m_alive;
    std::shared_ptr<std::mutex> m_postMutex;
};
