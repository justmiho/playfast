pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts

FocusScope {
    id: dlg
    objectName: "serverAuthDialog"

    required property var backend
    required property bool darkMode
    property color accent: "#3B8CFF"
    property Item backdropSource: null

    property bool opened: false
    property string authMode: "login" // "login" | "register"
    property string localError: ""

    Theme {
        id: theme
        dark: dlg.darkMode
    }

    readonly property bool serverLoggedIn: Boolean(backend && backend.serverLoggedIn)
    readonly property bool serverAuthBusy: Boolean(backend && backend.serverAuthBusy)
    readonly property string serverAuthError: backend && backend.serverAuthError ? String(backend.serverAuthError) : ""
    readonly property string configuredServerAddr: backend && backend.serverAddress ? String(backend.serverAddress).trim() : ""
    readonly property string probedRegMode: backend && backend.probedServerRegMode ? String(backend.probedServerRegMode) : ""
    readonly property string probedAddress: backend && backend.probedServerAddress ? String(backend.probedServerAddress) : ""
    readonly property bool probedEmailVerify: Boolean(backend && backend.probedEmailVerify)
    readonly property bool probeBusy: Boolean(backend && backend.serverProbeBusy)
    readonly property bool emailCodeSending: Boolean(backend && backend.emailCodeSending)
    readonly property int emailCodeCooldown: backend && backend.emailCodeCooldown !== undefined
        ? Number(backend.emailCodeCooldown) : 0
    readonly property string emailCodeNotice: backend && backend.emailCodeNotice ? String(backend.emailCodeNotice) : ""

    readonly property string currentNormalizedAddr: {
        const raw = configuredServerAddr
        if (!raw.length || !backend || typeof backend.parseServerBundle !== "function")
            return raw
        const p = backend.parseServerBundle(raw)
        return (p && p.ok && p.normalizedAddress) ? String(p.normalizedAddress) : raw
    }
    readonly property bool probedMatched: currentNormalizedAddr.length > 0 && currentNormalizedAddr === probedAddress
    readonly property string activeRegMode: probedMatched && probedRegMode.length > 0 ? probedRegMode : "invite_only"
    readonly property bool activeEmailVerify: probedMatched && probedEmailVerify
    readonly property bool regClosedOnServer: authMode === "register" && activeRegMode === "closed"
    readonly property bool needInviteField: authMode === "register"
        && !regClosedOnServer
        && activeRegMode === "invite_only"
    readonly property string webPortalUrl: {
        if (!backend || typeof backend.serverWebPortalUrl !== "function")
            return ""
        return String(backend.serverWebPortalUrl(configuredServerAddr))
    }

    anchors.fill: parent
    visible: opened
    focus: opened
    z: 42

    function open() {
        opened = true
    }

    function close() {
        if (serverAuthBusy)
            return
        opened = false
    }

    function clearErrors() {
        dlg.localError = ""
        if (backend && typeof backend.clearServerAuthError === "function")
            backend.clearServerAuthError()
    }

    function refreshServerPolicy() {
        if (dlg.configuredServerAddr.length > 0 && backend && typeof backend.probeServerPublicInfo === "function")
            backend.probeServerPublicInfo(dlg.configuredServerAddr)
    }

    function openWithMode(mode) {
        dlg.authMode = (mode === "register") ? "register" : "login"
        passInput.passwordRevealed = false
        clearErrors()

        if (!userInput.text.trim().length && backend && backend.serverUsername)
            userInput.text = String(backend.serverUsername)
        passInput.text = ""
        emailCodeInput.text = ""

        dlg.open()
        refreshServerPolicy()
        Qt.callLater(() => userInput.forceInputFocus())
    }

    function requestEmailCode() {
        if (dlg.emailCodeSending || dlg.emailCodeCooldown > 0)
            return
        clearErrors()
        const email = userInput.text.trim()
        if (email.indexOf("@") <= 0 || email.indexOf(".") <= 0) {
            dlg.localError = qsTr("请输入有效的邮箱地址")
            userInput.forceInputFocus()
            return
        }
        if (backend && typeof backend.sendServerEmailCode === "function")
            backend.sendServerEmailCode(dlg.configuredServerAddr, email, inviteInput.text.trim())
    }

    function submitAuth() {
        if (dlg.serverAuthBusy || dlg.probeBusy || dlg.regClosedOnServer)
            return
        clearErrors()
        if (!dlg.configuredServerAddr.length) {
            dlg.localError = qsTr("请先填写中转服务器")
            return
        }
        const email = userInput.text.trim()
        if (email.indexOf("@") <= 0 || email.indexOf(".") <= 0) {
            dlg.localError = qsTr("请输入有效的邮箱地址")
            userInput.forceInputFocus()
            return
        }
        const pw = passInput.text
        if (!pw.length) {
            dlg.localError = qsTr("请输入密码")
            passInput.forceInputFocus()
            return
        }
        if (dlg.authMode === "register" && pw.length < 8) {
            dlg.localError = qsTr("密码长度至少 8 位")
            passInput.forceInputFocus()
            return
        }
        if (dlg.authMode === "register") {
            const emailCode = emailCodeInput.text.trim()
            if (dlg.activeEmailVerify && emailCode.length !== 6) {
                dlg.localError = qsTr("请输入 6 位邮箱验证码")
                emailCodeInput.forceInputFocus()
                return
            }
            const invite = inviteInput.text.trim()
            if (dlg.needInviteField && !invite.length) {
                dlg.localError = qsTr("请输入邀请码")
                inviteInput.forceInputFocus()
                return
            }
            if (backend && typeof backend.registerServerAccount === "function")
                backend.registerServerAccount(dlg.configuredServerAddr, email, pw, invite, emailCode)
        } else {
            if (backend && typeof backend.loginServerAccount === "function")
                backend.loginServerAccount(dlg.configuredServerAddr, email, pw)
        }
    }

    onServerLoggedInChanged: {
        if (serverLoggedIn && opened) {
            passInput.text = ""
            inviteInput.text = ""
            emailCodeInput.text = ""
            opened = false
        }
    }

    readonly property string feedbackMessage: {
        if (localError.length > 0)
            return localError
        if (serverAuthError.length > 0)
            return serverAuthError
        if (authMode === "register" && emailCodeNotice.length > 0)
            return emailCodeNotice
        return ""
    }
    readonly property bool feedbackIsError: localError.length > 0 || serverAuthError.length > 0

    PfDialog {
        anchors.fill: parent
        darkMode: dlg.darkMode
        open: dlg.opened
        dialogWidth: 400
        title: dlg.authMode === "register" ? qsTr("注册账号") : qsTr("登录账号")
        showCloseButton: true
        closeButtonObjectName: "authDialogCloseButton"
        closeBlocked: dlg.serverAuthBusy
        backdropSource: dlg.backdropSource
        hasActions: false
        onClosed: dlg.opened = false

        // Server domain status line
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 6
            Layout.bottomMargin: 18
            spacing: 8

            PfSpinner {
                visible: dlg.probeBusy
                size: 13
                strokeWidth: 1.8
                spinColor: theme.muted
            }

            PfDot {
                visible: !dlg.probeBusy
                darkMode: dlg.darkMode
                status: "ok"
                dotSize: 7
            }

            Text {
                objectName: "authDialogLockedServerLabel"
                text: dlg.configuredServerAddr + (dlg.probeBusy ? qsTr(" · 正在连接…") : "")
                color: theme.muted
                font.family: theme.uiFont
                font.pixelSize: 12
                elide: Text.ElideRight
                Layout.fillWidth: true
            }
        }

        PfBanner {
            visible: dlg.regClosedOnServer
            darkMode: dlg.darkMode
            kind: "warn"
            text: qsTr("当前服务器已关闭注册")
            Layout.fillWidth: true
            Layout.bottomMargin: 14
        }

        // Email field
        ColumnLayout {
            Layout.fillWidth: true
            Layout.bottomMargin: 14
            spacing: 7

            Text {
                text: qsTr("邮箱")
                color: theme.muted
                font.family: theme.uiFont
                font.pixelSize: 12
                font.weight: Font.Medium
                Layout.leftMargin: 4
            }

            PfTextField {
                id: userInput
                objectName: "authDialogUsernameInput"
                Layout.fillWidth: true
                darkMode: dlg.darkMode
                iconGlyph: "mail"
                placeholderText: "name@example.com"
                enabled: !dlg.regClosedOnServer && !dlg.probeBusy && !dlg.serverAuthBusy
                error: dlg.feedbackIsError && dlg.localError.indexOf("邮箱") >= 0 && dlg.localError.indexOf("验证码") < 0
                onTextEdited: dlg.clearErrors()
                onAccepted: passInput.forceInputFocus()
            }
        }

        // Email verification code (register & activeEmailVerify)
        ColumnLayout {
            visible: dlg.authMode === "register" && !dlg.regClosedOnServer && dlg.activeEmailVerify
            Layout.fillWidth: true
            Layout.bottomMargin: 14
            spacing: 7

            Text {
                text: qsTr("邮箱验证码")
                color: theme.muted
                font.family: theme.uiFont
                font.pixelSize: 12
                font.weight: Font.Medium
                Layout.leftMargin: 4
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                PfTextField {
                    id: emailCodeInput
                    objectName: "authDialogEmailCodeInput"
                    Layout.fillWidth: true
                    darkMode: dlg.darkMode
                    placeholderText: qsTr("6 位验证码")
                    maximumLength: 6
                    tabularNums: true
                    enabled: !dlg.serverAuthBusy && !dlg.probeBusy
                    error: dlg.feedbackIsError && dlg.localError.indexOf("验证码") >= 0
                    onTextEdited: dlg.clearErrors()
                    onAccepted: passInput.forceInputFocus()
                }

                PfButton {
                    objectName: "authDialogSendCodeButton"
                    darkMode: dlg.darkMode
                    kind: "glass"
                    size: "sm"
                    implicitHeight: 46
                    Layout.minimumWidth: 108
                    tabularNums: true
                    enabled: !dlg.emailCodeSending && dlg.emailCodeCooldown <= 0 && !dlg.serverAuthBusy && !dlg.probeBusy
                    busy: dlg.emailCodeSending
                    text: dlg.emailCodeCooldown > 0
                        ? (dlg.emailCodeCooldown + "s")
                        : qsTr("获取验证码")
                    onClicked: dlg.requestEmailCode()
                }
            }
        }

        // Password field
        ColumnLayout {
            Layout.fillWidth: true
            Layout.bottomMargin: 14
            spacing: 7

            Text {
                text: qsTr("密码")
                color: theme.muted
                font.family: theme.uiFont
                font.pixelSize: 12
                font.weight: Font.Medium
                Layout.leftMargin: 4
            }

            PfTextField {
                id: passInput
                objectName: "authDialogPasswordInput"
                passwordToggleObjectName: "authDialogPasswordEyeButton"
                Layout.fillWidth: true
                darkMode: dlg.darkMode
                iconGlyph: "lock"
                passwordField: true
                placeholderText: dlg.authMode === "register" ? qsTr("至少 8 位密码") : qsTr("密码")
                enabled: !dlg.regClosedOnServer && !dlg.probeBusy && !dlg.serverAuthBusy
                error: dlg.feedbackIsError && (dlg.localError.indexOf("密码") >= 0 || dlg.serverAuthError.length > 0)
                onTextEdited: dlg.clearErrors()
                onAccepted: {
                    if (dlg.needInviteField)
                        inviteInput.forceInputFocus()
                    else
                        dlg.submitAuth()
                }
            }
        }

        // Invite code field (register & invite_only)
        ColumnLayout {
            visible: dlg.needInviteField
            Layout.fillWidth: true
            Layout.bottomMargin: 14
            spacing: 7

            Text {
                text: qsTr("邀请码")
                color: theme.muted
                font.family: theme.uiFont
                font.pixelSize: 12
                font.weight: Font.Medium
                Layout.leftMargin: 4
            }

            PfTextField {
                id: inviteInput
                objectName: "authDialogInviteInput"
                Layout.fillWidth: true
                darkMode: dlg.darkMode
                placeholderText: qsTr("请输入邀请码")
                enabled: !dlg.serverAuthBusy && !dlg.probeBusy
                error: dlg.feedbackIsError && dlg.localError.indexOf("邀请码") >= 0
                onTextEdited: dlg.clearErrors()
                onAccepted: dlg.submitAuth()
            }
        }

        Text {
            objectName: "authDialogFeedbackText"
            visible: dlg.feedbackMessage.length > 0
            text: dlg.feedbackMessage
            color: dlg.feedbackIsError ? theme.err : theme.ok
            font.family: theme.uiFont
            font.pixelSize: 12
            wrapMode: Text.Wrap
            Layout.fillWidth: true
            Layout.leftMargin: 4
            Layout.bottomMargin: 12
        }

        PfButton {
            objectName: "authDialogSubmitButton"
            darkMode: dlg.darkMode
            kind: "cta"
            wide: true
            enabled: !dlg.serverAuthBusy && !dlg.probeBusy && !dlg.regClosedOnServer
            busy: dlg.serverAuthBusy || dlg.probeBusy
            text: dlg.serverAuthBusy
                ? qsTr("正在连接…")
                : (dlg.probeBusy
                    ? qsTr("正在检测…")
                    : (dlg.authMode === "register" ? qsTr("注册") : qsTr("登录")))
            onClicked: dlg.submitAuth()
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 16
            spacing: 8

            PfButton {
                objectName: "authDialogSwitchModeButton"
                darkMode: dlg.darkMode
                kind: "link"
                enabled: !dlg.serverAuthBusy
                text: dlg.authMode === "register"
                    ? qsTr("已有账号？返回登录")
                    : qsTr("还没有账号？去注册")
                onClicked: {
                    dlg.clearErrors()
                    dlg.authMode = (dlg.authMode === "register") ? "login" : "register"
                    dlg.refreshServerPolicy()
                }
            }

            Item { Layout.fillWidth: true }

            PfButton {
                objectName: "authDialogOpenWebButton"
                visible: dlg.webPortalUrl.length > 0
                darkMode: dlg.darkMode
                kind: "link"
                hasCustomLinkColor: true
                linkColor: theme.muted
                text: qsTr("打开网页")
                trailingGlyph: "ext"
                iconSize: 13
                onClicked: {
                    if (dlg.backend && typeof dlg.backend.openServerWebPortal === "function")
                        dlg.backend.openServerWebPortal(dlg.configuredServerAddr)
                }
            }
        }
    }
}
