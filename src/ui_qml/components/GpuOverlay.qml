import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: root

    property bool opened: false

    anchors.fill: parent
    visible: opened || opacity > 0.001
    enabled: opened
    opacity: opened ? 1 : 0
    scale: opened ? 1 : 0.985
    z: 125
    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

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

        width: 520
        height: 400
        radius: 16
        color: Theme.paper
        border.width: 1
        border.color: Theme.line

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 18
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                AppIcon { name: "target"; iconSize: 18; tone: "auto" }
                ColumnLayout {
                    spacing: 1
                    Text {
                        text: backend.tr("GPU 加速", backend.languageRevision); color: Theme.ink
                        font.family: Theme.fontFamily; font.pixelSize: 15; font.weight: Font.DemiBold
                    }
                    Text {
                        text: backend.tr("设备状态与回退说明", backend.languageRevision); color: Theme.muted
                        font.family: Theme.fontFamily; font.pixelSize: 10
                    }
                }
                Item { Layout.fillWidth: true }
                AppButton { iconName: "close"; small: true; onClicked: root.opened = false }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Rectangle {
                    width: 10; height: 10; radius: 5
                    color: (backend.gpuEnabled && backend.gpuAvailable) ? Theme.brand500
                           : (backend.gpuEnabled ? Theme.amber : Theme.faint)
                }
                Text {
                    text: (backend.gpuEnabled && backend.gpuAvailable) ? backend.tr("可用", backend.languageRevision) : (backend.gpuEnabled ? backend.tr("已启用 · 未就绪", backend.languageRevision) : backend.tr("未启用", backend.languageRevision))
                    color: (backend.gpuEnabled && backend.gpuAvailable) ? Theme.brand600 : Theme.ink2
                    font.family: Theme.fontFamily; font.pixelSize: 12; font.weight: Font.DemiBold
                }
                Item { Layout.fillWidth: true }
                AppButton {
                    text: backend.gpuProbing ? backend.tr("检测中…", backend.languageRevision) : backend.tr("检测一次", backend.languageRevision)
                    enabled: !backend.running
                    small: true; primary: true
                    busy: backend.gpuProbing
                    onClicked: backend.probeGpu()
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 130
                radius: 9
                color: Theme.surface2
                border.width: 1
                border.color: Theme.line
                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 7
                    Text {
                        text: backend.gpuStatusText
                        color: Theme.muted; wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily; font.pixelSize: 10
                        Layout.fillWidth: true
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Text { text: backend.tr("设备", backend.languageRevision); color: Theme.faint; font.family: Theme.fontFamily; font.pixelSize: 9; Layout.preferredWidth: 50 }
                        Text {
                            text: backend.gpuDevice.length > 0 ? backend.gpuDevice : "—"
                            color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 10
                            Layout.fillWidth: true; elide: Text.ElideRight
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Text { text: backend.tr("显存", backend.languageRevision); color: Theme.faint; font.family: Theme.fontFamily; font.pixelSize: 9; Layout.preferredWidth: 50 }
                        Text {
                            text: backend.gpuVram.length > 0 ? backend.gpuVram : "—"
                            color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 10
                            Layout.fillWidth: true
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Text { text: backend.tr("计算单元", backend.languageRevision); color: Theme.faint; font.family: Theme.fontFamily; font.pixelSize: 9; Layout.preferredWidth: 50 }
                        Text {
                            text: backend.gpuCompute.length > 0 ? backend.gpuCompute : "—"
                            color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 10
                            Layout.fillWidth: true
                        }
                    }
                }
            }

            Text {
                text: backend.tr("GPU 自检通过不会自动启用；如需 GPU，请在左侧硬件面板切换。GPU 开启后搜索严格使用 GPU，仅自检失败时整次使用 CPU。", backend.languageRevision)
                color: Theme.muted; wrapMode: Text.WordWrap
                font.family: Theme.fontFamily; font.pixelSize: 10
                Layout.fillWidth: true
            }
            Item { Layout.fillHeight: true }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                AppButton { text: backend.tr("关闭", backend.languageRevision); onClicked: root.opened = false }
            }
        }
    }

    Shortcut {
        sequence: "Escape"; enabled: root.opened
        onActivated: root.opened = false
    }
}
