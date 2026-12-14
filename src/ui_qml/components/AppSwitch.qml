import QtQuick
import SlimeFinder

Rectangle {
    id: root

    property bool checked: false
    property bool nextChecked: false
    signal toggled()

    width: 34
    height: 20
    radius: 10
    color: checked ? Theme.brand600 : Theme.lineStrong
    Behavior on color { ColorAnimation { duration: Theme.motionFast } }

    Rectangle {
        width: 16
        height: 16
        radius: 8
        y: 2
        x: root.checked ? 16 : 2
        color: "#FFFFFF"
        Behavior on x { NumberAnimation { duration: Theme.motionFast; easing.type: Easing.OutCubic } }
        border.width: 1
        border.color: root.checked ? Theme.brand600 : Theme.lineStrong
    }

    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        onClicked: {
            root.nextChecked = !root.checked
            root.toggled()
        }
    }
}
