import QtQuick
import SlimeFinder

Rectangle {
    id: root

    property string text: ""
    property string iconName: ""
    property bool primary: false
    property bool ghost: false
    property bool danger: false
    property bool small: false
    property bool hoverEffects: true
    property bool hovered: hoverEffects && hoverHandler.hovered
    property bool busy: false
    signal clicked()

    implicitWidth: Math.max(iconName.length > 0 && text.length === 0 ? (small ? 26 : 34) : 64, row.implicitWidth + (small ? 18 : 26))
    implicitHeight: small ? 26 : 34
    radius: Theme.radiusSmall
    color: {
        if (!root.enabled) return Theme.surface2
        if (root.busy) return root.primary ? Theme.brand700 : Theme.surface2
        if (root.primary) return root.hovered ? Theme.brand800 : Theme.brand700
        if (root.ghost) return root.hovered ? Theme.surfaceHover : "transparent"
        if (root.danger) return root.hovered ? Theme.amberSoft : Theme.surface
        return root.hovered ? Theme.surfaceHover : Theme.surface
    }
    border.width: root.ghost ? 0 : 1
    border.color: {
        if (root.primary) return root.primary ? Theme.brand700 : Theme.line
        if (root.danger) return Qt.rgba(Theme.danger.r, Theme.danger.g, Theme.danger.b, 0.35)
        return Theme.line
    }
    opacity: !root.enabled ? 0.55 : (root.busy ? 0.92 : 1.0)
    scale: mouse.pressed && root.enabled && !root.busy ? 0.985 : 1.0

    Behavior on color { ColorAnimation { duration: Theme.motionFast } }
    Behavior on scale { NumberAnimation { duration: 80 } }

    Row {
        id: row
        anchors.centerIn: parent
        spacing: 5

        AppIcon {
            id: leadingIcon
            visible: root.busy || root.iconName.length > 0
            name: root.busy ? "refresh" : root.iconName
            iconSize: root.small ? 12 : 14
            tone: root.primary ? "white" : "auto"
            anchors.verticalCenter: parent.verticalCenter
            RotationAnimator on rotation {
                from: 0; to: 360
                duration: 700
                loops: Animation.Infinite
                running: root.busy
            }
        }

        Text {
            id: label
            anchors.verticalCenter: parent.verticalCenter
            text: root.text
            color: !root.enabled ? Theme.muted : (root.primary ? "#FFFFFF" : (root.danger ? Theme.danger : Theme.ink2))
            font.family: Theme.fontFamily
            font.pixelSize: root.small ? 11 : 12
            font.weight: root.primary ? Font.DemiBold : Font.Normal
        }
    }

    HoverHandler {
        id: hoverHandler
        enabled: root.enabled && !root.busy && root.hoverEffects
        cursorShape: (root.enabled && !root.busy) ? Qt.PointingHandCursor : Qt.ArrowCursor
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        enabled: root.enabled && !root.busy
        cursorShape: (root.enabled && !root.busy) ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: root.clicked()
    }
}
