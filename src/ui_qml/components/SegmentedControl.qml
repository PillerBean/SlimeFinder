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

    RowLayout {
        id: row
        anchors.fill: parent
        anchors.margins: 3
        spacing: 2

        Repeater {
            model: root.options
            delegate: Rectangle {
                required property int index
                required property var modelData
                Layout.fillHeight: true
                implicitWidth: optionText.implicitWidth + 18
                radius: 6
                color: root.currentIndex === index ? Theme.surface : "transparent"
                border.width: root.currentIndex === index ? 1 : 0
                border.color: Theme.line

                Behavior on color { ColorAnimation { duration: Theme.motionFast } }

                Text {
                    id: optionText
                    anchors.centerIn: parent
                    text: index >= 0 && root.options.length > 0 ? String(root.options[index]) : ""
                    color: root.currentIndex === index ? Theme.brand700 : Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                    font.weight: root.currentIndex === index ? Font.DemiBold : Font.Normal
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
