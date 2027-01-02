import QtQuick
import QtQuick.Layouts

Item {
    id: root
    property bool darkMode: true
    // Array of strings OR { value, label, objectName?, enabled? }
    property var options: []
    property var currentValue: ""
    property real minSegmentWidth: 72
    property real segmentHeight: 34

    signal activated(var value, int index)
    signal aboutToActivate()

    Theme {
        id: theme
        dark: root.darkMode
    }

    readonly property int count: options ? options.length : 0
    readonly property int currentIndex: {
        if (!options || options.length === 0)
            return 0
        for (let i = 0; i < options.length; ++i) {
            const item = options[i]
            const val = (typeof item === "object" && item !== null && item.value !== undefined) ? item.value : item
            if (val === currentValue)
                return i
        }
        return -1
    }

    readonly property real segWidth: {
        let maxW = minSegmentWidth
        for (let i = 0; i < segRepeater.count; ++i) {
            const it = segRepeater.itemAt(i)
            if (it && it.neededWidth > maxW)
                maxW = it.neededWidth
        }
        return maxW
    }

    implicitWidth: count > 0 ? (count * segWidth + 6) : 80
    implicitHeight: segmentHeight
    height: segmentHeight
    opacity: enabled ? 1.0 : 0.45

    // Inset track
    Rectangle {
        anchors.fill: parent
        radius: height * 0.5
        color: theme.field
        border.width: 1
        border.color: theme.hair
    }

    // Animated sliding strong-glass thumb
    PfGlass {
        id: thumb
        visible: root.currentIndex >= 0 && root.count > 0
        darkMode: root.darkMode
        mode: "overlay"
        strong: true
        y: 3
        height: Math.max(0, root.height - 6)
        width: root.count > 0 ? Math.max(0, (root.width - 6) / root.count) : 0
        x: 3 + Math.max(0, root.currentIndex) * width
        glassRadius: height * 0.5
        shadowStrength: 0.24
        hasCustomGradient: true
        customColorA: theme.gs1
        customColorB: theme.gs2

        Behavior on x {
            NumberAnimation {
                duration: theme.springMs
                easing.type: Easing.OutBack
                easing.overshoot: 1.05
            }
        }
    }

    Row {
        anchors.fill: parent
        anchors.margins: 3
        spacing: 0

        Repeater {
            id: segRepeater
            model: root.options
            delegate: Item {
                id: segBtn
                required property var modelData
                required property int index

                readonly property var segVal: (typeof modelData === "object" && modelData !== null && modelData.value !== undefined)
                    ? modelData.value
                    : modelData
                readonly property string segLabel: (typeof modelData === "object" && modelData !== null && modelData.label !== undefined)
                    ? String(modelData.label)
                    : String(modelData)
                readonly property bool segEnabled: root.enabled && (
                    typeof modelData !== "object" || modelData === null || modelData.enabled === undefined || modelData.enabled
                )
                readonly property bool isCurrent: index === root.currentIndex
                readonly property real neededWidth: segText.implicitWidth + 28
                readonly property alias labelText: segBtn.segLabel

                function triggered() {
                    root.aboutToActivate()
                    root.currentValue = segBtn.segVal
                    root.activated(segBtn.segVal, segBtn.index)
                }

                objectName: (typeof modelData === "object" && modelData !== null && modelData.objectName)
                    ? String(modelData.objectName)
                    : ""
                width: root.count > 0 ? (root.width - 6) / root.count : root.minSegmentWidth
                height: root.height - 6

                Text {
                    id: segText
                    anchors.centerIn: parent
                    text: segBtn.segLabel
                    color: !segBtn.segEnabled ? theme.faint : (segBtn.isCurrent ? theme.ink : theme.muted)
                    font.family: theme.uiFont
                    font.pixelSize: theme.sizeLabel
                    font.weight: Font.DemiBold
                }

                MouseArea {
                    anchors.fill: parent
                    enabled: segBtn.segEnabled
                    cursorShape: segBtn.segEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onPressed: root.aboutToActivate()
                    onClicked: segBtn.triggered()
                }
            }
        }
    }
}
