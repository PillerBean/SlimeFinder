import QtQuick
import SlimeFinder

Rectangle {
    id: root

    property string text: ""
    property bool primary: false
    property bool ghost: false
    property bool danger: false
    property bool small: false
    signal clicked()

    implicitWidth: Math.max(64, label.implicitWidth + (small ? 18 : 26))
    implicitHeight: small ? 26 : 34
    radius: Theme.radiusSmall
    color: {
        if (!root.enabled) return Theme.surface2
        if (root.primary) return mouse.containsMouse ? Theme.brand800 : Theme.brand700
        if (root.ghost) return mouse.containsMouse ? Theme.surface2 : "transparent"
        if (root.danger) return mouse.containsMouse ? Theme.amberSoft : Theme.surface
        return mouse.containsMouse ? Theme.surface2 : Theme.surface
    }
    border.width: root.ghost ? 0 : 1
    border.color: {
        if (root.primary) return root.primary ? Theme.brand700 : Theme.line
        if (root.danger) return Qt.rgba(Theme.danger.r, Theme.danger.g, Theme.danger.b, 0.35)
        return Theme.line
    }
    opacity: root.enabled ? 1.0 : 0.48
    scale: mouse.pressed && root.enabled ? 0.985 : 1.0

    Behavior on color { ColorAnimation { duration: Theme.motionFast } }
    Behavior on scale { NumberAnimation { duration: 80 } }

    Text {
        id: label
        anchors.centerIn: parent
        text: root.text
        color: root.primary ? "#FFFFFF" : (root.danger ? Theme.danger : Theme.ink2)
        font.family: Theme.fontFamily
        font.pixelSize: root.small ? 11 : 12
        font.weight: root.primary ? Font.DemiBold : Font.Normal
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        enabled: root.enabled
        cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: root.clicked()
    }
}
