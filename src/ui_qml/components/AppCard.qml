import QtQuick
import QtQuick.Layouts
import SlimeFinder

Rectangle {
    id: root

    property string title: ""
    property string hint: ""
    property string tag: ""
    default property alias content: contentColumn.data

    color: Theme.surface
    radius: Theme.radius
    border.width: 1
    border.color: Theme.line
    implicitWidth: 240
    implicitHeight: Math.max(140, headerRow.implicitHeight + contentColumn.implicitHeight + 9 + 28)

    MouseArea {
        anchors.fill: parent
        z: -1
        onClicked: root.forceActiveFocus()
        // Let the surrounding Flickable handle the wheel; this layer only clears focus.
        onWheel: wheel.accepted = false
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 14
        spacing: 9

        RowLayout {
            id: headerRow
            Layout.fillWidth: true
            spacing: 7

            Text {
                text: root.title
                color: Theme.ink
                font.family: Theme.fontFamily
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
            Rectangle {
                visible: root.tag.length > 0
                width: tagLabel.implicitWidth + 12
                height: 18
                radius: 9
                color: Theme.brand50
                border.width: 1
                border.color: Theme.line
                Text {
                    id: tagLabel
                    anchors.centerIn: parent
                    text: root.tag
                    color: Theme.brand700
                    font.family: Theme.fontFamily
                    font.pixelSize: 9
                }
            }
            Text {
                visible: root.hint.length > 0
                text: root.hint
                color: Theme.muted
                font.family: Theme.fontFamily
                font.pixelSize: 10
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignRight
                elide: Text.ElideRight
            }
        }

        ColumnLayout {
            id: contentColumn
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignTop
            spacing: 8
        }
    }
}
