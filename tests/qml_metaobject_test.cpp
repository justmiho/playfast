#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QLibrary>
#include <QMetaMethod>
#include <QMetaObject>
#include <QMetaProperty>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <cstdio>
#include <string>

#ifndef PF_REPO_ROOT
#  define PF_REPO_ROOT "."
#endif

namespace {

int g_failures = 0;

void check(bool cond, const QString &msg)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg.toUtf8().constData());
        ++g_failures;
    }
}

using MetaObjLookupFn = const QMetaObject *(*)(const char *);

bool hasPublicInvokable(const QMetaObject *mo, const QByteArray &name)
{
    if (mo == nullptr) {
        return false;
    }
    for (int i = 0; i < mo->methodCount(); ++i) {
        const QMetaMethod m = mo->method(i);
        if (m.access() != QMetaMethod::Public) {
            continue;
        }
        if (m.methodType() != QMetaMethod::Method && m.methodType() != QMetaMethod::Slot) {
            continue;
        }
        if (m.name() == name) {
            return true;
        }
    }
    return false;
}

bool hasProperty(const QMetaObject *mo, const QByteArray &name)
{
    return mo != nullptr && mo->indexOfProperty(name.constData()) >= 0;
}

QString readTextFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        std::fprintf(stderr, "FAIL: cannot open %s\n", path.toUtf8().constData());
        ++g_failures;
        return {};
    }
    return QString::fromUtf8(f.readAll());
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);

    const QString dllPath = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("playfast_ui.dll"));
    QLibrary lib(dllPath);
    if (!lib.load()) {
        std::fprintf(stderr, "FAIL: cannot load %s: %s\n",
                     dllPath.toUtf8().constData(),
                     lib.errorString().toUtf8().constData());
        return 1;
    }
    auto lookup = reinterpret_cast<MetaObjLookupFn>(lib.resolve("pf_ui_meta_object"));
    if (lookup == nullptr) {
        std::fprintf(stderr, "FAIL: missing export pf_ui_meta_object\n");
        return 1;
    }

    const QMetaObject *launcherMo = lookup("SessionLauncher");
    const QMetaObject *agentMo = lookup("AgentController");
    const QMetaObject *packagesMo = lookup("PackageManager");
    check(launcherMo != nullptr, QStringLiteral("SessionLauncher metaObject must exist"));
    check(agentMo != nullptr, QStringLiteral("AgentController metaObject must exist"));
    check(packagesMo != nullptr, QStringLiteral("PackageManager metaObject must exist"));
    if (g_failures != 0) {
        return 1;
    }

    // Positive & negative controls proving property setters are NOT invokable unless marked Q_INVOKABLE.
    check(hasProperty(launcherMo, "agentBarEnabled"), QStringLiteral("SessionLauncher.agentBarEnabled property missing"));
    check(hasPublicInvokable(launcherMo, "setAgentBarEnabled"),
          QStringLiteral("SessionLauncher.setAgentBarEnabled must be Q_INVOKABLE"));
    check(hasProperty(launcherMo, "hostEnabled"), QStringLiteral("SessionLauncher.hostEnabled property missing"));
    check(!hasPublicInvokable(launcherMo, "setHostEnabled"),
          QStringLiteral("Negative control failed: SessionLauncher.setHostEnabled should not be Q_INVOKABLE"));

    const QString repoRoot = QString::fromUtf8(PF_REPO_ROOT);

    // 1. Validate HomeBackend.qml mock against SessionLauncher metaObject.
    {
        const QString homeBackend = readTextFile(repoRoot + QStringLiteral("/tests/qml/HomeBackend.qml"));
        const QRegularExpression fnRe(QStringLiteral(R"(^\s*function\s+([A-Za-z_][A-Za-z0-9_]*)\s*\()"),
                                      QRegularExpression::MultilineOption);
        auto it = fnRe.globalMatch(homeBackend);
        int fnCount = 0;
        while (it.hasNext()) {
            const QString name = it.next().captured(1);
            ++fnCount;
            check(hasPublicInvokable(launcherMo, name.toUtf8()),
                  QStringLiteral("HomeBackend.qml mock function '%1' is not Q_INVOKABLE on SessionLauncher").arg(name));
        }
        check(fnCount >= 10, QStringLiteral("Expected >= 10 mock functions in HomeBackend.qml, found %1").arg(fnCount));

        const QSet<QString> testOnlyProps{
            QStringLiteral("hasBuiltinServer"),
            QStringLiteral("saveServerCalls"),
            QStringLiteral("loginCalls"),
            QStringLiteral("registerCalls"),
            QStringLiteral("logoutCalls"),
            QStringLiteral("deleteAccountCalls"),
            QStringLiteral("lastDeleteAccountPassword"),
            QStringLiteral("sendEmailCodeCalls"),
            QStringLiteral("lastEmailCodeTarget"),
            QStringLiteral("lastSubmittedEmailCode"),
            QStringLiteral("lastInvitedCode"),
            QStringLiteral("startUpdateCalls"),
            QStringLiteral("cancelUpdateCalls"),
            QStringLiteral("serviceOnboardingDismissed"),
            QStringLiteral("serviceOnboardingCompleted"),
            QStringLiteral("installServiceCalls"),
            QStringLiteral("startServiceCalls"),
            QStringLiteral("stopServiceCalls"),
            QStringLiteral("uninstallServiceCalls"),
            QStringLiteral("dismissOnboardingCalls"),
            QStringLiteral("openedUrl"),
            QStringLiteral("copied"),
            QStringLiteral("attemptedId"),
            QStringLiteral("attemptedCode"),
            QStringLiteral("recalled"),
            QStringLiteral("removedId"),
            QStringLiteral("removedIds"),
        };
        const QRegularExpression propRe(
            QStringLiteral(R"(^\s*(?:readonly\s+)?property\s+[A-Za-z0-9_<>]+\s+([A-Za-z_][A-Za-z0-9_]*)\s*:)"),
            QRegularExpression::MultilineOption);
        auto pit = propRe.globalMatch(homeBackend);
        while (pit.hasNext()) {
            const QString prop = pit.next().captured(1);
            if (testOnlyProps.contains(prop)) {
                continue;
            }
            check(hasProperty(launcherMo, prop.toUtf8()),
                  QStringLiteral("HomeBackend.qml mock property '%1' missing on SessionLauncher").arg(prop));
        }
    }

    // 2. Validate mockAgentComponent in tst_agent_ui.qml against AgentController metaObject.
    {
        const QString tstAgent = readTextFile(repoRoot + QStringLiteral("/tests/qml/tst_agent_ui.qml"));
        const int startIdx = tstAgent.indexOf(QStringLiteral("id: mockAgentComponent"));
        const int endIdx = tstAgent.indexOf(QStringLiteral("id: mockThemeComponent"));
        check(startIdx >= 0 && endIdx > startIdx, QStringLiteral("Could not locate mockAgentComponent block"));
        if (startIdx >= 0 && endIdx > startIdx) {
            const QString block = tstAgent.mid(startIdx, endIdx - startIdx);
            const QRegularExpression fnRe(QStringLiteral(R"(^\s*function\s+([A-Za-z_][A-Za-z0-9_]*)\s*\()"),
                                          QRegularExpression::MultilineOption);
            auto it = fnRe.globalMatch(block);
            int fnCount = 0;
            while (it.hasNext()) {
                const QString name = it.next().captured(1);
                ++fnCount;
                check(hasPublicInvokable(agentMo, name.toUtf8()),
                      QStringLiteral("tst_agent_ui.qml mock function '%1' is not Q_INVOKABLE on AgentController")
                          .arg(name));
            }
            check(fnCount >= 15,
                  QStringLiteral("Expected >= 15 mock functions in mockAgentComponent, found %1").arg(fnCount));
        }
    }

    // 3. Scan all desktop/app/*.qml for direct launcher.<fn>( and packages.<fn>( calls.
    {
        QDir appDir(repoRoot + QStringLiteral("/desktop/app"));
        const QStringList qmlFiles = appDir.entryList({QStringLiteral("*.qml")}, QDir::Files);
        check(!qmlFiles.isEmpty(), QStringLiteral("No QML files found under desktop/app/"));
        const QRegularExpression launcherCallRe(QStringLiteral(R"(\blauncher\.([A-Za-z_][A-Za-z0-9_]*)\s*\()"));
        const QRegularExpression packagesCallRe(QStringLiteral(R"(\bpackages\.([A-Za-z_][A-Za-z0-9_]*)\s*\()"));

        for (const QString &file : qmlFiles) {
            const QString src = readTextFile(appDir.filePath(file));
            auto lit = launcherCallRe.globalMatch(src);
            while (lit.hasNext()) {
                const QString name = lit.next().captured(1);
                check(hasPublicInvokable(launcherMo, name.toUtf8()),
                      QStringLiteral("%1 calls launcher.%2(...) which is not Q_INVOKABLE on SessionLauncher")
                          .arg(file, name));
            }
            auto pit = packagesCallRe.globalMatch(src);
            while (pit.hasNext()) {
                const QString name = pit.next().captured(1);
                check(hasPublicInvokable(packagesMo, name.toUtf8()),
                      QStringLiteral("%1 calls packages.%2(...) which is not Q_INVOKABLE on PackageManager")
                          .arg(file, name));
            }
        }
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "qml_metaobject_test FAILED (%d issue(s))\n", g_failures);
        return 1;
    }
    std::puts("qml_metaobject_test: PASS");
    return 0;
}
