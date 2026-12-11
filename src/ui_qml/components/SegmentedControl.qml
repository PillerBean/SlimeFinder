import QtQuick
import QtQuick.Layouts
import SlimeFinder

Rectangle {
    id: root

    property var options: []
    property int currentIndex: 0
    signal activated(int index)

    implicitWidth: row.implicitWidth + 6
    implicitHeight: 32
    radius: Theme.radiusSmall
    color: Theme.surface2
    border.width: 1
    border.color: Theme.line

    Rectangle {
        id: indicator
        readonly property var currentItem: optionsRepeater.itemAt(root.currentIndex)
        x: row.x + (currentItem ? currentItem.x : 0)
        y: row.y
        width: currentItem ? currentItem.width : 0
        height: row.height
        radius: 6
        color: Theme.surface
        border.width: 1
        border.color: Theme.line
        visible: currentItem !== undefined && currentItem !== null
        opacity: visible ? 1 : 0
        Behavior on x { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
        Behavior on width { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    }

    RowLayout {
        id: row
        anchors.fill: parent
        anchors.margins: 3
        spacing: 2
        z: 1

        Repeater {
            id: optionsRepeater
            model: root.options
            delegate: Rectangle {
                required property int index
                required property var modelData
                Layout.fillHeight: true
                implicitWidth: optionText.implicitWidth + 18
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
