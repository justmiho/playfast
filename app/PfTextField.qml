import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T

Item {
    id: root
    property bool darkMode: true
    property alias text: textInput.text
    property alias inputItem: textInput
    property alias maximumLength: textInput.maximumLength
    property alias validator: textInput.validator
    property alias readOnly: textInput.readOnly
    property alias inputMethodHints: textInput.inputMethodHints
    property string placeholderText: ""
    property string iconGlyph: ""
    property real iconSize: 17
    property bool passwordField: false
    property bool passwordRevealed: false
    property bool passwordToggleVisible: passwordField
    property string passwordToggleObjectName: ""
    property bool clearable: false
    property string clearButtonObjectName: ""
    property bool error: false
    property bool tabularNums: false
    property bool monospaceFont: false
    property real letterSpacing: (passwordField && !passwordRevealed && textInput.text.length > 0) ? 2.5 : (tabularNums ? 0.4 : 0)
    property real fieldHeight: 46
    property real fieldRadius: 15
    property real fontPixelSize: 15
    property real horizontalPadding: 14

    signal accepted()
    signal textEdited()
    signal editingFinished()
    signal cleared()

    readonly property alias inputActiveFocus: textInput.activeFocus

    function forceInputFocus() {
        textInput.forceActiveFocus()
    }

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property bool isFocused: textInput.activeFocus

    implicitWidth: 240
    implicitHeight: fieldHeight
    height: fieldHeight
    opacity: enabled ? 1.0 : 0.5

    // Outer 4px glow halo for focus or error (.input:focus-within / .input.bad)
    Rectangle {
        visible: (root.isFocused || root.error) && root.enabled
        anchors.fill: parent
        anchors.margins: -3.5
        radius: root.fieldRadius + 3.5
        color: "transparent"
        border.width: 3.5
        border.color: root.error
            ? Qt.rgba(theme.err.r, theme.err.g, theme.err.b, 0.16)
            : Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.18)
    }

    Rectangle {
        anchors.fill: parent
        radius: root.fieldRadius
        color: root.isFocused ? theme.fieldFocus : theme.field
        border.width: (root.isFocused || root.error) ? 1.5 : 1.0
        border.color: root.error
            ? Qt.rgba(theme.err.r, theme.err.g, theme.err.b, 0.78)
            : (root.isFocused
                ? Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.72)
                : theme.hair)

        Behavior on color { ColorAnimation { duration: theme.fastMs } }
        Behavior on border.color { ColorAnimation { duration: theme.fastMs } }
    }

    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.IBeamCursor
        acceptedButtons: Qt.LeftButton
        onPressed: (mouse) => {
            if (!textInput.activeFocus)
                textInput.forceActiveFocus()
            mouse.accepted = false
        }
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: root.horizontalPadding
        anchors.rightMargin: (clearBtn.visible || eyeBtn.visible) ? 8 : root.horizontalPadding
        spacing: 10

        HomeIcon {
            visible: root.iconGlyph.length > 0
            width: root.iconSize
            height: root.iconSize
            glyph: root.iconGlyph
            ink: root.error ? theme.err : (root.isFocused ? theme.ink : theme.faint)
            Layout.alignment: Qt.AlignVCenter
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            Text {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                visible: textInput.text.length === 0 && (!textInput.preeditText || textInput.preeditText.length === 0)
                text: root.placeholderText
                color: theme.faint
                font.family: theme.uiFont
                font.pixelSize: root.fontPixelSize
                font.weight: Font.Medium
                elide: Text.ElideRight
            }

            T.TextField {
                id: textInput
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                background: Item {}
                color: theme.ink
                selectionColor: Qt.rgba(theme.accent.r, theme.accent.g, theme.accent.b, 0.35)
                selectedTextColor: theme.ink
                selectByMouse: true
                clip: true
                echoMode: (root.passwordField && !root.passwordRevealed) ? TextInput.Password : TextInput.Normal
                passwordCharacter: "●"
                font.family: root.monospaceFont ? theme.monoFont : theme.uiFont
                font.pixelSize: root.fontPixelSize
                font.weight: Font.Medium
                font.letterSpacing: root.letterSpacing
                font.features: root.tabularNums ? ({ "tnum": 1 }) : ({})
                onAccepted: root.accepted()
                onTextEdited: root.textEdited()
                onEditingFinished: root.editingFinished()

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.RightButton
                    cursorShape: Qt.IBeamCursor
                    onPressed: (mouse) => {
                        textInput.forceActiveFocus()
                        ctxMenu.popup(textInput, mouse.x, mouse.y)
                    }
                }
            }
        }

        PfIconButton {
            id: clearBtn
            objectName: root.clearButtonObjectName
            visible: root.clearable && textInput.text.length > 0 && !root.readOnly
            darkMode: root.darkMode
            size: "sm"
            iconSize: 13
            glyph: "x"
            tooltipText: qsTr("清除")
            Layout.alignment: Qt.AlignVCenter
            onClicked: {
                textInput.text = ""
                root.textEdited()
                root.cleared()
            }
        }

        PfIconButton {
            id: eyeBtn
            objectName: root.passwordToggleObjectName
            visible: root.passwordToggleVisible && root.passwordField
            darkMode: root.darkMode
            size: "sm"
            iconSize: 16
            glyph: root.passwordRevealed ? "eye" : "eyeoff"
            tooltipText: root.passwordRevealed ? qsTr("隐藏") : qsTr("显示")
            Layout.alignment: Qt.AlignVCenter
            onClicked: root.passwordRevealed = !root.passwordRevealed
        }
    }

    AppTextContextMenu {
        id: ctxMenu
        darkMode: root.darkMode
        targetField: textInput
    }
}
