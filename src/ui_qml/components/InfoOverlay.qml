import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SlimeFinder

Item {
    id: root

    property bool opened: false
    property string title: ""
    property string subtitle: ""
    property string body: ""
    property bool richText: true
    property string iconName: "info"
    property bool showTelemetrySwitch: false

    visible: opened || opacity > 0.001
    enabled: opened
    opacity: opened ? 1 : 0
    scale: opened ? 1 : 0.985
    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    z: 120

    Rectangle {
        anchors.fill: parent
        color: "#00000066"
        MouseArea { anchors.fill: parent; onClicked: root.opened = false }
    }

    Rectangle {
        anchors.centerIn: parent
        MouseArea {
            anchors.fill: parent
            z: -1
            onClicked: {}
        }

        width: Math.min(760, parent.width - 40)
        height: Math.min(640, parent.height - 40)
        radius: 16
        color: Theme.paper
        border.width: 1
        border.color: Theme.line

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 16
                AppIcon { name: root.iconName; iconSize: 18; tone: "auto" }
                ColumnLayout {
                    spacing: 1
                    Text {
                        text: root.title; color: Theme.ink
                        font.family: Theme.fontFamily; font.pixelSize: 15; font.weight: Font.DemiBold
                    }
                    Text {
                        text: root.subtitle; color: Theme.muted
                        font.family: Theme.fontFamily; font.pixelSize: 10
                    }
                }
                Item { Layout.fillWidth: true }
                AppButton { iconName: "close"; small: true; onClicked: root.opened = false }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

            ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.margins: 16
                clip: true
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                ScrollBar.vertical.policy: ScrollBar.AsNeeded
                TextArea {
                    id: textArea
                    width: parent.width
                    readOnly: true
                    text: root.body
                    textFormat: root.richText ? TextEdit.RichText : TextEdit.PlainText
                    color: Theme.ink2
                    selectionColor: Theme.brand100
                    wrapMode: TextArea.Wrap
                    font.family: root.richText ? Theme.fontFamily : "Consolas"
                    font.pixelSize: 11
                    background: null
                    onLinkActivated: link => Qt.openUrlExternally(link)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                Layout.bottomMargin: 8
                spacing: 10
                visible: root.showTelemetrySwitch

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 1
                    Text {
                        text: backend.tr("匿名统计", backend.languageRevision)
                        color: Theme.ink
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                    }
                    Text {
                        Layout.fillWidth: true
                        text: backend.tr("默认关闭；只在你主动开启后发送", backend.languageRevision)
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                        wrapMode: Text.Wrap
                    }
                }
                AppSwitch {
                    checked: backend.telemetryEnabled
                    onToggled: backend.telemetryEnabled = nextChecked
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 14
                Text {
                    text: backend.tr("Esc / 点击遮罩关闭", backend.languageRevision)
                    color: Theme.faint; font.family: Theme.fontFamily; font.pixelSize: 9
                }
                Item { Layout.fillWidth: true }
                AppButton { text: backend.tr("关闭", backend.languageRevision); onClicked: root.opened = false }
            }
        }
    }

    Shortcut {
        sequence: "Escape"
        enabled: root.opened
        onActivated: root.opened = false
    }
}
