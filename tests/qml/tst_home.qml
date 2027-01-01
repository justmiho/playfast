import QtQuick
import QtQuick.Controls
import QtQuick.Shapes
import QtTest
import "../../app" as Client

Item {
    id: stage
    width: 1060; height: 640
    SystemPalette { id: systemColors; colorGroup: SystemPalette.Active }
    TextEdit { id: pasteSource; visible: false }
    Component { id: backendComponent; HomeBackend {} }
    Component { id: homeComponent; Client.HomePage { anchors.fill: parent; darkMode: true; accent: systemColors.accent } }
    Component { id: authDialogComponent; Client.ServerAuthDialog { darkMode: true; accent: "#0A84FF" } }
    TestCase {
        name: "HomePage"
        when: windowShown
        property var home
        property var backend
        function init() {
            backend = createTemporaryObject(backendComponent, stage)
            home = createTemporaryObject(homeComponent, stage, {backend: backend})
            verify(home !== null)
            waitForRendering(home)
        }
        function control(name) {
            const result = findChild(home, name)
            verify(result !== null, name)
            return result
        }
        function test_copyAndRotate() {
            mouseClick(control("copyControlCode"))
            compare(backend.copied, "482913075")
            mouseClick(control("copyPairingCode"))
            compare(backend.copied, "7W92AP68")
            verify(control("localFeedback").text.indexOf("已复制") >= 0)
            compare(control("localFeedback").color, home.success)
            mouseClick(control("refreshPairingCode"))
            compare(backend.localDeviceId, "482913075")
            compare(backend.localAccessCode, "3K94W8HF")
        }
        function test_editAndRevert() {
            const pencil = control("editPairingCode")
            const editor = control("localPairEditor")
            mouseClick(pencil)
            verify(editor.activeFocus)
            keyClick("a")
            compare(editor.text, "A")
            keyClick(Qt.Key_Return)
            compare(backend.localAccessCode, "7W92AP68")
            verify(!editor.visible)
            mouseClick(pencil)
            editor.text = "ab12345"
            compare(editor.text, "AB12345")
            mouseClick(control("remotePairingCode"))
            verify(!editor.visible)
            compare(backend.localAccessCode, "7W92AP68")
            mouseClick(pencil)
            editor.text = "aB0019zX"
            compare(editor.text, "AB0019ZX")
            keyClick(Qt.Key_Return)
            compare(backend.localAccessCode, "AB0019ZX")
            mouseClick(pencil)
            editor.text = "11111111"
            keyClick(Qt.Key_Escape)
            compare(backend.localAccessCode, "AB0019ZX")
        }
        function test_connectGate() {
            const target = control("remoteControlCode")
            const code = control("remotePairingCode")
            const button = control("connectButton")
            verify(!button.enabled)
            mouseClick(target)
            for (const digit of "482 913 075") keyClick(digit)
            compare(target.text, "482 913 075")
            compare(target.rawCode, "482913075")
            verify(!button.enabled)
            code.text = "abc1234"
            compare(code.text, "ABC1234")
            verify(!button.enabled)
            code.text = "abc12345"
            compare(code.text, "ABC12345")
            verify(button.enabled)
            target.text = "123456"
            verify(!button.enabled)
            target.text = "12345678"
            verify(!button.enabled)
            target.text = "000000000"
            verify(!button.enabled)
            target.text = "482913075"
            compare(target.text, "482 913 075")
            verify(button.enabled)
            mouseClick(button)
            compare(backend.attemptedId, "482913075")
            compare(backend.attemptedCode, "ABC12345")
            verify(!button.enabled)
            backend.sessionError("482913075", "认证失败")
            verify(button.enabled)
            compare(backend.recentDevices.length, 0)
        }
        function test_singleLineInputsAndFormatting() {
            const target = control("remoteControlCode")
            const targetIcon = control("remoteControlCodeIcon")
            const pair = control("remotePairingCode")
            const eye = control("toggleRemotePairingVisibility")
            const button = control("connectButton")
            compare(target.x, pair.x)
            compare(target.width, pair.width)
            compare(pair.height, target.height)
            verify(targetIcon.visible)

            pasteSource.text = "482-913-075"
            pasteSource.selectAll()
            pasteSource.copy()
            target.forceActiveFocus()
            target.paste()
            compare(target.text, "482 913 075")
            compare(target.rawCode, "482913075")

            pair.forceActiveFocus()
            keyClick("x")
            compare(pair.text, "X")
            verify(!button.enabled)
            keyClick(Qt.Key_Backspace)
            pasteSource.text = "aB02 xY34"
            pasteSource.selectAll()
            pasteSource.copy()
            pair.paste()
            compare(pair.text, "AB02XY34")
            verify(button.enabled)

            // 默认密码隐藏显示；点击显示按钮后展示明文大写字符，再点恢复隐藏
            verify(!home.remotePairingVisible)
            compare(eye.glyph, "eye-off")
            compare(pair.echoMode, TextInput.Password)
            mouseClick(eye)
            verify(home.remotePairingVisible)
            compare(eye.glyph, "eye")
            compare(pair.echoMode, TextInput.Normal)
            compare(pair.displayText, "AB02XY34")
            mouseClick(eye)
            verify(!home.remotePairingVisible)
            compare(eye.glyph, "eye-off")
            compare(pair.echoMode, TextInput.Password)

            pair.select(2, 5)
            keyClick(Qt.Key_Backspace)
            compare(pair.text, "ABY34")
            verify(!button.enabled)
        }
        function test_localControlsKeepTheirColors_data() {
            return [{tag: "dark", dark: true, focusColor: "#79aaff"},
                    {tag: "light", dark: false, focusColor: "#3168bb"}]
        }
        function test_localControlsKeepTheirColors(data) {
            home.darkMode = data.dark
            home.accent = Qt.rgba(1, 0.9, 0.2, 1)
            mouseMove(stage, 1, 1)
            for (const name of ["copyControlCode", "togglePairingVisibility", "copyPairingCode", "refreshPairingCode", "editPairingCode"])
                compare(control(name).background.color.a, 0)
            const copyPair = control("copyPairingCode")
            copyPair.forceActiveFocus(Qt.TabFocusReason)
            compare(copyPair.background.color.a, 0)
            compare(copyPair.background.border.color.toString(), data.focusColor)
            const pencil = control("editPairingCode")
            mousePress(pencil)
            compare(pencil.background.color, home.localButtonHover)
            mouseRelease(pencil)
            const editor = control("localPairEditor")
            verify(editor.activeFocus)
            home.accent = Qt.rgba(0.8, 0.2, 0.5, 1)
            compare(editor.selectionColor.toString(), data.focusColor)
            compare(editor.selectedTextColor, home.contrastingInk(editor.selectionColor))
            compare(editor.background.border.color.toString(), data.focusColor)
        }
        function test_remoteInputAndButtonAccent() {
            compare(home.accent, systemColors.accent)
            const target = control("remoteControlCode")
            const pair = control("remotePairingCode")
            const button = control("connectButton")
            target.forceActiveFocus()
            compare(target.background.border.color, systemColors.accent)
            verify(findChild(target.background, "focusRing").visible)
            target.text = "482913075"
            compare(target.selectionColor, systemColors.accent)
            pair.forceActiveFocus()
            compare(pair.background.border.color, systemColors.accent)
            verify(findChild(pair.background, "focusRing").visible)
            compare(button.background.color, home.well)
            pair.text = "abc12345"
            verify(button.enabled)
            compare(button.background.color, systemColors.accent)
            compare(button.contentItem.color, home.accentInk)
            home.accent = Qt.rgba(1, 0.9, 0.2, 1)
            compare(button.background.color, home.accent)
            compare(button.contentItem.color, Qt.rgba(0, 0, 0, 1))
            compare(pair.selectionColor, home.accent)
        }
        function test_localActionIconsUseCrispUniformStrokes() {
            let expectedWidth = -1
            let expectedScale = -1
            for (const name of ["copyControlCode", "togglePairingVisibility", "copyPairingCode", "refreshPairingCode", "editPairingCode"]) {
                const shape = findChild(control(name), "iconShape")
                verify(shape !== null, name)
                compare(shape.preferredRendererType, Shape.CurveRenderer)
                verify(shape.antialiasing)
                verify(shape.data.length > 0)
                const path = shape.data[0]
                if (expectedWidth < 0) {
                    expectedWidth = path.strokeWidth
                    expectedScale = shape.scale
                } else {
                    compare(path.strokeWidth, expectedWidth)
                    compare(shape.scale, expectedScale)
                }
            }
        }
        function test_pairingCodeBoxAndVisibility() {
            const controlBox = control("localControlCodeBox")
            const pairingBox = control("localPairingCodeBox")
            compare(pairingBox.width, controlBox.width)
            compare(pairingBox.height, controlBox.height)
            compare(pairingBox.radius, controlBox.radius)
            compare(pairingBox.color, controlBox.color)

            const eye = control("togglePairingVisibility")
            const copyPair = control("copyPairingCode")
            const refresh = control("refreshPairingCode")
            const pencil = control("editPairingCode")
            verify(eye.x < copyPair.x)
            verify(copyPair.x < refresh.x)
            verify(refresh.x < pencil.x)

            const display = control("localPairingDisplay")
            verify(!home.pairingVisible)
            compare(display.text, "\u2022\u2022\u2022\u2022 \u2022\u2022\u2022\u2022")
            compare(eye.glyph, "eye-off")

            // 隐藏状态下点击复制按钮仍复制真实大写配对码
            mouseClick(copyPair)
            compare(backend.copied, "7W92AP68")

            // 切换显示与隐藏
            mouseClick(eye)
            verify(home.pairingVisible)
            compare(display.text, "7W92 AP68")
            compare(eye.glyph, "eye")
            mouseClick(eye)
            verify(!home.pairingVisible)
            compare(display.text, "\u2022\u2022\u2022\u2022 \u2022\u2022\u2022\u2022")
            compare(eye.glyph, "eye-off")
        }
        function test_directIpMode() {
            const toggle = control("directIpModeButton")
            const codeField = control("remoteControlCode")
            const ipField = control("remoteIpAddress")
            const pair = control("remotePairingCode")
            const button = control("connectButton")
            const localCaption = control("localControlCaption")
            const localDisplay = control("localControlDisplay")
            const copyLocal = control("copyControlCode")

            verify(!toggle.checked)
            verify(codeField.visible)
            verify(!ipField.visible)
            compare(localCaption.text, "控制码")
            compare(localDisplay.text, "482 913 075")
            codeField.text = "012345678"

            mouseClick(toggle)
            verify(toggle.checked)
            verify(!codeField.visible)
            verify(ipField.visible)
            verify(ipField.activeFocus)
            compare(ipField.x, pair.x)
            compare(ipField.width, pair.width)
            compare(ipField.height, codeField.height)

            // IP 直连模式下，本机控制码卡片切换为展示与复制本机 IP
            compare(localCaption.text, "本机 IP")
            compare(localDisplay.text, "192.168.1.10")
            mouseClick(copyLocal)
            compare(backend.copied, "192.168.1.10")
            backend.hostPort = 36888
            compare(localDisplay.text, "192.168.1.10:36888")
            mouseClick(copyLocal)
            compare(backend.copied, "192.168.1.10:36888")
            backend.hostPort = 36880

            pair.text = "abc12345"
            compare(pair.text, "ABC12345")
            verify(!button.enabled)
            for (const invalid of ["192.168.1", "256.1.1.1", "0.0.0.0", "192.168.1.10:0", "192.168.1.10:65536", "192.168.1.10:"]) {
                ipField.text = invalid
                verify(!button.enabled, invalid)
            }
            ipField.text = "192.168.1.10"
            verify(button.enabled)
            ipField.text = "192.168.1.10:36880"
            verify(button.enabled)
            mouseClick(button)
            compare(backend.attemptedId, "192.168.1.10:36880")
            compare(backend.attemptedCode, "ABC12345")
            verify(!button.enabled)
            verify(!toggle.enabled)
            backend.sessionAuthenticated("192.168.1.10:36880")
            verify(button.enabled)
            verify(toggle.enabled)
            compare(control("connectionFeedback").text, "已连接到 192.168.1.10:36880")

            mouseClick(toggle)
            verify(!toggle.checked)
            verify(codeField.visible)
            verify(!ipField.visible)
            compare(localCaption.text, "控制码")
            compare(localDisplay.text, "482 913 075")
            compare(codeField.text, "012 345 678")
            compare(codeField.rawCode, "012345678")
            verify(button.enabled)

            mouseClick(toggle)
            verify(toggle.checked)
            backend.recentDevices = [{deviceId: "392789012", lastConnected: new Date()}]
            const tile = control("device-392789012")
            waitForRendering(tile)
            mouseClick(tile)
            verify(!toggle.checked)
            verify(codeField.visible)
            compare(backend.recalled, "392789012")
        }
        function test_relayConnectionStatusAndTimeoutFallback() {
            const offlineBackend = createTemporaryObject(backendComponent, stage, {
                hostState: "starting",
                signalingOnline: false,
                recentDevices: [{deviceId: "392789012", lastConnected: new Date()}]
            })
            const offlineHome = createTemporaryObject(homeComponent, stage, {
                backend: offlineBackend,
                relayTimeoutMs: 60
            })
            verify(offlineHome !== null)
            waitForRendering(offlineHome)

            compare(home.relayTimeoutMs, 5000)
            const statusText = findChild(offlineHome, "localStatusText")
            const toggle = findChild(offlineHome, "directIpModeButton")
            const ipField = findChild(offlineHome, "remoteIpAddress")
            const codeField = findChild(offlineHome, "remoteControlCode")
            const tile = findChild(offlineHome, "device-392789012")
            verify(statusText !== null && toggle !== null && ipField !== null && codeField !== null && tile !== null)

            compare(statusText.text, "正在连接服务器…")
            compare(statusText.color, offlineHome.muted)
            verify(!offlineHome.directIpMode)
            verify(toggle.enabled)

            // 5 秒（测试缩至 60ms）内未连上 -> 切为黄色提示 + 强制 IP 直连且禁止切换
            tryVerify(() => offlineHome.relayUnavailable, 500)
            compare(statusText.text, "中转服务器不可用，仅限IP直连模式")
            compare(statusText.color, offlineHome.caution)
            verify(offlineHome.directIpMode)
            verify(ipField.visible)
            verify(!codeField.visible)
            verify(toggle.checked)
            verify(!toggle.enabled)
            verify(!tile.enabled)

            mouseClick(toggle)
            offlineHome.setDirectIpMode(false)
            verify(offlineHome.directIpMode)
            verify(ipField.visible)

            // 中转服务器后续恢复在线 -> 自动回到绿色可被远程控制并恢复切换能力
            offlineBackend.hostState = "ready"
            offlineBackend.signalingOnline = true
            verify(!offlineHome.relayUnavailable)
            compare(statusText.text, "可被远程控制")
            compare(statusText.color, offlineHome.success)
            verify(toggle.enabled)
            verify(tile.enabled)
            mouseClick(toggle)
            verify(!offlineHome.directIpMode)
            verify(codeField.visible)

            // 编译期内置服务器（serverAddress 为空但 hasBuiltinServer 为真）超时后同样具备中转提示
            const builtinOfflineBackend = createTemporaryObject(backendComponent, stage, {
                hostState: "ready",
                signalingOnline: false,
                serverAddress: "",
                serverKey: "",
                hasBuiltinServer: true
            })
            const builtinOfflineHome = createTemporaryObject(homeComponent, stage, {
                backend: builtinOfflineBackend,
                relayTimeoutMs: 40
            })
            verify(builtinOfflineHome !== null)
            waitForRendering(builtinOfflineHome)
            verify(builtinOfflineHome.hasConfiguredServer)
            tryVerify(() => builtinOfflineHome.relayUnavailable, 500)
            const builtinBadge = findChild(builtinOfflineHome, "localStatusBadge")
            verify(builtinBadge !== null)
            verify(builtinBadge.ToolTip.text.indexOf("中转服务器未响应") >= 0)
        }
        function test_deletePairingCodeAfterConnect() {
            const target = control("remoteControlCode")
            const pair = control("remotePairingCode")
            const button = control("connectButton")

            target.text = "482913075"
            pair.text = "aB02xY34"
            mouseClick(button)
            backend.sessionAuthenticated("482913075")

            // 连接后连续退格，应能删除全部 8 位配对码
            pair.forceActiveFocus()
            pair.cursorPosition = pair.length
            for (let i = 0; i < 8; ++i)
                keyClick(Qt.Key_Backspace)
            compare(pair.text, "")

            // 控制码连续退格（含跨空格边界）也能删空全部 9 位
            target.forceActiveFocus()
            target.cursorPosition = target.length
            for (let i = 0; i < 9; ++i)
                keyClick(Qt.Key_Backspace)
            compare(target.text, "")

            // 光标停在分组空格后按退格，应跳过空格删掉前一位数字
            target.text = "482913075"
            target.forceActiveFocus()
            target.cursorPosition = 4 // "482 |913 075"
            keyClick(Qt.Key_Backspace)
            compare(target.rawCode, "48913075")
            compare(target.text, "489 130 75")
        }
        function test_historyReconnect() {
            backend.recentDevices = [{deviceId: "392789012", hostName: "Studio-PC", lastConnected: new Date()}]
            const tile = control("device-392789012")
            waitForRendering(tile)
            const hostNameLabel = findChild(tile, "deviceHostName")
            const controlCodeLabel = findChild(tile, "deviceControlCode")
            const lastConnectedLabel = findChild(tile, "deviceLastConnected")
            verify(hostNameLabel !== null && controlCodeLabel !== null && lastConnectedLabel !== null)
            compare(hostNameLabel.text, "Studio-PC")
            compare(controlCodeLabel.text, "392 789 012")
            verify(lastConnectedLabel.text.indexOf("上次连接") === 0)
            verify(hostNameLabel.font.pixelSize > controlCodeLabel.font.pixelSize)
            verify(controlCodeLabel.font.pixelSize > lastConnectedLabel.font.pixelSize)
            verify(hostNameLabel.y < controlCodeLabel.y)
            verify(controlCodeLabel.y < lastConnectedLabel.y)

            mouseMove(stage, 1, 1)
            compare(tile.background.color, home.panel)
            mouseMove(tile)
            compare(tile.background.color, Qt.tint(home.panel, Qt.alpha(home.accent, 0.20)))

            mouseClick(tile)
            compare(backend.recalled, "392789012")
            compare(control("remoteControlCode").text, "392 789 012")
            compare(control("remoteControlCode").rawCode, "392789012")
            compare(control("remotePairingCode").text, "")
            backend.sessionError("392789012", "请重新输入配对码")
            verify(!control("connectButton").enabled)
            compare(control("connectionFeedback").text, "请重新输入配对码")
        }
        function test_cancelConnectingClearsPendingState() {
            const target = control("remoteControlCode")
            const pair = control("remotePairingCode")
            const button = control("connectButton")
            target.text = "482913075"
            pair.text = "AB02XY34"
            verify(button.enabled)
            mouseClick(button)
            compare(home.pendingDevice, "482913075")
            verify(!button.enabled)
            backend.remoteSessionClosed()
            compare(home.pendingDevice, "")
            verify(button.enabled)
        }
        function test_deviceContextMenuDeleteWithConfirmation() {
            backend.recentDevices = [
                {deviceId: "392789012", hostName: "Studio-PC", lastConnected: new Date()},
                {deviceId: "518204963", hostName: "", lastConnected: new Date()}
            ]
            const tile1 = control("device-392789012")
            const tile2 = control("device-518204963")
            const menu = control("deviceContextMenu")
            const deleteMenuItem = control("contextDeleteDevice")
            const dialog = control("deleteConfirmDialog")
            const cancelBtn = control("cancelDeleteButton")
            const confirmBtn = control("confirmDeleteButton")
            const countLabel = control("deviceCountLabel")
            const emptyCaption = control("emptyDevicesCaption")
            waitForRendering(tile1)
            compare(countLabel.text, "2")
            verify(!emptyCaption.visible)
            verify(!menu.visible)
            verify(!dialog.visible)

            // 右键卡片弹出菜单，不触发重连也不直接删除
            mouseClick(tile1, tile1.width / 2, tile1.height / 2, Qt.RightButton)
            tryVerify(() => menu.visible)
            compare(backend.recalled, "")
            compare(backend.removedId, "")
            verify(menu.x >= 8 && menu.y >= 8)
            verify(menu.x + menu.width <= home.width - 8)
            verify(menu.y + menu.height <= home.height - 8)

            // 点击右键菜单外部关闭菜单，且不误触其他设备卡片连接
            mouseClick(tile2)
            tryVerify(() => !menu.visible)
            compare(backend.recalled, "")
            compare(backend.removedId, "")

            // 再次右键并点击“删除设备”进入二次确认弹窗
            mouseClick(tile1, tile1.width / 2, tile1.height / 2, Qt.RightButton)
            tryVerify(() => menu.visible)
            mouseClick(deleteMenuItem)
            tryVerify(() => !menu.visible)
            tryVerify(() => dialog.visible)
            compare(backend.removedId, "")
            compare(control("deleteConfirmDeviceName").text, "Studio-PC")
            compare(control("deleteConfirmDeviceCode").text, "392 789 012")

            // 点击取消不删除
            mouseClick(cancelBtn)
            tryVerify(() => !dialog.visible)
            compare(backend.removedId, "")
            compare(backend.recentDevices.length, 2)

            // Esc 关闭二次确认弹窗也不删除
            mouseClick(tile1, tile1.width / 2, tile1.height / 2, Qt.RightButton)
            tryVerify(() => menu.visible)
            mouseClick(deleteMenuItem)
            tryVerify(() => dialog.visible)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !dialog.visible)
            compare(backend.removedId, "")
            compare(backend.recentDevices.length, 2)

            // 确认删除后移除该设备并更新数量
            mouseClick(tile1, tile1.width / 2, tile1.height / 2, Qt.RightButton)
            tryVerify(() => menu.visible)
            mouseClick(deleteMenuItem)
            tryVerify(() => dialog.visible)
            mouseClick(confirmBtn)
            tryVerify(() => !dialog.visible)
            compare(backend.removedId, "392789012")
            compare(backend.recentDevices.length, 1)
            compare(countLabel.text, "1")
            verify(findChild(home, "device-392789012") === null)
            const remainingTile = control("device-518204963")
            waitForRendering(remainingTile)

            // 中转不可用（卡片左键禁用）时仍可右键删除，且空主机名回退为“远程设备”
            backend.signalingOnline = false
            home.relayTimedOut = true
            verify(home.relayUnavailable)
            verify(!remainingTile.enabled)
            mouseClick(remainingTile, remainingTile.width / 2, remainingTile.height / 2, Qt.RightButton)
            tryVerify(() => menu.visible)
            mouseClick(deleteMenuItem)
            tryVerify(() => dialog.visible)
            compare(control("deleteConfirmDeviceName").text, "远程设备")
            compare(control("deleteConfirmDeviceCode").text, "518 204 963")
            mouseClick(confirmBtn)
            tryVerify(() => !dialog.visible)
            compare(backend.removedId, "518204963")
            compare(backend.recentDevices.length, 0)
            compare(countLabel.text, "0")
            verify(emptyCaption.visible)
        }
        function test_globalAttachedToolTipRoundedAndThemeColors() {
            const tip = home.ToolTip.toolTip
            verify(tip !== null)
            verify(tip.background !== null)
            compare(tip.background.radius, 8)
            compare(tip.background.color.toString(), "#232329")
            compare(tip.contentItem.color.toString(), "#f2f3f6")

            home.darkMode = false
            compare(tip.background.radius, 8)
            compare(tip.background.color.toString(), "#f4f5f7")
            compare(tip.background.border.color.toString(), "#d5dae3")
            compare(tip.contentItem.color.toString(), "#20252d")
        }
        function test_deviceCardPlatformIcons() {
            backend.recentDevices = [
                {deviceId: "100000001", hostName: "Win-Box", platform: "windows", lastConnected: new Date()},
                {deviceId: "100000002", hostName: "Mac-Pro", platform: "mac", lastConnected: new Date()},
                {deviceId: "100000003", hostName: "Pixel-9", platform: "android", lastConnected: new Date()},
                {deviceId: "100000004", hostName: "iPhone-16", platform: "ios", lastConnected: new Date()},
                {deviceId: "100000005", hostName: "Legacy", platform: "", lastConnected: new Date()}
            ]
            const expected = [
                {id: "100000001", glyph: "windows", filled: true},
                {id: "100000002", glyph: "macos", filled: true},
                {id: "100000003", glyph: "android", filled: false},
                {id: "100000004", glyph: "ios", filled: false},
                {id: "100000005", glyph: "device", filled: false}
            ]
            home.accent = Qt.rgba(0.1, 0.5, 0.95, 1)
            for (const entry of expected) {
                const tile = control("device-" + entry.id)
                waitForRendering(tile)
                const icon = findChild(tile, "devicePlatformIcon")
                verify(icon !== null, entry.id)
                compare(icon.glyph, entry.glyph)
                compare(icon.filledGlyph, entry.filled)
                compare(icon.ink, home.ink)
            }

            // 删除确认弹窗同步展示对应平台图标，且不使用强调色
            const macTile = control("device-100000002")
            mouseClick(macTile, macTile.width / 2, macTile.height / 2, Qt.RightButton)
            tryVerify(() => control("deviceContextMenu").visible)
            mouseClick(control("contextDeleteDevice"))
            tryVerify(() => control("deleteConfirmDialog").visible)
            compare(control("deleteConfirmDeviceIcon").glyph, "macos")
            compare(control("deleteConfirmDeviceIcon").ink, home.ink)
            mouseClick(control("cancelDeleteButton"))
            tryVerify(() => !control("deleteConfirmDialog").visible)
        }
        function test_textInputContextMenusMatchDeviceMenuStyle() {
            const deviceMenu = control("deviceContextMenu")
            const target = control("remoteControlCode")
            const remoteIp = control("remoteIpAddress")
            const pair = control("remotePairingCode")
            const editBtn = control("editPairingCode")
            const localEditor = control("localPairEditor")

            const menu = target.ContextMenu.menu
            verify(menu !== null)
            verify(remoteIp.ContextMenu.menu !== null)
            compare(remoteIp.ContextMenu.menu.objectName, "textContextMenu")
            compare(menu.objectName, "textContextMenu")
            compare(menu.popupType, Popup.Item)
            compare(menu.padding, deviceMenu.padding)
            compare(menu.background.radius, deviceMenu.background.radius)
            compare(menu.background.radius, 10)
            compare(menu.background.color.toString(), home.popupBg.toString())
            compare(menu.background.border.color.toString(), home.popupBorder.toString())

            // 切浅色模式后颜色与“我的设备”卡片右键菜单保持完全同步
            home.darkMode = false
            compare(menu.background.color.toString(), "#ffffff")
            compare(menu.background.border.color.toString(), "#d5dae3")
            home.darkMode = true
            compare(menu.background.color.toString(), "#1b1b20")
            compare(menu.background.border.color.toString(), "#32323b")

            // 右键点击伙伴控制码输入框弹出中文圆角菜单，校验文案与编辑操作
            target.text = "482913075"
            target.forceActiveFocus()
            target.cursorPosition = target.length
            mouseClick(target, target.width / 2, target.height / 2, Qt.RightButton)
            tryVerify(() => menu.visible)

            const undoItem = findChild(menu.contentItem, "contextUndo")
            const redoItem = findChild(menu.contentItem, "contextRedo")
            const cutItem = findChild(menu.contentItem, "contextCut")
            const copyItem = findChild(menu.contentItem, "contextCopy")
            const pasteItem = findChild(menu.contentItem, "contextPaste")
            const deleteItem = findChild(menu.contentItem, "contextDelete")
            const selectAllItem = findChild(menu.contentItem, "contextSelectAll")
            verify(undoItem && redoItem && cutItem && copyItem && pasteItem && deleteItem && selectAllItem)
            compare(undoItem.text, "撤销")
            compare(redoItem.text, "重做")
            compare(cutItem.text, "剪切")
            compare(copyItem.text, "复制")
            compare(pasteItem.text, "粘贴")
            compare(deleteItem.text, "删除")
            compare(selectAllItem.text, "全选")
            compare(selectAllItem.background.radius, 6)
            verify(!cutItem.enabled)
            verify(!copyItem.enabled)
            verify(!deleteItem.enabled)
            verify(selectAllItem.enabled)

            // 点击“全选”后选中全部内容
            mouseClick(selectAllItem)
            tryVerify(() => !menu.visible)
            compare(target.selectedText, "482 913 075")

            // 全选状态下再次右键：剪切/复制/删除可用，全选置灰；点击“删除”清空内容
            mouseClick(target, target.width / 2, target.height / 2, Qt.RightButton)
            tryVerify(() => menu.visible)
            verify(cutItem.enabled)
            verify(copyItem.enabled)
            verify(deleteItem.enabled)
            verify(!selectAllItem.enabled)
            mouseClick(deleteItem)
            tryVerify(() => !menu.visible)
            compare(target.text, "")

            // 密码态输入框右键菜单应禁用剪切与复制，切明文后重新启用
            pair.text = "AB12CD34"
            pair.forceActiveFocus()
            pair.selectAll()
            compare(pair.echoMode, TextInput.Password)
            const pairMenu = pair.ContextMenu.menu
            verify(pairMenu !== null)
            mouseClick(pair, pair.width / 2, pair.height / 2, Qt.RightButton)
            tryVerify(() => pairMenu.visible)
            const pairCut = findChild(pairMenu.contentItem, "contextCut")
            const pairCopy = findChild(pairMenu.contentItem, "contextCopy")
            const pairDelete = findChild(pairMenu.contentItem, "contextDelete")
            verify(!pairCut.enabled)
            verify(!pairCopy.enabled)
            verify(pairDelete.enabled)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !pairMenu.visible)

            home.remotePairingVisible = true
            pair.forceActiveFocus()
            pair.selectAll()
            mouseClick(pair, pair.width / 2, pair.height / 2, Qt.RightButton)
            tryVerify(() => pairMenu.visible)
            verify(pairCut.enabled)
            verify(pairCopy.enabled)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !pairMenu.visible)

            // 本机配对码行内编辑框右键菜单弹出时，不应误退出编辑态
            mouseClick(editBtn)
            verify(home.editingPairing)
            const editorMenu = localEditor.ContextMenu.menu
            verify(editorMenu !== null)
            mouseClick(localEditor, localEditor.width / 2, localEditor.height / 2, Qt.RightButton)
            tryVerify(() => editorMenu.visible)
            verify(home.editingPairing)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !editorMenu.visible)
            verify(home.editingPairing)
        }

        function test_homeAccountPromptAndServerAuthModal() {
            backend.serverLoggedIn = false
            // 底部宣传大横幅已移除，改由控制码标题旁轻量提示触发登录
            verify(findChild(home, "homeServerAccountCard") === null)
            const hintBtn = control("remoteCardLoginHintButton")
            verify(hintBtn.visible)

            let requestedMode = ""
            let networkSettingsRequested = 0
            home.requestServerAuth.connect(function(m) { requestedMode = m })
            home.requestNetworkSettings.connect(function() { networkSettingsRequested += 1 })

            // 未填写中转服务器时，提示“未填中转服 · 去设置”并触发跳转设置页信号
            backend.serverAddress = ""
            waitForRendering(hintBtn)
            mouseClick(hintBtn)
            compare(networkSettingsRequested, 1)

            // 填写中转服务器后，变为“未登录 · 点击登录”并触发纯登录弹窗信号
            backend.saveServerConfig("pf.example.com", "")
            waitForRendering(hintBtn)
            mouseClick(hintBtn)
            compare(requestedMode, "login")

            // 验证纯净单步式 ServerAuthDialog：服务器地址已由设置页托管（只读显示当前域名，无服务器输入框与切换按钮），每次打开或切注册均实时刷新验证码策略
            backend.probedServerRegMode = "open"
            backend.probedEmailVerify = false
            const dlg = createTemporaryObject(authDialogComponent, home, { backend: backend })
            verify(dlg !== null)
            dlg.openWithMode("login")
            tryVerify(() => dlg.visible)
            waitForRendering(dlg.contentItem)

            verify(findChild(dlg.contentItem, "authDialogServerInput") === null)
            verify(findChild(dlg.contentItem, "authDialogContinueButton") === null)
            verify(findChild(dlg.contentItem, "authDialogSwitchServerButton") === null)
            verify(findChild(dlg.contentItem, "authDialogPasswordConfirmInput") === null)

            const lockedLabel = findChild(dlg.contentItem, "authDialogLockedServerLabel")
            const userField = findChild(dlg.contentItem, "authDialogUsernameInput")
            const codeField = findChild(dlg.contentItem, "authDialogEmailCodeInput")
            const sendCodeBtn = findChild(dlg.contentItem, "authDialogSendCodeButton")
            const passField = findChild(dlg.contentItem, "authDialogPasswordInput")
            const invField = findChild(dlg.contentItem, "authDialogInviteInput")
            const switchModeBtn = findChild(dlg.contentItem, "authDialogSwitchModeButton")
            const openWebBtn = findChild(dlg.contentItem, "authDialogOpenWebButton")
            const submitBtn = findChild(dlg.contentItem, "authDialogSubmitButton")

            compare(lockedLabel.text, "pf.example.com")

            mouseClick(openWebBtn)
            compare(backend.openedUrl, "https://pf.example.com/")

            // 模拟管理员刚刚在网页后台开启了邮箱验证码：点击“去注册”会立即刷新策略并展示 6 位邮箱验证码输入框
            backend.probedEmailVerify = true
            mouseClick(switchModeBtn)
            compare(dlg.authMode, "register")
            waitForRendering(dlg.contentItem)
            verify(!invField.parent.visible)
            verify(codeField.parent.parent.visible)

            userField.text = "alice@example.com"
            mouseClick(sendCodeBtn)
            compare(backend.sendEmailCodeCalls, 1)
            compare(backend.lastEmailCodeTarget, "alice@example.com")
            compare(backend.emailCodeCooldown, 60)

            // 切换服务端策略为 invite_only 时邀请码框显示
            backend.probedServerRegMode = "invite_only"
            waitForRendering(dlg.contentItem)
            verify(invField.parent.visible)

            codeField.text = "654321"
            passField.text = "StrongPass123"
            invField.text = "PFI-1111-2222"
            waitForRendering(dlg.contentItem)
            mouseClick(submitBtn)
            compare(backend.registerCalls, 1)
            compare(backend.lastInvitedCode, "PFI-1111-2222")
            compare(backend.lastSubmittedEmailCode, "654321")
            verify(backend.serverLoggedIn)
            tryVerify(() => !dlg.visible)
            verify(!hintBtn.visible)

            // 复刻真实 C++ SessionLauncher::authenticateServerAsync 异步完成重算时序：
            // 当 serverAuthBusy 为 true 时先将 serverLoggedIn 置为 true、随后再将 serverAuthBusy 置为 false，弹窗必须立即自动关闭
            backend.logoutServerAccount()
            verify(!backend.serverLoggedIn)
            dlg.openWithMode("login")
            tryVerify(() => dlg.visible)
            waitForRendering(dlg.contentItem)
            backend.serverAuthBusy = true
            verify(dlg.visible)
            backend.serverUsername = "alice@example.com"
            backend.serverLoggedIn = true
            backend.serverAuthBusy = false
            tryVerify(() => !dlg.visible)
        }
    }
}
