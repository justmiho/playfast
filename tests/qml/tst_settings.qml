import QtQuick
import QtQuick.Controls
import QtTest
import "../../app" as Client

Item {
    id: stage
    width: 1060; height: 640
    SystemPalette { id: systemColors; colorGroup: SystemPalette.Active }
    Component { id: backendComponent; HomeBackend {} }
    Component {
        id: settingsComponent
        Client.SettingsPage {
            anchors.fill: parent
            darkMode: backend.themeMode !== "light"
            accent: systemColors.accent
        }
    }

    TestCase {
        name: "SettingsPage"
        when: windowShown
        property var settings
        property var backend
        property int backCount: 0

        function init() {
            backCount = 0
            backend = createTemporaryObject(backendComponent, stage)
            settings = createTemporaryObject(settingsComponent, stage, { backend: backend })
            verify(settings !== null)
            settings.backRequested.connect(function() { backCount += 1 })
            waitForRendering(settings)
        }

        function control(name) {
            const result = findChild(settings, name)
            verify(result !== null, name)
            return result
        }

        function test_displayTabAndThemeSelection() {
            const sidebar = control("settingsSidebar")
            const displayTab = control("settingsTab-display")
            const displayPanel = control("settingsPanel-display")
            const optSystem = control("themeMode-system")
            const optLight = control("themeMode-light")
            const optDark = control("themeMode-dark")

            verify(sidebar.visible)
            verify(displayTab.selected)
            verify(displayPanel.visible)
            compare(backend.themeMode, "system")
            verify(optSystem.selected)
            compare(findChild(optSystem, "themeModeBorder").border.color, settings.accent)

            // 切换浅色模式
            mouseClick(optLight)
            compare(backend.themeMode, "light")
            verify(optLight.selected)
            verify(!optSystem.selected)
            verify(!settings.darkMode)
            compare(findChild(optLight, "themeModeBorder").border.color, settings.accent)

            // 切换深色模式
            mouseClick(optDark)
            compare(backend.themeMode, "dark")
            verify(optDark.selected)
            verify(settings.darkMode)
            compare(findChild(optDark, "themeModeBorder").border.color, settings.accent)

            // 切回跟随系统
            mouseClick(optSystem)
            compare(backend.themeMode, "system")
            verify(optSystem.selected)
        }

        function test_backNavigation() {
            const backBtn = control("settingsBackButton")
            mouseClick(backBtn)
            compare(backCount, 1)

            settings.forceActiveFocus()
            keyClick(Qt.Key_Escape)
            compare(backCount, 2)
        }

        function test_networkTabAndRelayServerConfig() {
            const displayTab = control("settingsTab-display")
            const networkTab = control("settingsTab-network")
            const displayPanel = control("settingsPanel-display")
            const networkPanel = control("settingsPanel-network")
            const statusText = control("networkRelayStatusText")
            const summaryCard = control("serverAccountSummaryCard")
            const summaryLabel = control("loggedInAccountSummary")
            const openWebBtn = control("settingsLoggedInOpenWebButton")
            const openAuthBtn = control("settingsOpenAuthDialogButton")
            const logoutBtn = control("logoutServerAccountButton")
            const forceRelayToggle = control("toggleForceRelay")

            verify(displayTab.selected)
            verify(!networkTab.selected)
            verify(displayPanel.visible)
            verify(!networkPanel.visible)

            // 切换到“网络”页签：先配置中转服务器地址 -> 账号卡片展示“登录”
            mouseClick(networkTab)
            verify(networkTab.selected)
            verify(!displayTab.selected)
            verify(networkPanel.visible)
            verify(!displayPanel.visible)
            waitForRendering(summaryCard)

            const serverInput = control("relayServerAddressInput")
            const saveServerBtn = control("saveRelayServerButton")
            const clearServerBtn = control("clearRelayServerButton")
            verify(serverInput !== null && saveServerBtn !== null && clearServerBtn !== null)

            // 初始 HomeBackend 默认已配 pf.example.com：先清空验证“未填写中转服务器”状态
            mouseClick(clearServerBtn)
            waitForRendering(summaryCard)
            compare(backend.serverAddress, "")
            compare(statusText.text, "未填写中转服务器")
            compare(summaryLabel.text, "请先填写中转服务器")
            verify(!openAuthBtn.visible)
            verify(!openWebBtn.visible)
            verify(!logoutBtn.visible)

            // 填写中转服务器并保存 -> 状态变为“已配置 · 未登录”，登录按钮出现
            serverInput.text = "pf.example.com"
            waitForRendering(serverInput)
            verify(saveServerBtn.enabled)
            mouseClick(saveServerBtn)
            waitForRendering(summaryCard)
            compare(backend.serverAddress, "pf.example.com")
            compare(statusText.text, "已配置 · 未登录")
            compare(summaryLabel.text, "尚未登录服务器账号")
            verify(openAuthBtn.visible)
            verify(!logoutBtn.visible)
            verify(openWebBtn.visible)

            // 点击登录按钮唤起统一登录弹窗信号
            let authModeRequested = ""
            settings.requestServerAuth.connect(function(m) { authModeRequested = m })
            mouseClick(openAuthBtn)
            compare(authModeRequested, "login")

            // 模拟登录成功后摘要卡片即时更新
            backend.loginServerAccount("pf.example.com", "alice@example.com", "AlicePass#2027")
            waitForRendering(summaryCard)
            compare(statusText.text, "已登录 · alice@example.com")
            compare(summaryLabel.text, "alice@example.com")
            verify(!openAuthBtn.visible)
            verify(logoutBtn.visible)

            mouseClick(openWebBtn)
            compare(backend.openedUrl, "https://pf.example.com/")

            // 切换强制使用服务器中继开关
            compare(backend.forceRelay, false)
            mouseClick(forceRelayToggle)
            compare(backend.forceRelay, true)

            // 点击退出登录 -> 保留中转服务器地址，状态切回“已配置 · 未登录”
            mouseClick(logoutBtn)
            compare(backend.logoutCalls, 1)
            verify(!backend.serverLoggedIn)
            compare(backend.serverAddress, "pf.example.com")
            compare(statusText.text, "已配置 · 未登录")

            // 管理员登录时隐藏自助“注销账号”按钮；普通用户登录时显示并可校验密码注销
            const deleteBtn = control("deleteServerAccountButton")
            const deletePopup = findChild(settings, "deleteServerAccountDialog")
            const deletePwInput = findChild(settings, "deleteAccountPasswordInput")
            const deleteErrText = findChild(settings, "deleteAccountErrorText")
            const confirmDeleteBtn = findChild(settings, "confirmDeleteServerAccountButton")
            verify(deleteBtn && deletePopup && deletePwInput && deleteErrText && confirmDeleteBtn)

            backend.loginServerAccount("pf.example.com", "admin", "AdminPass#2027")
            waitForRendering(summaryCard)
            verify(!deleteBtn.visible)

            backend.loginServerAccount("pf.example.com", "alice@example.com", "AlicePass#2027")
            waitForRendering(summaryCard)
            verify(deleteBtn.visible)

            mouseClick(deleteBtn)
            waitForRendering(summaryCard)
            verify(deletePopup.opened)
            verify(!confirmDeleteBtn.enabled)

            deletePwInput.text = "wrong"
            waitForRendering(deletePwInput)
            verify(confirmDeleteBtn.enabled)
            mouseClick(confirmDeleteBtn)
            compare(backend.deleteAccountCalls, 1)
            verify(backend.serverLoggedIn)
            verify(deleteErrText.visible)
            compare(deleteErrText.text, "当前密码错误")

            deletePwInput.text = "AlicePass#2027"
            waitForRendering(deletePwInput)
            mouseClick(confirmDeleteBtn)
            compare(backend.deleteAccountCalls, 2)
            verify(!backend.serverLoggedIn)
            verify(!deletePopup.opened)
            compare(backend.serverAddress, "pf.example.com")
            compare(statusText.text, "已配置 · 未登录")
        }

        function test_aboutTabInfoUpdateAndQtLicense() {
            const aboutTab = control("settingsTab-about")
            const aboutPanel = control("settingsPanel-about")
            const versionBadge = control("aboutVersionBadge")
            const qtVersion = control("aboutQtVersion")
            const updateStatus = control("aboutUpdateStatus")
            const updateBtn = control("checkUpdateButton")
            const licenseBox = control("qtLicenseBox")
            const licenseDetails = control("qtLicenseDetailsText")
            const toggleLicense = control("toggleQtLicenseDetails")
            const lgplLink = control("openLgplLink")
            const qtLink = control("openQtLicenseLink")

            verify(!aboutTab.selected)
            verify(!aboutPanel.visible)

            mouseClick(aboutTab)
            verify(aboutTab.selected)
            verify(aboutPanel.visible)
            waitForRendering(aboutPanel)
            compare(versionBadge.text, "v0.1.0")
            verify(qtVersion.text.indexOf("6.12.1") >= 0)
            verify(licenseBox.visible)

            // 点击检查更新（已是最新）
            const applyBtn = control("applyUpdateButton")
            const cancelBtn = control("cancelUpdateButton")
            const progressBar = control("updateProgressBar")
            verify(!applyBtn.visible)
            verify(!cancelBtn.visible)
            verify(!progressBar.visible)
            compare(updateStatus.text, "当前版本 v0.1.0")
            mouseClick(updateBtn)
            verify(updateStatus.text.indexOf("最新") >= 0)

            // 模拟手动检查发现新版本 -> 显示“立即更新”按钮 -> 点击下载 -> 取消并清理
            backend.updateAvailable = true
            backend.updateAvailableVersion = "0.2.0"
            backend.updateCheckStatus = "发现新版本 v0.2.0（便携版，24.0 MB）"
            waitForRendering(aboutPanel)
            verify(applyBtn.visible)
            compare(applyBtn.text, "立即更新 v0.2.0")
            compare(updateBtn.text, "重新检查")

            mouseClick(applyBtn)
            compare(backend.startUpdateCalls, 1)
            verify(backend.updateDownloading)
            waitForRendering(aboutPanel)
            verify(!applyBtn.visible)
            verify(!updateBtn.visible)
            verify(cancelBtn.visible)
            verify(progressBar.visible)

            mouseClick(cancelBtn)
            compare(backend.cancelUpdateCalls, 1)
            verify(!backend.updateDownloading)
            waitForRendering(aboutPanel)
            verify(!cancelBtn.visible)
            verify(!progressBar.visible)
            verify(updateStatus.text.indexOf("临时文件已清理") >= 0)

            backend.updateAvailable = false
            backend.updateAvailableVersion = ""
            waitForRendering(aboutPanel)

            // 展开与收起 Qt LGPL 许可详情
            const scroll = control("settingsContentScroll")
            verify(!licenseDetails.visible)
            mouseClick(toggleLicense)
            verify(licenseDetails.visible)
            verify(licenseDetails.text.indexOf("LGPL-3.0") >= 0)
            waitForRendering(aboutPanel)
            scroll.contentY = Math.max(0, scroll.contentHeight - scroll.height)
            waitForRendering(aboutPanel)
            mouseClick(toggleLicense)
            verify(!licenseDetails.visible)
            scroll.contentY = 0
            waitForRendering(aboutPanel)

            // 点击官方许可链接
            mouseClick(lgplLink)
            compare(backend.openedUrl, "https://www.gnu.org/licenses/lgpl-3.0.html")
            mouseClick(qtLink)
            compare(backend.openedUrl, "https://www.qt.io/licensing/")
        }

        function test_systemServiceTabLifecycle() {
            const svcBackend = createTemporaryObject(backendComponent, stage, {
                serviceSupported: true,
                serviceManaged: false,
                serviceInstallState: "not_installed"
            })
            const svcSettings = createTemporaryObject(settingsComponent, stage, { backend: svcBackend })
            verify(svcSettings !== null)
            waitForRendering(svcSettings)

            const svcTab = findChild(svcSettings, "settingsTab-service")
            const svcPanel = findChild(svcSettings, "settingsPanel-service")
            const statusText = findChild(svcSettings, "serviceStatusText")
            const primaryBtn = findChild(svcSettings, "primaryServiceActionButton")
            const uninstallBtn = findChild(svcSettings, "uninstallServiceButton")
            const feedback = findChild(svcSettings, "serviceActionFeedback")
            verify(svcTab && svcPanel && statusText && primaryBtn && uninstallBtn && feedback)

            mouseClick(svcTab)
            waitForRendering(svcPanel)
            verify(svcPanel.visible)
            compare(statusText.text, "当前为普通用户模式")
            compare(primaryBtn.text, "安装并启用服务")
            verify(!uninstallBtn.visible)

            // 一键安装并启动服务
            mouseClick(primaryBtn)
            compare(svcBackend.installServiceCalls, 1)
            compare(statusText.text, "系统服务运行中")
            compare(primaryBtn.text, "停止服务")
            verify(uninstallBtn.visible)
            verify(feedback.text.indexOf("完成") >= 0)

            // 停止服务 -> 切换为可再次启动或卸载
            mouseClick(primaryBtn)
            compare(svcBackend.stopServiceCalls, 1)
            compare(statusText.text, "系统服务已停止")
            compare(primaryBtn.text, "启动服务")
            verify(uninstallBtn.visible)

            // 再次启动服务
            mouseClick(primaryBtn)
            compare(svcBackend.startServiceCalls, 1)
            compare(statusText.text, "系统服务运行中")

            // 卸载服务
            mouseClick(uninstallBtn)
            compare(svcBackend.uninstallServiceCalls, 1)
            compare(statusText.text, "当前为普通用户模式")
            compare(primaryBtn.text, "安装并启用服务")
            verify(!uninstallBtn.visible)
        }

        function test_controlAndShortcutsTab() {
            const ctrlTab = control("settingsTab-control")
            const ctrlPanel = control("settingsPanel-control")
            const grabToggle = control("toggleGrabSystemKeys")
            const hostToggle = control("toggleHostEnabled")
            const inputToggle = control("toggleAllowRemoteInput")
            const audioToggle = control("toggleShareAudio")
            const clipToggle = control("toggleShareClipboard")
            const preemptToggle = control("toggleLocalInputPreempt")
            const scCard = control("shortcutsSummaryCard")

            verify(!ctrlTab.selected)
            verify(!ctrlPanel.visible)

            mouseClick(ctrlTab)
            waitForRendering(ctrlPanel)
            verify(ctrlTab.selected)
            verify(ctrlPanel.visible)
            verify(scCard.visible)

            // 验证默认状态：系统键拦截默认开，5 秒本地物理抢占默认关
            compare(backend.grabSystemKeysByDefault, true)
            compare(backend.localInputPreempt, false)
            compare(backend.hostEnabled, true)
            compare(backend.allowRemoteInput, true)
            compare(backend.shareAudio, true)
            compare(backend.shareClipboard, true)

            mouseClick(grabToggle)
            compare(backend.grabSystemKeysByDefault, false)
            mouseClick(preemptToggle)
            compare(backend.localInputPreempt, true)
            mouseClick(audioToggle)
            compare(backend.shareAudio, false)
            mouseClick(clipToggle)
            compare(backend.shareClipboard, false)
            mouseClick(inputToggle)
            compare(backend.allowRemoteInput, false)
            verify(!preemptToggle.enabled)
            mouseClick(hostToggle)
            compare(backend.hostEnabled, false)
            verify(!inputToggle.enabled)
        }
    }
}
