import QtQuick
import QtQuick.Layouts
import SlimeFinder

Rectangle {
    id: root

    property var options: []
    property int currentIndex: 0
    signal activated(int index)

    readonly property real itemSpacing: 2
    readonly property real itemWidth: row.width > 0 && options.length > 0
                                     ? (row.width - itemSpacing * (options.length - 1)) / options.length
                                     : 0

    implicitWidth: Math.max(80, options.length * 56 + 6)
    implicitHeight: 32
    radius: Theme.radiusSmall
    color: Theme.surface2
    border.width: 1
    border.color: Theme.line

    Rectangle {
        id: indicator
        x: row.x + root.currentIndex * (root.itemWidth + root.itemSpacing)
        y: row.y
        width: root.itemWidth
        height: row.height
        radius: 6
        color: Theme.surface
        border.width: 1
        border.color: Theme.line
        visible: root.options.length > 0 && root.itemWidth > 0
        Behavior on x { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
        Behavior on width { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    }

    RowLayout {
        id: row
        anchors.fill: parent
        anchors.margins: 3
        spacing: root.itemSpacing
        z: 1

        Repeater {
            model: root.options
            delegate: Rectangle {
                required property int index
                required property var modelData
                Layout.fillWidth: true
                Layout.fillHeight: true
                implicitWidth: 0
                radius: 6
                color: "transparent"

                Text {
                    id: optionText
                    anchors.centerIn: parent
                    text: index >= 0 && root.options.length > 0 ? String(root.options[index]) : ""
                    color: root.currentIndex === index ? Theme.brand700 : Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                    font.weight: root.currentIndex === index ? Font.DemiBold : Font.Normal
                    Behavior on color { ColorAnimation { duration: Theme.motionFast } }
                }

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        root.currentIndex = index
                        root.activated(index)
                    }
                }
            }
        }
    }
}
