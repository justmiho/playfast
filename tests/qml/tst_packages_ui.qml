import QtQuick
import QtQuick.Controls
import QtTest
import "../../desktop/app" as Client

Item {
    id: stage
    width: 920; height: 900

    QtObject {
        id: mockTheme
        property bool darkMode: true
        property color panel: "#19191c"
        property color inset: "#202024"
        property color well: "#131315"
        property color line: "#26262b"
        property color hoverFill: "#2a2a30"
        property color ink: "#f2f3f6"
        property color muted: "#a7a9b4"
        property color accent: "#0a84ff"
        property color success: "#67da96"
        property color warning: "#ffab9b"
    }

    Component {
        id: mockPackagesComp
        QtObject {
            property bool supported: true
            property string packagesDir: "C:\\ProgramData\\playfast\\packages"
            property string sourceId: "github"
            property string customSourceUrl: ""
            readonly property string effectiveSourceUrl: sourceId === "custom"
                ? customSourceUrl
                : (sourceId === "ghfast" ? "https://ghfast.top/https://github.com/justmiho/playfast/releases/latest/download/"
                                         : "https://github.com/justmiho/playfast/releases/latest/download/")
            readonly property var sourcePresets: [
                { id: "github", label: "GitHub 官方源", desc: "official" },
                { id: "ghfast", label: "国内镜像 (ghfast)", desc: "mirror" },
                { id: "custom", label: "自定义源", desc: "custom" }
            ]
            property bool aiCoreInstalled: false
            property string aiCoreVersion: ""
            property bool aiCoreBusy: false
            property real aiCoreProgress: 0
            property string aiCoreStatus: ""
            property bool voicePackInstalled: false
            property string voicePackVersion: ""
            property bool voicePackBusy: false
            property real voicePackProgress: 0
            property string voicePackStatus: ""
            property var calls: []

            function setDownloadSource(id, customUrl) {
                sourceId = id
                if (customUrl !== undefined) customSourceUrl = customUrl
                calls = calls.concat(["source:" + id + ":" + customSourceUrl])
            }
            function installPackage(pkgId) {
                calls = calls.concat(["install:" + pkgId])
                if (pkgId === "ai-core") {
                    aiCoreInstalled = true
                    aiCoreVersion = "0.1.0"
                    aiCoreStatus = "安装完成（v0.1.0），已就绪"
                } else if (pkgId === "voice-pack") {
                    voicePackInstalled = true
                    voicePackVersion = "0.1.0"
                    voicePackStatus = "安装完成（v0.1.0），已就绪"
                }
            }
            function cancelDownload(pkgId) {
                calls = calls.concat(["cancel:" + pkgId])
            }
            function removePackage(pkgId) {
                calls = calls.concat(["remove:" + pkgId])
                if (pkgId === "ai-core") { aiCoreInstalled = false; aiCoreVersion = "" }
                if (pkgId === "voice-pack") { voicePackInstalled = false; voicePackVersion = "" }
            }
        }
    }

    Component {
        id: mockBackendComp
        QtObject {
            property var agent: null
            property var packages: null
        }
    }

    Component {
        id: panelComp
        Client.AgentSettingsPanel {
            width: 860
            theme: mockTheme
        }
    }

    TestCase {
        name: "PackageManagerUI"
        when: windowShown
        property var pkgs
        property var backend
        property var panel

        function init() {
            pkgs = createTemporaryObject(mockPackagesComp, stage)
            backend = createTemporaryObject(mockBackendComp, stage, { packages: pkgs })
            panel = createTemporaryObject(panelComp, stage, { backend: backend })
            verify(panel !== null)
            waitForRendering(panel)
        }

        function control(name) {
            const c = findChild(panel, name)
            verify(c !== null, name)
            return c
        }

        function test_sourceSelectionAndCustomUrl() {
            verify(control("agentPackagesCard").visible)
            const srcSel = control("pkgSourceSelector")
            mouseClick(srcSel)
            tryVerify(() => srcSel.dropdownOpen)
            mouseClick(findChild(srcSel.popupContent, "pkgSource-ghfast"))
            compare(pkgs.sourceId, "ghfast")

            mouseClick(srcSel)
            tryVerify(() => srcSel.dropdownOpen)
            mouseClick(findChild(srcSel.popupContent, "pkgSource-custom"))
            compare(pkgs.sourceId, "custom")
            const input = control("pkgCustomSourceInput")
            verify(input.visible)
            input.text = "https://files.example.com/playfast/"
            mouseClick(control("pkgSaveCustomSourceBtn"))
            compare(pkgs.customSourceUrl, "https://files.example.com/playfast/")
        }

        function test_installAndRemoveDataPacks() {
            compare(control("pkgAiCoreState").text, "未安装")
            compare(control("pkgVoicePackState").text, "未安装")

            mouseClick(control("pkgAiCoreActionBtn"))
            verify(pkgs.aiCoreInstalled)
            verify(control("pkgAiCoreState").text.indexOf("0.1.0") >= 0)
            verify(control("pkgAiCoreRemoveBtn").visible)

            mouseClick(control("pkgVoicePackActionBtn"))
            verify(pkgs.voicePackInstalled)
            verify(control("pkgVoicePackState").text.indexOf("0.1.0") >= 0)

            mouseClick(control("pkgVoicePackRemoveBtn"))
            verify(!pkgs.voicePackInstalled)
        }
    }
}
