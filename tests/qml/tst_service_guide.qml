import QtQuick
import QtQuick.Controls
import QtTest
import "../../desktop/app" as Client

Item {
    id: stage
    width: 960; height: 600
    SystemPalette { id: systemColors; colorGroup: SystemPalette.Active }
    Component { id: backendComponent; HomeBackend {} }
    Component {
        id: guideComponent
        Client.ServiceGuideDialog {
            anchors.fill: parent
            darkMode: true
            accent: systemColors.accent
        }
    }

    TestCase {
        name: "ServiceGuideDialog"
        when: windowShown
        property var dialog
        property var backend
        property int acceptCount: 0
        property int dismissCount: 0

        function init() {
            acceptCount = 0
            dismissCount = 0
            backend = createTemporaryObject(backendComponent, stage, {
                serviceSupported: true,
                installedBuild: false,
                serviceManaged: false,
                serviceInstallState: "not_installed"
            })
            dialog = createTemporaryObject(guideComponent, stage, {
                serviceInstallState: backend.serviceInstallState,
                serviceActionBusy: backend.serviceActionBusy,
                serviceActionMessage: backend.serviceActionMessage
            })
            verify(dialog !== null)
            dialog.acceptRequested.connect(function() { acceptCount += 1 })
            dialog.dismissRequested.connect(function() { dismissCount += 1 })
            waitForRendering(dialog)
        }

        function control(name) {
            const result = findChild(dialog, name)
            verify(result !== null, name)
            return result
        }

        function test_portableModeVisibilityAndInstallAction() {
            verify(backend.serviceOnboardingVisible)
            const acceptBtn = control("acceptServiceGuideButton")
            const dismissBtn = control("dismissServiceGuideButton")
            verify(acceptBtn.text.indexOf("启用") >= 0)
            verify(dismissBtn.enabled)

            mouseClick(acceptBtn)
            compare(acceptCount, 1)

            backend.acceptServiceOnboarding()
            compare(backend.installServiceCalls, 1)
            verify(backend.serviceManaged)
            verify(!backend.serviceOnboardingVisible)
        }

        function test_installedBuildSuppressesOnboarding() {
            backend.installedBuild = true
            verify(!backend.serviceOnboardingVisible)
        }

        function test_dismissPersistsSuppression() {
            const dismissBtn = control("dismissServiceGuideButton")
            mouseClick(dismissBtn)
            compare(dismissCount, 1)

            backend.dismissServiceOnboarding()
            compare(backend.dismissOnboardingCalls, 1)
            verify(!backend.serviceOnboardingVisible)
        }

        function test_stoppedServiceLabelAndBusyGuard() {
            dialog.serviceInstallState = "stopped"
            const acceptBtn = control("acceptServiceGuideButton")
            const dismissBtn = control("dismissServiceGuideButton")
            verify(acceptBtn.text.indexOf("启动服务") >= 0)

            dialog.serviceActionBusy = true
            dialog.serviceActionMessage = "正在请求管理员权限…"
            verify(!acceptBtn.enabled)
            verify(!dismissBtn.enabled)
            verify(control("serviceGuideFeedback").visible)

            // Busy state must block backdrop click dismissal
            mouseClick(control("serviceGuideBackdropArea"), 8, 8)
            compare(dismissCount, 0)
        }
    }
}
