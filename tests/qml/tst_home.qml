import QtQuick
import QtQuick.Controls
import QtTest
import "../../desktop/app" as Client

Item {
    id: stage
    width: 1112; height: 684
    SystemPalette { id: systemColors; colorGroup: SystemPalette.Active }
    TextEdit { id: pasteSource; visible: false }
    Component { id: backendComponent; HomeBackend {} }
    Component {
        id: homeComponent
        Client.HomePage {
            anchors.fill: parent
            darkMode: true
            accent: systemColors.accent
        }
    }
    Component {
        id: authDialogComponent
        Client.ServerAuthDialog {
            anchors.fill: parent
            darkMode: true
            accent: "#3B8CFF"
        }
    }

    TestCase {
        name: "HomePage"
        when: windowShown
        property var home
        property var backend

        function init() {
            backend = createTemporaryObject(backendComponent, stage)
            home = createTemporaryObject(homeComponent, stage, { backend: backend })
            verify(home !== null)
            waitForRendering(home)
        }

        function control(name) {
            const result = findChild(home, name)
            verify(result !== null, name)
            return result
        }

        function test_splitSidebarRoutingAndLocalHostActions() {
            // 无历史设备时默认选中“新建连接”视图
            compare(home.selectedKey, "new")
            verify(control("newConnectionFormView").visible)
            verify(!control("localHostDetailView").visible)
            verify(!control("deviceDetailView").visible)

            // 左侧底栏本机卡片可直接复制控制码、切换配对码显隐与轮换配对码
            compare(control("sidebarLocalCodeText").text, "482 913 075")
            mouseClick(control("sidebarCopyCodeButton"))
            compare(backend.copied, "482913075")

            verify(!home.pairingRevealed)
            compare(control("sidebarLocalPairText").text, "●●●● ●●●●")
            mouseClick(control("togglePairingVisibilityButton"))
            verify(home.pairingRevealed)
            compare(control("sidebarLocalPairText").text, "7W92 AP68")

            // 点击左侧底栏本机卡片切换到右侧“本机”详情页
            home.selectView("me")
            waitForRendering(home)
            verify(control("localHostDetailView").visible)
            compare(control("hostDetailDeviceName").text, "X86")
            compare(control("localControlCodeText").text, "482 913 075")
            verify(control("hostDirectIpLabel").text.indexOf("192.168.1.10") >= 0)

            mouseClick(control("copyControlCodeButton"))
            compare(backend.copied, "482913075")
            mouseClick(control("copyPairingCodeButton"))
            compare(backend.copied, "7W92AP68")

            mouseClick(control("hostRotatePairingButton"))
            compare(backend.localAccessCode, "3K94W8HF")
            compare(control("localPairingCodeText").text, "3K94 W8HF")

            // 行内编辑配对码：不足 8 位自动回退，满 8 位提交更新，Esc 取消保留原值
            mouseClick(control("editPairingButton"))
            verify(home.editingPairing)
            const editor = control("pairingInlineInput")
            tryVerify(() => editor.activeFocus)
            editor.text = "ab12"
            keyClick(Qt.Key_Return)
            verify(!home.editingPairing)
            compare(backend.localAccessCode, "3K94W8HF")
            verify(control("localIdentityNote").text.indexOf("不足八位") >= 0)

            mouseClick(control("editPairingButton"))
            verify(home.editingPairing)
            editor.text = "aB0019zX"
            mouseClick(control("savePairingInlineButton"))
            verify(!home.editingPairing)
            compare(backend.localAccessCode, "AB0019ZX")

            mouseClick(control("editPairingButton"))
            editor.text = "11111111"
            keyClick(Qt.Key_Escape)
            verify(!home.editingPairing)
            compare(backend.localAccessCode, "AB0019ZX")

            // 被控权限开关即时写回 backend
            const hostSw = control("hostEnabledSwitch")
            const inputSw = control("allowRemoteInputSwitch")
            verify(hostSw.checked && inputSw.checked)
            mouseClick(inputSw)
            compare(backend.allowRemoteInput, false)
            mouseClick(hostSw)
            compare(backend.hostEnabled, false)
            compare(control("sidebarHostStatusText").text, "已暂停被控")
        }

        function test_newConnectionFormattingDirectIpAndValidation() {
            home.selectView("new")
            waitForRendering(home)

            const target = control("remoteTargetInput")
            const pair = control("remotePairingInput")
            const eye = control("toggleRemotePairingEyeButton")
            const button = control("connectButton")
            const banner = control("connectFormBanner")
            const modeIp = control("modeDirectIpTab")
            const modeCode = control("modeControlCodeTab")

            verify(!button.enabled)
            target.forceInputFocus()
            for (const ch of "482913075")
                keyClick(ch)
            compare(target.text, "482 913 075")
            verify(button.enabled)

            // 粘贴含连字符的控制码与配对码
            pasteSource.text = "612-970-771"
            pasteSource.selectAll()
            pasteSource.copy()
            target.inputItem.selectAll()
            target.inputItem.paste()
            target.textEdited()
            compare(target.text, "612 970 771")

            verify(!pair.passwordRevealed)
            compare(pair.inputItem.echoMode, TextInput.Password)
            mouseClick(eye)
            verify(pair.passwordRevealed)
            compare(pair.inputItem.echoMode, TextInput.Normal)

            // 未登录且配对码不足 8 位时点击连接给出错误横幅
            pair.text = "abc12"
            mouseClick(button)
            verify(banner.visible)
            compare(backend.attemptedId, "")

            pair.text = "aB02xY34"
            mouseClick(button)
            compare(backend.attemptedId, "612970771")
            compare(backend.attemptedCode, "AB02XY34")

            // 切换到 IP 直连模式
            mouseClick(modeIp)
            compare(home.connectMode, "ip")
            target.text = "192.168.1.10:36880"
            pair.text = "ZX98CV76"
            verify(button.enabled)
            mouseClick(button)
            compare(backend.attemptedId, "192.168.1.10:36880")
            compare(backend.attemptedCode, "ZX98CV76")

            mouseClick(modeCode)
            compare(home.connectMode, "code")
        }

        function test_deviceSidebarSearchDetailContextAndDialogs() {
            backend.recentDevices = [
                { deviceId: "100000001", hostName: "Studio-PC", platform: "windows", sameAccount: true, online: true, lastConnected: "2027-01-01T10:00:00Z" },
                { deviceId: "392789012", hostName: "Mac-Studio", platform: "macos", sameAccount: false, online: false, lastConnected: "2027-01-01T09:00:00Z" }
            ]
            home.syncDefaultSelection()
            waitForRendering(home)

            // 有设备时默认选中第一台同账号设备并在右侧展示详情大卡
            compare(home.selectedKey, "dev:100000001")
            verify(control("deviceDetailView").visible)
            compare(control("selectedDeviceTitle").text, "Studio-PC")
            compare(control("selectedDeviceCode").text, "100 000 001")

            mouseClick(control("connectSelectedDeviceButton"))
            compare(backend.recalled, "100000001")

            // 点击历史列表设备切换右侧详情卡片
            const histRow = control("recentDeviceRow_0")
            mouseClick(histRow)
            waitForRendering(home)
            compare(home.selectedKey, "dev:392789012")
            compare(control("selectedDeviceTitle").text, "Mac-Studio")
            compare(home.platformGlyph("macos"), "apple")
            compare(home.platformGlyph("android"), "android")
            compare(home.platformGlyph("ios"), "ios")
            compare(home.platformGlyph("windows"), "win")

            // 打开自动解锁弹窗并保存本机锁屏凭据
            mouseClick(control("openUnlockSettingsButton"))
            const unlockDlg = control("unlockConfigDialog")
            tryVerify(() => unlockDlg.open)
            const secretInput = control("unlockSecretInput")
            secretInput.text = "246810"
            mouseClick(control("saveUnlockButton"))
            tryVerify(() => !unlockDlg.open)
            verify(home.selectedDevice.hasUnlockSecret)

            // 右键菜单 -> 删除设备二次确认弹窗（取消保留，确认移除）
            mouseClick(control("selectedDeviceMoreButton"))
            const ctxMenu = control("deviceContextMenu")
            tryVerify(() => ctxMenu.visible)
            mouseClick(control("ctxDeleteItem"))
            const delDlg = control("deleteDeviceDialog")
            tryVerify(() => delDlg.open)

            mouseClick(control("cancelDeleteDeviceButton"))
            tryVerify(() => !delDlg.open)
            compare(backend.recentDevices.length, 2)

            home.openDeleteDialogFor(home.selectedDevice)
            tryVerify(() => delDlg.open)
            mouseClick(control("confirmDeleteDeviceButton"))
            tryVerify(() => !delDlg.open)
            compare(backend.removedId, "392789012")
            compare(backend.recentDevices.length, 1)

            // 侧栏搜索过滤
            const searchField = control("deviceSearchField")
            searchField.text = "不存在的主机"
            if (backend.deviceSearchQuery !== undefined)
                backend.deviceSearchQuery = "不存在的主机"
            waitForRendering(home)
            searchField.text = ""
        }

        function test_homeAccountPromptAndServerAuthModal() {
            home.selectView("new")
            backend.serverLoggedIn = false
            waitForRendering(home)

            const hintBtn = control("formAuthQuickLink")
            verify(hintBtn.visible)

            let requestedMode = ""
            let networkSettingsRequested = 0
            home.requestServerAuth.connect(function(m) { requestedMode = m })
            home.requestNetworkSettings.connect(function() { networkSettingsRequested += 1 })

            // 未填写中转服务器时，快捷入口跳转网络设置
            backend.serverAddress = ""
            waitForRendering(hintBtn)
            mouseClick(hintBtn)
            compare(networkSettingsRequested, 1)

            // 已配置中转服务器但未登录时，快捷入口唤起单步登录弹窗
            backend.saveServerConfig("pf.example.com", "")
            waitForRendering(hintBtn)
            mouseClick(hintBtn)
            compare(requestedMode, "login")

            backend.probedServerRegMode = "open"
            backend.probedEmailVerify = false
            const dlg = createTemporaryObject(authDialogComponent, home, { backend: backend })
            verify(dlg !== null)
            dlg.openWithMode("login")
            tryVerify(() => dlg.visible)
            waitForRendering(dlg)

            const lockedLabel = findChild(dlg, "authDialogLockedServerLabel")
            const userField = findChild(dlg, "authDialogUsernameInput")
            const codeField = findChild(dlg, "authDialogEmailCodeInput")
            const sendCodeBtn = findChild(dlg, "authDialogSendCodeButton")
            const passField = findChild(dlg, "authDialogPasswordInput")
            const invField = findChild(dlg, "authDialogInviteInput")
            const switchModeBtn = findChild(dlg, "authDialogSwitchModeButton")
            const openWebBtn = findChild(dlg, "authDialogOpenWebButton")
            const submitBtn = findChild(dlg, "authDialogSubmitButton")

            verify(lockedLabel && userField && codeField && sendCodeBtn && passField && invField && switchModeBtn && openWebBtn && submitBtn)
            compare(lockedLabel.text, "pf.example.com")

            mouseClick(openWebBtn)
            compare(backend.openedUrl, "https://pf.example.com/")

            backend.probedEmailVerify = true
            mouseClick(switchModeBtn)
            compare(dlg.authMode, "register")
            waitForRendering(dlg)

            userField.text = "alice@example.com"
            mouseClick(sendCodeBtn)
            compare(backend.sendEmailCodeCalls, 1)
            compare(backend.lastEmailCodeTarget, "alice@example.com")

            backend.probedServerRegMode = "invite_only"
            waitForRendering(dlg)
            codeField.text = "654321"
            passField.text = "StrongPass123"
            invField.text = "PFI-1111-2222"
            waitForRendering(dlg)
            mouseClick(submitBtn)
            compare(backend.registerCalls, 1)
            compare(backend.lastInvitedCode, "PFI-1111-2222")
            compare(backend.lastSubmittedEmailCode, "654321")
            verify(backend.serverLoggedIn)
            tryVerify(() => !dlg.visible)
            verify(!hintBtn.visible)

            // 异步登录完成时自动关闭弹窗
            backend.logoutServerAccount()
            verify(!backend.serverLoggedIn)
            dlg.openWithMode("login")
            tryVerify(() => dlg.visible)
            backend.serverAuthBusy = true
            backend.serverUsername = "alice@example.com"
            backend.serverLoggedIn = true
            backend.serverAuthBusy = false
            tryVerify(() => !dlg.visible)
        }
    }
}
