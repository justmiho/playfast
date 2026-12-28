import QtQuick
import QtTest
import "../../app" as Client

Item {
    id: stage
    width: 640
    height: 360
    SystemPalette { id: systemColors; colorGroup: SystemPalette.Active }

    Component {
        id: tabBarComponent
        Client.SessionTabBar {
            y: 16
            x: 12
            darkMode: true
            accent: systemColors.accent
        }
    }

    Component {
        id: closeDialogComponent
        Client.CloseRemoteDialog {
            anchors.fill: parent
            darkMode: true
            accent: systemColors.accent
        }
    }

    TestCase {
        name: "SessionTabBar"
        when: windowShown
        property var bar
        property int homeClicks: 0
        property int remoteClicks: 0
        property int closeClicks: 0

        function init() {
            homeClicks = 0
            remoteClicks = 0
            closeClicks = 0
            bar = createTemporaryObject(tabBarComponent, stage, {
                activeTab: "remote",
                remoteLabel: "Studio-PC",
                remoteConnected: false,
                remoteFrameReady: false,
                remoteStatus: "正在连接到 Studio-PC…",
                remoteStats: ""
            })
            verify(bar !== null)
            bar.homeTabClicked.connect(() => { homeClicks += 1; bar.activeTab = "home"; bar.settingsOpen = false })
            bar.remoteTabClicked.connect(() => { remoteClicks += 1; bar.activeTab = "remote"; bar.settingsOpen = false })
            bar.closeRemoteRequested.connect(() => { closeClicks += 1 })
            waitForRendering(bar)
        }

        function control(name) {
            const item = findChild(bar, name)
            verify(item !== null, name)
            return item
        }

        function test_twoTabsRenderAndSwitch() {
            const homeTab = control("titleBarHomeTab")
            const homeIcon = control("titleBarHomeTabIcon")
            const homeLabel = control("titleBarHomeTabLabel")
            const remoteTab = control("titleBarRemoteTab")
            const remoteIcon = control("titleBarRemoteTabIcon")
            const remoteLabel = control("titleBarRemoteTabLabel")
            const closeBtn = control("closeRemoteTabButton")

            verify(homeTab.visible)
            verify(remoteTab.visible)
            verify(homeTab.hitTestInteractive)
            verify(remoteTab.hitTestInteractive)
            verify(closeBtn.hitTestInteractive)
            verify(homeTab.x < remoteTab.x)

            compare(homeIcon.glyph, "home")
            compare(homeLabel.text, "首页")
            compare(remoteIcon.glyph, "device")
            compare(remoteLabel.text, "Studio-PC")

            // 初始选中远程画面标签，图标颜色跟随标签激活态而非连接状态
            verify(bar.remoteActive)
            verify(!bar.homeActive)
            compare(remoteIcon.ink, bar.activeInk)

            // 连接并渲染首帧后图标颜色保持不变
            bar.remoteConnected = true
            bar.remoteFrameReady = true
            compare(remoteIcon.ink, bar.activeInk)

            // 点击第一个标签（房子图标 + 首页）切回首页，远程标签图标随非激活态变柔和
            mouseClick(homeTab)
            compare(homeClicks, 1)
            compare(bar.activeTab, "home")
            verify(bar.homeActive)
            verify(!bar.remoteActive)
            compare(remoteIcon.ink, bar.inactiveInk)

            // 点击第二个标签切回远程画面
            mouseClick(remoteTab, 24, remoteTab.height / 2)
            compare(remoteClicks, 1)
            compare(bar.activeTab, "remote")
            verify(bar.remoteActive)

            // 点击关闭按钮仅触发断开，不误触发切换
            mouseClick(closeBtn)
            compare(closeClicks, 1)
            compare(remoteClicks, 1)
        }

        function test_settingsOpenClearsTabActiveState() {
            bar.settingsOpen = true
            verify(!bar.homeActive)
            verify(!bar.remoteActive)

            mouseClick(control("titleBarHomeTab"))
            verify(!bar.settingsOpen)
            verify(bar.homeActive)
        }

        function test_longRemoteLabelElidesWithinMaxWidth() {
            bar.remoteLabel = "Very-Long-Workstation-Hostname-In-Production-Cluster-001"
            waitForRendering(bar)
            const remoteTab = control("titleBarRemoteTab")
            verify(remoteTab.width <= 240)
            verify(control("titleBarRemoteTabLabel").truncated)
        }

        function test_tabToolTipRoundedAndLightGraySurface() {
            const closeTip = control("closeRemoteTabToolTip")
            const tabTip = control("remoteTabToolTip")
            compare(closeTip.background.radius, 8)
            compare(tabTip.background.radius, 8)
            compare(closeTip.background.color.toString(), "#232329")
            compare(tabTip.background.color.toString(), "#232329")

            bar.darkMode = false
            compare(closeTip.background.radius, 8)
            compare(closeTip.background.color.toString(), "#f4f5f7")
            compare(closeTip.background.border.color.toString(), "#d5dae3")
            compare(closeTip.contentItem.color.toString(), "#20252d")
            compare(tabTip.background.color.toString(), "#f4f5f7")
        }

        function test_closeRemoteConfirmDialogFlow() {
            let cancelCount = 0
            let confirmCount = 0
            const dialog = createTemporaryObject(closeDialogComponent, stage, {
                remoteLabel: "Studio-PC",
                remotePlatform: "macos",
                remoteStatus: "已连接",
                remoteConnected: true
            })
            verify(dialog !== null)
            dialog.cancelRequested.connect(() => { cancelCount += 1 })
            dialog.confirmRequested.connect(() => { confirmCount += 1 })
            waitForRendering(dialog)

            const title = findChild(dialog, "closeRemoteConfirmTitle")
            const message = findChild(dialog, "closeRemoteConfirmMessage")
            const label = findChild(dialog, "closeRemoteConfirmLabel")
            const status = findChild(dialog, "closeRemoteConfirmStatus")
            const icon = findChild(dialog, "closeRemoteConfirmDeviceIcon")
            const card = findChild(dialog, "closeRemoteConfirmCard")
            const cancelBtn = findChild(dialog, "cancelCloseRemoteButton")
            const confirmBtn = findChild(dialog, "confirmCloseRemoteButton")
            verify(title !== null && message !== null && label !== null && status !== null && icon !== null)
            verify(card !== null && cancelBtn !== null && confirmBtn !== null)

            compare(title.text, "断开远程连接")
            compare(label.text, "Studio-PC")
            compare(status.text, "已连接")
            compare(icon.glyph, "macos")
            compare(confirmBtn.text, "断开连接")

            // 点击弹窗卡片空白处不关闭也不断开
            mouseClick(card, 12, 12)
            compare(cancelCount, 0)
            compare(confirmCount, 0)

            // 点击取消不触发断开
            mouseClick(cancelBtn)
            compare(cancelCount, 1)
            compare(confirmCount, 0)

            // Esc 触发取消
            dialog.focusDefaultAction()
            keyClick(Qt.Key_Escape)
            compare(cancelCount, 2)
            compare(confirmCount, 0)

            // 点击遮罩空白区触发取消
            mouseClick(dialog, 4, 4)
            compare(cancelCount, 3)
            compare(confirmCount, 0)

            // 未连接完成时按钮文案与提示文案同步切换
            dialog.remoteConnected = false
            dialog.remoteStatus = ""
            dialog.remoteLabel = ""
            compare(label.text, "远程画面")
            compare(status.text, "正在连接…")
            compare(confirmBtn.text, "确认关闭")

            // 点击确认按钮触发关闭
            mouseClick(confirmBtn)
            compare(cancelCount, 3)
            compare(confirmCount, 1)
        }

        function test_remoteTabPlatformIcons() {
            const remoteIcon = control("titleBarRemoteTabIcon")
            compare(remoteIcon.glyph, "device")

            const cases = [
                {platform: "windows", glyph: "windows", filled: true},
                {platform: "macos", glyph: "macos", filled: true},
                {platform: "mac", glyph: "macos", filled: true},
                {platform: "android", glyph: "android", filled: false},
                {platform: "ios", glyph: "ios", filled: false},
                {platform: "", glyph: "device", filled: false}
            ]
            for (const entry of cases) {
                bar.remotePlatform = entry.platform
                compare(remoteIcon.glyph, entry.glyph)
                compare(remoteIcon.filledGlyph, entry.filled)
            }
        }
    }
}
