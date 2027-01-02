import QtQuick
import QtTest
import "../../desktop/app" as Client

Item {
    id: stage
    width: 760
    height: 320
    SystemPalette { id: systemColors; colorGroup: SystemPalette.Active }

    Component {
        id: toolbarComponent
        Client.RemoteToolbar {
            width: stage.width
            darkMode: true
            accent: systemColors.accent
            useWindowPopup: false
        }
    }

    TestCase {
        name: "RemoteToolbar"
        when: windowShown
        property var bar
        property var selectedDisplays: []
        property var selectedFormats: []
        property int forceRelayCount: 0
        property int restoreDirectCount: 0
        property int oneToOneCount: 0
        property int fullscreenCount: 0
        property int muteToggleCount: 0
        property int sysKeysToggleCount: 0
        property int privacyToggleCount: 0
        property int relMouseToggleCount: 0

        function init() {
            selectedDisplays = []
            selectedFormats = []
            forceRelayCount = 0
            restoreDirectCount = 0
            oneToOneCount = 0
            fullscreenCount = 0
            muteToggleCount = 0
            sysKeysToggleCount = 0
            privacyToggleCount = 0
            relMouseToggleCount = 0
            bar = createTemporaryObject(toolbarComponent, stage, {
                remoteWidth: 1920,
                remoteHeight: 1080,
                resolutionText: "1920×1080",
                latencyMs: 12.4,
                rttMs: 2.1,
                latencyText: "12 ms",
                displays: [
                    { index: 0, number: 1, width: 1920, height: 1080, primary: true, label: "显示器 1", resolution: "1920×1080" }
                ],
                activeDisplayIndex: 0,
                displayCount: 1,
                activeDisplayLabel: "显示器 1",
                activeCodec: 2,
                activeChroma444: false,
                currentCodecSupports444: true,
                currentCodecSupports420: true,
                activeFormatLabel: "HEVC",
                availableFormats: [
                    { codec: 2, label: "HEVC", supports420: true, supports444: true },
                    { codec: 1, label: "H.264", supports420: true, supports444: false }
                ],
                connectionMode: 1,
                connectionDirectIp: false,
                canForceRelay: true,
                canRestoreDirect: false,
                connectionSwitching: false,
                connectionSwitchTarget: 0,
                fullscreen: false
            })
            verify(bar !== null)
            bar.displaySelected.connect((idx) => { selectedDisplays.push(idx) })
            bar.formatSelected.connect((codec, c444) => { selectedFormats.push({ codec: codec, chroma444: c444 }) })
            bar.forceRelayRequested.connect(() => { forceRelayCount += 1 })
            bar.restoreDirectRequested.connect(() => { restoreDirectCount += 1 })
            bar.oneToOneRequested.connect(() => { oneToOneCount += 1 })
            bar.fullscreenToggleRequested.connect(() => { fullscreenCount += 1 })
            bar.audioMuteToggleRequested.connect(() => { muteToggleCount += 1 })
            bar.systemKeysGrabToggleRequested.connect(() => { sysKeysToggleCount += 1 })
            bar.privacyToggleRequested.connect(() => { privacyToggleCount += 1 })
            bar.relativeMouseToggleRequested.connect(() => { relMouseToggleCount += 1 })
            waitForRendering(bar)
        }

        function control(name) {
            const item = findChild(bar, name)
            verify(item !== null, name)
            return item
        }

        function test_agentOnlyAfterNegotiation() {
            const button = control("toolbarAgentButton")
            const full = control("toolbarFullscreenButton")
            let requests = 0
            bar.agentRequested.connect(() => requests++)
            verify(!button.visible)
            bar.agentReady = true
            waitForRendering(bar)
            verify(button.visible)
            mouseClick(button)
            compare(requests, 1)
            bar.floatingOverlay = true
            bar.fullscreen = true
            bar.displays = [{index: 0, label: "显示器 1"}, {index: 1, label: "显示器 2"}]
            bar.displayCount = 2
            for (const w of [1100, 990, 960, 930, 900, 880, 800, 760, 720, 690, 645, 620, 600, 585, 540, 510, 460]) {
                bar.width = w
                waitForRendering(bar)
                verify(button.visible && full.visible)
                verify(button.x + button.width <= full.x)
                verify(full.mapToItem(bar, 0, 0).x + full.width <= bar.width,
                       [bar.width, full.x, full.width, button.x, button.width,
                        ...Array.from(button.parent.children, child => child.visible ? child.objectName + ":" + child.width : "-")].join(" "))
            }
            mouseClick(button)
            compare(requests, 2)
            bar.agentReady = false
            verify(!button.visible)
        }

        function test_orderAndDefaultReadouts() {
            const res = control("toolbarResolution")
            const lat = control("toolbarLatency")
            const disp = control("toolbarDisplayButton")
            const codec = control("toolbarCodecButton")
            const chroma444 = control("toolbarChroma444Button")
            const conn = control("toolbarConnectionButton")
            const oneToOne = control("toolbarOneToOneButton")
            const fs = control("toolbarFullscreenButton")

            verify(res.x < lat.x)
            verify(!disp.visible)
            verify(lat.x < codec.x)
            verify(chroma444.visible)
            verify(codec.x < chroma444.x)
            verify(chroma444.x < conn.x)
            verify(conn.x < oneToOne.x)
            verify(oneToOne.x < fs.x)

            compare(control("toolbarResolutionText").text, "1920×1080")
            compare(control("toolbarLatencyText").text, "12 ms")
            compare(control("toolbarCodecText").text, "HEVC")
            compare(control("toolbarConnectionText").text, "P2P 直连")
            compare(control("toolbarFullscreenText").text, "全屏")
            compare(control("toolbarFullscreenIcon").glyph, "fullscreen")
            verify(oneToOne.enabled)
        }

        function test_singleMonitorHasNoDropdownMultiMonitorSwitches() {
            const dispBtn = control("toolbarDisplayButton")
            const chevron = control("toolbarDisplayChevron")
            const popup = control("toolbarDisplayPopup")

            verify(!dispBtn.visible)
            verify(!chevron.visible)

            bar.displays = [
                { index: 0, number: 1, width: 1920, height: 1080, primary: true, label: "显示器 1", resolution: "1920×1080" },
                { index: 1, number: 2, width: 2560, height: 1440, primary: false, label: "显示器 2", resolution: "2560×1440" }
            ]
            bar.displayCount = 2
            waitForRendering(bar)

            verify(dispBtn.visible)
            verify(!chevron.visible)
            compare(control("toolbarDisplayText").text, "屏 1/2")
            mouseClick(dispBtn)
            verify(!popup.visible)
            compare(selectedDisplays.length, 1)
            compare(selectedDisplays[0], 1)

            bar.activeDisplayIndex = 1
            waitForRendering(bar)
            compare(control("toolbarDisplayText").text, "屏 2/2")
            mouseClick(dispBtn)
            compare(selectedDisplays.length, 2)
            compare(selectedDisplays[1], 0)
        }

        function test_codecDropdownSwitchesMutuallySupportedFormat() {
            const codecBtn = control("toolbarCodecButton")
            const chevron = control("toolbarCodecChevron")
            const popup = control("toolbarCodecPopup")
            const chroma444Btn = control("toolbarChroma444Button")

            // 当前编码（HEVC）支持 4:4:4，按钮显示在编码切换右边并可独立开关
            verify(chroma444Btn.visible)
            mouseClick(chroma444Btn)
            compare(selectedFormats.length, 1)
            compare(selectedFormats[0].codec, 2)
            compare(selectedFormats[0].chroma444, true)

            bar.activeChroma444 = true
            waitForRendering(bar)
            mouseClick(chroma444Btn)
            compare(selectedFormats.length, 2)
            compare(selectedFormats[1].codec, 2)
            compare(selectedFormats[1].chroma444, false)

            // 处于 4:4:4 开启状态时，切换到不支持 4:4:4 的 H.264，自动回退 4:2:0
            verify(chevron.visible)
            mouseClick(codecBtn)
            tryVerify(() => popup.visible)

            const optH264 = findChild(popup.contentItem, "toolbarFormatOption-1")
            verify(optH264 !== null, "toolbarFormatOption-1")
            mouseClick(optH264)
            tryVerify(() => !popup.visible)
            compare(selectedFormats.length, 3)
            compare(selectedFormats[2].codec, 1)
            compare(selectedFormats[2].chroma444, false)

            // 当前编码不支持 4:4:4 时，4:4:4 按钮自动隐藏
            bar.activeCodec = 1
            bar.activeChroma444 = false
            bar.currentCodecSupports444 = false
            waitForRendering(bar)
            verify(!chroma444Btn.visible)

            // 仅剩单个共同支持的编码时隐藏下拉箭头且不弹出菜单
            bar.availableFormats = [{ codec: 1, label: "H.264", supports420: true, supports444: false }]
            waitForRendering(bar)
            verify(!chevron.visible)
            mouseClick(codecBtn)
            verify(!popup.visible)
        }

        function test_oneToOneAndFullscreenButtons() {
            const oneToOne = control("toolbarOneToOneButton")
            const fsBtn = control("toolbarFullscreenButton")

            mouseClick(oneToOne)
            compare(oneToOneCount, 1)

            bar.remoteWidth = 0
            bar.remoteHeight = 0
            verify(!oneToOne.enabled)
            mouseClick(oneToOne)
            compare(oneToOneCount, 1)

            mouseClick(fsBtn)
            compare(fullscreenCount, 1)

            bar.fullscreen = true
            waitForRendering(bar)
            compare(control("toolbarFullscreenText").text, "退出全屏")
            compare(control("toolbarFullscreenIcon").glyph, "fullscreen-exit")
        }

        function test_latencyColorThresholds() {
            const dot = control("toolbarLatencyDot")
            bar.latencyMs = -1
            const unknownColor = dot.color.toString()
            bar.latencyMs = 15
            const goodColor = dot.color.toString()
            bar.latencyMs = 55
            const midColor = dot.color.toString()
            bar.latencyMs = 120
            const highColor = dot.color.toString()

            verify(goodColor !== unknownColor)
            verify(midColor !== goodColor)
            verify(highColor !== midColor)
        }

        function test_fullscreenSlideDownOverlayProperties() {
            bar.floatingOverlay = true
            bar.fullscreen = true
            waitForRendering(bar)
            compare(control("toolbarFullscreenText").text, "退出全屏")
            compare(control("toolbarFullscreenIcon").glyph, "fullscreen-exit")
            verify(!bar.popupOpen)

            // 打开下拉菜单后 popupOpen 应为 true（阻止全屏工具栏自动收回）
            mouseClick(control("toolbarCodecButton"))
            tryVerify(() => bar.popupOpen)
            bar.closePopups()
            tryVerify(() => !bar.popupOpen)
        }

        function test_toolbarToolTipRoundedAndLightThemeColor() {
            const tip = control("toolbarResolutionToolTip")
            compare(tip.background.radius, 8)
            compare(tip.background.color.toString(), "#232329")

            bar.darkMode = false
            compare(tip.background.radius, 8)
            compare(tip.background.color.toString(), "#f4f5f7")
            compare(tip.background.border.color.toString(), "#d5dae3")
            compare(tip.contentItem.color.toString(), "#20252d")
        }

        function test_adaptiveEncodingResolutionVsPhysicalResolutionToolTip() {
            const tip = control("toolbarResolutionToolTip")
            const oneToOne = control("toolbarOneToOneButton")

            // 编码分辨率与被控端物理分辨率一致（或尚未上报物理分辨率）时，提示文案为“分辨率”
            compare(tip.text, "分辨率")
            bar.remotePhysicalWidth = 1920
            bar.remotePhysicalHeight = 1080
            compare(tip.text, "分辨率")

            // 控制端小窗口触发降分辨率编码时，提示明确展示编码分辨率与远端物理分辨率
            bar.remotePhysicalWidth = 2560
            bar.remotePhysicalHeight = 1440
            bar.remoteWidth = 1280
            bar.remoteHeight = 720
            bar.resolutionText = "1280×720"
            waitForRendering(bar)
            compare(control("toolbarResolutionText").text, "1280×720")
            compare(tip.text, "当前编码分辨率 1280×720 · 远端 2560×1440")
            verify(oneToOne.enabled)
        }

        function test_connectionModeAndForceRelayDropdown() {
            const connBtn = control("toolbarConnectionButton")
            const connText = control("toolbarConnectionText")
            const connTip = control("toolbarConnectionToolTip")
            const chevron = control("toolbarConnectionChevron")
            const popup = control("toolbarConnectionPopup")

            // 1. 当前为 P2P 直连且允许强制中继：显示“P2P 直连”及下拉箭头，仅弹出“强制中继”选项
            compare(connText.text, "P2P 直连")
            verify(chevron.visible)
            mouseClick(connBtn)
            tryVerify(() => popup.visible)
            verify(bar.popupOpen)

            const forceOpt = findChild(popup.contentItem, "toolbarForceRelayOption")
            const restoreOpt = findChild(popup.contentItem, "toolbarRestoreDirectOption")
            verify(forceOpt !== null && forceOpt.visible, "toolbarForceRelayOption")
            verify(restoreOpt !== null && !restoreOpt.visible, "toolbarRestoreDirectOption hidden in P2P")
            const forceOptText = findChild(popup.contentItem, "toolbarForceRelayOptionText")
            verify(forceOptText !== null, "toolbarForceRelayOptionText")
            compare(forceOptText.text, "强制中继")
            mouseClick(forceOpt)
            tryVerify(() => !popup.visible)
            compare(forceRelayCount, 1)

            // 2. 切换中状态（P2P -> Relay）：显示“切换中…”，隐藏下拉箭头，点击不弹出
            bar.connectionSwitching = true
            bar.connectionSwitchTarget = 2
            bar.canForceRelay = false
            waitForRendering(bar)
            compare(connText.text, "切换中…")
            compare(connTip.text, "正在切换至中继…")
            verify(!chevron.visible)
            mouseClick(connBtn)
            verify(!popup.visible)

            // 3. 从 P2P 切到中继后（canRestoreDirect=true）：显示“中继”与下拉箭头，可“切回直连”
            bar.connectionSwitching = false
            bar.connectionSwitchTarget = 0
            bar.connectionMode = 2
            bar.canForceRelay = false
            bar.canRestoreDirect = true
            waitForRendering(bar)
            compare(connText.text, "中继")
            verify(chevron.visible)
            mouseClick(connBtn)
            tryVerify(() => popup.visible)
            verify(!forceOpt.visible)
            verify(restoreOpt.visible)
            const restoreOptText = findChild(popup.contentItem, "toolbarRestoreDirectOptionText")
            verify(restoreOptText !== null, "toolbarRestoreDirectOptionText")
            compare(restoreOptText.text, "切回直连")
            mouseClick(restoreOpt)
            tryVerify(() => !popup.visible)
            compare(restoreDirectCount, 1)

            // 4. 切换中状态（Relay -> P2P）：提示切回直连
            bar.connectionSwitching = true
            bar.connectionSwitchTarget = 1
            bar.canRestoreDirect = false
            waitForRendering(bar)
            compare(connText.text, "切换中…")
            compare(connTip.text, "正在切回 P2P 直连…")
            verify(!chevron.visible)

            // 5. 仅支持中继（canRestoreDirect=false）：只显示“中继”，无下拉菜单
            bar.connectionSwitching = false
            bar.connectionSwitchTarget = 0
            bar.connectionMode = 2
            bar.canForceRelay = false
            bar.canRestoreDirect = false
            waitForRendering(bar)
            compare(connText.text, "中继")
            verify(!chevron.visible)
            mouseClick(connBtn)
            verify(!popup.visible)

            // 6. IP 直连模式：显示“IP 直连”，无下拉菜单
            bar.connectionMode = 1
            bar.connectionDirectIp = true
            bar.canForceRelay = false
            waitForRendering(bar)
            compare(connText.text, "IP 直连")
            verify(!chevron.visible)
            mouseClick(connBtn)
            verify(!popup.visible)

            // 7. 未知状态：显示“--”，无下拉菜单
            bar.connectionMode = 0
            bar.connectionDirectIp = false
            waitForRendering(bar)
            compare(connText.text, "--")
            verify(!chevron.visible)
            mouseClick(connBtn)
            verify(!popup.visible)

            // 8. 下拉菜单打开时若不再允许切换，自动关闭
            bar.connectionMode = 2
            bar.canRestoreDirect = true
            waitForRendering(bar)
            mouseClick(connBtn)
            tryVerify(() => popup.visible)
            bar.canRestoreDirect = false
            tryVerify(() => !popup.visible)
        }

        function test_muteSysKeysAndShortcutsPopup() {
            const muteBtn = control("toolbarMuteButton")
            const sysKeysBtn = control("toolbarSysKeysButton")
            const scBtn = control("toolbarShortcutsButton")
            const scPopup = control("toolbarShortcutsPopup")

            verify(muteBtn.visible)
            verify(sysKeysBtn.visible)
            verify(scBtn.visible)
            compare(control("toolbarMuteIcon").glyph, "volume")
            compare(control("toolbarSysKeysIcon").glyph, "kbd")
            verify(sysKeysBtn.isActive)

            mouseClick(muteBtn)
            compare(muteToggleCount, 1)
            bar.audioMuted = true
            waitForRendering(bar)
            compare(control("toolbarMuteIcon").glyph, "volume-off")

            mouseClick(sysKeysBtn)
            compare(sysKeysToggleCount, 1)
            bar.systemKeysGrabbed = false
            waitForRendering(bar)
            compare(control("toolbarSysKeysIcon").glyph, "kbd")
            verify(!sysKeysBtn.isActive)

            // 打开快捷键与实时控制浮层并验证菜单内开关
            mouseClick(scBtn)
            tryVerify(() => scPopup.visible)
            const popSys = findChild(scPopup.contentItem, "popupToggleSysKeys")
            const popMute = findChild(scPopup.contentItem, "popupToggleMute")
            const popRel = findChild(scPopup.contentItem, "popupToggleRelMouse")
            verify(popSys && popMute && popRel)

            mouseClick(popSys)
            compare(sysKeysToggleCount, 2)
            mouseClick(popMute)
            compare(muteToggleCount, 2)
            mouseClick(popRel)
            compare(relMouseToggleCount, 1)
            tryVerify(() => !scPopup.visible)

            // 验证纯黑隐私屏按钮与文件传输进度胶囊
            const privBtn = control("toolbarPrivacyButton")
            const xferBadge = control("toolbarTransferBadge")
            verify(!privBtn.visible)
            verify(!xferBadge.visible)

            bar.privacySupported = true
            bar.transferActive = true
            bar.transferProgressPermille = 550
            bar.transferStatusText = "正在发送文件 1/2 (55%)"
            waitForRendering(bar)
            verify(privBtn.visible)
            verify(xferBadge.visible)
            compare(control("toolbarPrivacyIcon").glyph, "privacy")
            compare(control("toolbarTransferText").text, "正在发送文件 1/2 (55%)")

            mouseClick(privBtn)
            compare(privacyToggleCount, 1)
            bar.privacyEnabled = true
            waitForRendering(bar)
            compare(control("toolbarPrivacyIcon").glyph, "eye-off")

            mouseClick(scBtn)
            tryVerify(() => scPopup.visible)
            const popPriv = findChild(scPopup.contentItem, "popupTogglePrivacy")
            verify(popPriv !== null && popPriv.visible)
            mouseClick(popPriv)
            compare(privacyToggleCount, 2)
            bar.closePopups()
        }

        function test_resolutionAndBitratePopups() {
            bar.width = 960
            bar.remotePhysicalWidth = 2560
            bar.remotePhysicalHeight = 1440
            bar.localScreenWidth = 1920
            bar.localScreenHeight = 1080
            bar.displayModes = [
                { width: 2560, height: 1440, refreshHz: 144, label: "2560×1440 · 144Hz" },
                { width: 1920, height: 1080, refreshHz: 60, label: "1920×1080 · 60Hz" }
            ]
            bar.displayModeModified = true
            bar.originalPhysicalWidth = 2560
            bar.originalPhysicalHeight = 1440
            waitForRendering(bar)

            let pickedResModes = []
            let pickedDisplayModes = []
            let restoreCount = 0
            let pickedBitrates = []
            bar.resolutionModeSelected.connect((m) => pickedResModes.push(m))
            bar.displayModeSelected.connect((w, h, hz) => pickedDisplayModes.push({ w: w, h: h, hz: hz }))
            bar.restoreDisplayModeRequested.connect(() => { restoreCount += 1 })
            bar.bitrateChanged.connect((kbps, fixed) => pickedBitrates.push({ kbps: kbps, fixed: fixed }))

            const resBtn = control("toolbarResolution")
            const resPopup = control("toolbarResolutionPopup")
            mouseClick(resBtn)
            tryVerify(() => resPopup.visible)
            waitForRendering(bar)

            const cap1080 = findChild(resPopup.contentItem, "toolbarResModeOption-cap_1080p")
            verify(cap1080 !== null)
            mouseClick(cap1080)
            compare(pickedResModes.length, 1)
            compare(pickedResModes[0], "cap_1080p")
            tryVerify(() => !resPopup.visible)

            mouseClick(resBtn)
            tryVerify(() => resPopup.visible)
            waitForRendering(bar)
            const matchLocal = findChild(resPopup.contentItem, "toolbarMatchLocalModeOption")
            verify(matchLocal !== null && matchLocal.visible)
            mouseClick(matchLocal)
            compare(pickedDisplayModes.length, 1)
            compare(pickedDisplayModes[0].w, 1920)
            compare(pickedDisplayModes[0].h, 1080)

            mouseClick(resBtn)
            tryVerify(() => resPopup.visible)
            waitForRendering(bar)
            const restoreOpt = findChild(resPopup.contentItem, "toolbarRestoreDisplayModeOption")
            verify(restoreOpt !== null && restoreOpt.visible)
            mouseClick(restoreOpt)
            compare(restoreCount, 1)

            const brBtn = control("toolbarBitrateButton")
            const brPopup = control("toolbarBitratePopup")
            verify(brBtn.visible)
            mouseClick(brBtn)
            tryVerify(() => brPopup.visible)
            waitForRendering(bar)

            const fixedModeBtn = findChild(brPopup.contentItem, "toolbarBitrateMode-fixed")
            const brPresetSel = findChild(brPopup.contentItem, "toolbarBitratePresetSelector")
            verify(fixedModeBtn !== null && brPresetSel !== null)
            mouseClick(fixedModeBtn)
            compare(pickedBitrates.length, 1)
            compare(pickedBitrates[0].fixed, true)
            bar.bitrateMode = "fixed"
            mouseClick(brPresetSel)
            tryVerify(() => brPresetSel.dropdownOpen)
            waitForRendering(brPresetSel.popupContent)
            const preset35 = findChild(brPresetSel.popupContent, "toolbarBitratePreset-35000")
            verify(preset35 !== null)
            brPresetSel.ensureOptionVisible(preset35)
            waitForRendering(brPresetSel.popupContent)
            mouseClick(preset35)
            tryVerify(() => !brPresetSel.dropdownOpen)
            compare(pickedBitrates.length, 2)
            compare(pickedBitrates[1].kbps, 35000)
            compare(pickedBitrates[1].fixed, true)
        }

        function test_bitrateVisibleAt1112WithAgentAndSliderStaysBoundAfterDrag() {
            bar.agentReady = true
            bar.width = 1112
            bar.bitrateKbps = 20000
            bar.bitrateMode = "auto"
            waitForRendering(bar)

            const brBtn = control("toolbarBitrateButton")
            const fullBtn = control("toolbarFullscreenButton")
            verify(brBtn.visible, "Bitrate button must be visible at default 1112px width when agentReady is true")
            verify(fullBtn.mapToItem(bar, 0, 0).x + fullBtn.width <= bar.width,
                   "Toolbar must not overflow at 1112px width with agentReady and bitrateButton visible")

            let emitted = []
            bar.bitrateChanged.connect((kbps, fixed) => {
                emitted.push({ kbps: kbps, fixed: fixed })
                bar.bitrateKbps = kbps
                bar.bitrateMode = fixed ? "fixed" : "auto"
            })

            const brPopup = control("toolbarBitratePopup")
            mouseClick(brBtn)
            tryVerify(() => brPopup.visible)
            waitForRendering(bar)

            const slider = findChild(brPopup.contentItem, "toolbarBitrateSlider")
            const brPresetSel = findChild(brPopup.contentItem, "toolbarBitratePresetSelector")
            verify(slider !== null && brPresetSel !== null)
            compare(Math.round(slider.value), 20)

            function pickBitratePreset(itemName) {
                mouseClick(brPresetSel)
                tryVerify(() => brPresetSel.dropdownOpen)
                waitForRendering(brPresetSel.popupContent)
                const item = findChild(brPresetSel.popupContent, itemName)
                verify(item !== null, itemName)
                brPresetSel.ensureOptionVisible(item)
                waitForRendering(brPresetSel.popupContent)
                mouseClick(item)
                tryVerify(() => !brPresetSel.dropdownOpen)
                verify(brPopup.visible, "Parent bitrate popup must stay open after selecting dropdown preset")
            }

            // Simulate dragging the slider and releasing
            slider.pressed = true
            slider.value = 28
            slider.moved()
            slider.pressed = false
            waitForRendering(bar)
            compare(emitted.length, 1)
            compare(emitted[0].kbps, 28000)
            compare(Math.round(slider.value), 28)

            // Clicking presets after a manual slider drag must still update the slider value
            pickBitratePreset("toolbarBitratePreset-50000")
            waitForRendering(bar)
            compare(emitted.length, 2)
            compare(emitted[1].kbps, 50000)
            compare(Math.round(slider.value), 50)

            pickBitratePreset("toolbarBitratePreset-4000")
            waitForRendering(bar)
            compare(emitted.length, 3)
            compare(emitted[2].kbps, 4000)
            compare(Math.round(slider.value), 4)

            // External remote bitrate sync must also keep updating the slider
            bar.bitrateKbps = 20000
            waitForRendering(bar)
            compare(Math.round(slider.value), 20)
        }
    }
}
