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
            const addrInput = control("relayServerAddressInput")
            const keyInput = control("relayServerKeyInput")
            const eyeBtn = control("toggleServerKeyVisibility")
            const saveBtn = control("saveServerConfigButton")
            const clearBtn = control("clearServerConfigButton")
            const feedback = control("networkFeedback")
            const statusText = control("networkRelayStatusText")

            verify(displayTab.selected)
            verify(!networkTab.selected)
            verify(displayPanel.visible)
            verify(!networkPanel.visible)

            // 切换到“网络”页签
            mouseClick(networkTab)
            verify(networkTab.selected)
            verify(!displayTab.selected)
            verify(networkPanel.visible)
            verify(!displayPanel.visible)

            // 初始同步自 backend，KEY 默认密码隐藏
            compare(addrInput.text, "relay.example:36881")
            compare(keyInput.text, "pfk_testkey1234567890")
            compare(keyInput.echoMode, TextInput.Password)
            compare(statusText.text, "中转服务已连接")

            // 切换显示/隐藏服务器 KEY
            mouseClick(eyeBtn)
            compare(keyInput.echoMode, TextInput.Normal)
            mouseClick(eyeBtn)
            compare(keyInput.echoMode, TextInput.Password)

            // 只填地址不填 KEY -> 提示需要 KEY，不覆盖原配置
            addrInput.text = "10.0.0.5:36881"
            keyInput.text = ""
            verify(saveBtn.enabled)
            mouseClick(saveBtn)
            compare(backend.serverAddress, "relay.example:36881")
            verify(feedback.text.indexOf("KEY") >= 0)

            // 填写完整地址与 KEY -> 保存成功
            keyInput.text = "pfk_newsecret999999"
            mouseClick(saveBtn)
            compare(backend.serverAddress, "10.0.0.5:36881")
            compare(backend.serverKey, "pfk_newsecret999999")
            compare(feedback.color, settings.success)

            // 点击清空 -> 清空地址与 KEY，状态切回未配置
            mouseClick(clearBtn)
            compare(backend.serverAddress, "")
            compare(backend.serverKey, "")
            compare(addrInput.text, "")
            compare(keyInput.text, "")
            compare(statusText.text, "未配置中转服务")
        }

        function test_builtinServerHiddenInSettings() {
            const builtinBackend = createTemporaryObject(backendComponent, stage, {
                serverAddress: "",
                serverKey: "",
                hasBuiltinServer: true,
                signalingOnline: true
            })
            const builtinSettings = createTemporaryObject(settingsComponent, stage, { backend: builtinBackend })
            verify(builtinSettings !== null)
            waitForRendering(builtinSettings)

            const networkTab = findChild(builtinSettings, "settingsTab-network")
            const addrInput = findChild(builtinSettings, "relayServerAddressInput")
            const keyInput = findChild(builtinSettings, "relayServerKeyInput")
            const saveBtn = findChild(builtinSettings, "saveServerConfigButton")
            const clearBtn = findChild(builtinSettings, "clearServerConfigButton")
            const feedback = findChild(builtinSettings, "networkFeedback")
            const statusText = findChild(builtinSettings, "networkRelayStatusText")
            verify(networkTab && addrInput && keyInput && saveBtn && clearBtn && feedback && statusText)

            mouseClick(networkTab)
            waitForRendering(addrInput)

            // 编译期内置服务器：输入框保持为空，不显示内置配置，但状态正常反映已连接
            compare(addrInput.text, "")
            compare(keyInput.text, "")
            compare(statusText.text, "中转服务已连接")
            verify(!saveBtn.enabled)
            verify(!clearBtn.enabled)

            // 未连接时显示等待连接（而非未配置）
            builtinBackend.signalingOnline = false
            compare(statusText.text, "等待中转服务连接")
            builtinBackend.signalingOnline = true
            compare(statusText.text, "中转服务已连接")

            // 仅输入草稿后点清空：只清空草稿，不触发保存/重启
            addrInput.text = "draft.example.com:36881"
            verify(clearBtn.enabled)
            mouseClick(clearBtn)
            compare(addrInput.text, "")
            compare(builtinBackend.saveServerCalls, 0)

            // 保存自定义服务器覆盖内置配置
            addrInput.text = "custom.example.com:36881"
            keyInput.text = "pfk_0123456789abcdef0123456789abcdef"
            mouseClick(saveBtn)
            compare(builtinBackend.saveServerCalls, 1)
            compare(builtinBackend.serverAddress, "custom.example.com:36881")
            compare(builtinBackend.serverKey, "pfk_0123456789abcdef0123456789abcdef")

            // 清空自定义配置后输入框回到空，并回退至内置默认中转服务
            mouseClick(clearBtn)
            compare(builtinBackend.saveServerCalls, 2)
            compare(builtinBackend.serverAddress, "")
            compare(builtinBackend.serverKey, "")
            compare(addrInput.text, "")
            compare(keyInput.text, "")
            compare(statusText.text, "中转服务已连接")
            verify(feedback.text.indexOf("默认中转服务") >= 0)

            // 无编译期内置服务器且无自定义配置时显示未配置
            builtinBackend.hasBuiltinServer = false
            builtinBackend.signalingOnline = false
            compare(statusText.text, "未配置中转服务")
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

        function test_networkInputsHaveStyledChineseContextMenu() {
            const networkTab = control("settingsTab-network")
            const addrInput = control("relayServerAddressInput")
            const keyInput = control("relayServerKeyInput")

            mouseClick(networkTab)
            waitForRendering(addrInput)

            const addrMenu = addrInput.ContextMenu.menu
            const keyMenu = keyInput.ContextMenu.menu
            verify(addrMenu !== null && keyMenu !== null)
            compare(addrMenu.objectName, "textContextMenu")
            compare(addrMenu.background.radius, 10)
            compare(addrMenu.background.color.toString(), "#1b1b20")
            compare(addrMenu.background.border.color.toString(), "#32323b")

            // 切浅色主题同步配色
            backend.themeMode = "light"
            compare(addrMenu.background.color.toString(), "#ffffff")
            compare(addrMenu.background.border.color.toString(), "#d5dae3")
            backend.themeMode = "dark"

            // 右键地址输入框校验中文菜单与全选删除
            addrInput.forceActiveFocus()
            addrInput.cursorPosition = addrInput.length
            mouseClick(addrInput, addrInput.width / 2, addrInput.height / 2, Qt.RightButton)
            tryVerify(() => addrMenu.visible)
            const selectAllItem = findChild(addrMenu.contentItem, "contextSelectAll")
            const deleteItem = findChild(addrMenu.contentItem, "contextDelete")
            verify(selectAllItem && deleteItem)
            compare(selectAllItem.text, "全选")
            compare(deleteItem.text, "删除")
            mouseClick(selectAllItem)
            tryVerify(() => !addrMenu.visible)
            compare(addrInput.selectedText, "relay.example:36881")

            mouseClick(addrInput, addrInput.width / 2, addrInput.height / 2, Qt.RightButton)
            tryVerify(() => addrMenu.visible)
            mouseClick(deleteItem)
            tryVerify(() => !addrMenu.visible)
            compare(addrInput.text, "")

            // 服务器 KEY 密码模式下禁用剪切/复制，保留删除
            keyInput.forceActiveFocus()
            keyInput.selectAll()
            compare(keyInput.echoMode, TextInput.Password)
            mouseClick(keyInput, keyInput.width / 2, keyInput.height / 2, Qt.RightButton)
            tryVerify(() => keyMenu.visible)
            const keyCut = findChild(keyMenu.contentItem, "contextCut")
            const keyCopy = findChild(keyMenu.contentItem, "contextCopy")
            const keyDelete = findChild(keyMenu.contentItem, "contextDelete")
            verify(!keyCut.enabled)
            verify(!keyCopy.enabled)
            verify(keyDelete.enabled)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !keyMenu.visible)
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
