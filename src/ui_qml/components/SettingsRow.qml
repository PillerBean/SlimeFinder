import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: root

    property string title: ""
    property string hint: ""
    default property alias content: controlSlot.data

    implicitHeight: 48
    Layout.fillWidth: true

    RowLayout {
        anchors.fill: parent
        spacing: 12

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            Text {
                text: root.title
                color: Theme.ink2
                font.family: Theme.fontFamily
                font.pixelSize: 12
            }
            Text {
                visible: root.hint.length > 0
                text: root.hint
                color: Theme.muted
                font.family: Theme.fontFamily
                font.pixelSize: 10
                elide: Text.ElideRight
                Layout.fillWidth: true
            }
        }

        Item {
            id: controlSlot
            Layout.preferredWidth: childrenRect.width
            Layout.preferredHeight: Math.max(32, childrenRect.height)
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: Theme.line
        opacity: 0.65
    }
}
