import QtQuick
import QtQuick.Layouts
import SlimeFinder

ColumnLayout {
    id: root

    property string label: ""
    property alias text: input.text
    property string placeholder: ""
    property string unit: ""
    property int inputHeight: Theme.controlHeight
    signal editingFinished()

    spacing: 5
    Layout.fillWidth: true

    Text {
        visible: root.label.length > 0
        text: root.label
        color: Theme.muted
        font.family: Theme.fontFamily
        font.pixelSize: 11
    }

    Rectangle {
        Layout.fillWidth: true
        height: root.inputHeight
        radius: Theme.radiusSmall
        color: Theme.surface
        border.width: 1
        border.color: input.activeFocus ? Theme.brand500 : Theme.line

        Behavior on border.color { ColorAnimation { duration: Theme.motionFast } }

        HoverHandler { cursorShape: Qt.IBeamCursor }

        Text {
            anchors.left: parent.left
            anchors.leftMargin: 9
            anchors.verticalCenter: parent.verticalCenter
            text: root.placeholder
            visible: input.text.length === 0
            color: Theme.faint
            font.family: Theme.fontFamily
            font.pixelSize: 12
        }

        // TextInput 的命中区只有文字那一行高度；点击输入框下半部分时
        // 需要由背景 MouseArea 接管并把焦点交给输入框。
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton
            cursorShape: Qt.IBeamCursor
            onClicked: input.forceActiveFocus()
        }

        TextInput {
            id: input
            anchors.left: parent.left
            anchors.right: unitLabel.left
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: 9
            anchors.rightMargin: 7
            verticalAlignment: TextInput.AlignVCenter
            color: Theme.ink
            selectionColor: Theme.brand100
            selectedTextColor: Theme.ink
            font.family: Theme.fontFamily
            font.pixelSize: 12
            clip: true
            onEditingFinished: root.editingFinished()
        }

        Text {
            id: unitLabel
            visible: root.unit.length > 0
            anchors.right: parent.right
            anchors.rightMargin: 9
            anchors.verticalCenter: parent.verticalCenter
            text: root.unit
            color: Theme.faint
            font.family: Theme.fontFamily
            font.pixelSize: 10
        }
    }
}
