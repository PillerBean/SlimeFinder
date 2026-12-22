import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: root

    property string message: ""

    width: 360
    height: Math.max(72, bubble.implicitHeight)
    visible: opacity > 0.001
    opacity: message.length > 0 ? 1 : 0
    z: 90
    transform: Translate {
        x: message.length > 0 ? 0 : 28
        Behavior on x { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
    }
    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

    Rectangle {
        id: bubble
        anchors.fill: parent
        implicitHeight: content.implicitHeight + 24
        radius: 12
        color: Theme.paper
        border.width: 1
        border.color: Qt.rgba(Theme.amber.r, Theme.amber.g, Theme.amber.b, 0.55)

        RowLayout {
            id: content
            anchors.fill: parent
            anchors.margins: 12
            spacing: 9

            AppIcon { name: "warning"; iconSize: 16; tone: "auto"; Layout.alignment: Qt.AlignTop }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3
                Text {
                    text: backend.tr("提示", backend.languageRevision); color: Theme.ink2
                    font.family: Theme.fontFamily; font.pixelSize: 10; font.weight: Font.DemiBold
                }
                Text {
                    text: root.message
                    color: Theme.muted
                    wrapMode: Text.WordWrap
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                    Layout.fillWidth: true
                }
            }
            AppButton {
                iconName: "close"
                small: true
                ghost: true
                Layout.alignment: Qt.AlignTop
                onClicked: backend.clearError()
            }
        }
    }
}
