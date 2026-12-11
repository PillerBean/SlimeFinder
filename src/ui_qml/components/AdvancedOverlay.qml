import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: root

    property bool opened: false
    visible: opened || opacity > 0.001
    enabled: opened
    opacity: opened ? 1 : 0
    scale: opened ? 1 : 0.985
    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    z: 110

    Rectangle {
        anchors.fill: parent
        color: "#00000055"
        MouseArea { anchors.fill: parent; onClicked: root.opened = false }
    }

    Rectangle {
        anchors.centerIn: parent
        MouseArea {
            anchors.fill: parent
            z: -1
            onClicked: {}
        }

        width: Math.min(620, parent.width - 40)
        height: Math.min(540, parent.height - 40)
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
                AppIcon { name: "sliders"; iconSize: 18; tone: "auto" }
                ColumnLayout {
                    spacing: 1
                    Text {
                        text: "更多选项"; color: Theme.ink
                        font.family: Theme.fontFamily; font.pixelSize: 15; font.weight: Font.DemiBold
                    }
                    Text {
                        text: "只放常用执行项；完整设置仍在设置页。"; color: Theme.muted
                        font.family: Theme.fontFamily; font.pixelSize: 10
                    }
                }
                Item { Layout.fillWidth: true }
                AppButton { iconName: "close"; small: true; onClicked: root.opened = false }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

            Text {
                text: "执行"; color: Theme.faint
                font.family: Theme.fontFamily; font.pixelSize: 10; font.weight: Font.DemiBold
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Field {
                    label: "线程数"; unit: ""
                    Layout.preferredWidth: 140
                    text: String(backend.threads)
                    onEditingFinished: backend.threads = parseInt(text) || backend.threads
                }
                Item { Layout.fillWidth: true }
                Text {
                    text: "GPU 加速"; color: Theme.ink2
                    font.family: Theme.fontFamily; font.pixelSize: 11
                }
                Rectangle {
                    width: 8; height: 8; radius: 4
                    color: backend.gpuAvailable ? Theme.brand500
                           : (backend.gpuEnabled ? Theme.amber : Theme.faint)
                }
                AppSwitch {
                    checked: backend.gpuEnabled
                    onToggled: backend.gpuEnabled = checked
                }
                AppButton {
                    text: backend.gpuProbing ? "检测中…" : "检测 GPU"
                    small: true
                    busy: backend.gpuProbing
                    onClicked: backend.probeGpu()
                }
            }

            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }
            Text {
                text: "结果"; color: Theme.faint
                font.family: Theme.fontFamily; font.pixelSize: 10; font.weight: Font.DemiBold
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: "图案方向固定"; color: Theme.ink2
                    font.family: Theme.fontFamily; font.pixelSize: 11
                    Layout.fillWidth: true
                }
                AppSwitch {
                    checked: backend.lockDirection
                    onToggled: backend.lockDirection = checked
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: "允许相似位置"; color: Theme.ink2
                    font.family: Theme.fontFamily; font.pixelSize: 11
                    Layout.fillWidth: true
                }
                AppSwitch {
                    checked: backend.settings.allowHomogeneousResults
                    onToggled: backend.setSetting("allowHomogeneousResults", checked)
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: "有效面积下限"; color: Theme.ink2
                    font.family: Theme.fontFamily; font.pixelSize: 11
                    Layout.fillWidth: true
                }
                AppSwitch {
                    checked: backend.minCoverageEnabled
                    onToggled: backend.setMinCoverageEnabled(checked)
                }
                Field {
                    width: 92
                    text: backend.minCoverage.toFixed(2)
                    onEditingFinished: backend.setMinCoverage(parseFloat(text) || 0.0)
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Field {
                    label: "内存上限"; unit: "MB"
                    Layout.preferredWidth: 160
                    text: String(backend.settings.memLimitMB)
                    onEditingFinished: backend.setSetting("memLimitMB", parseInt(text) || 0)
                }
                Text {
                    text: "0 = 自动"; color: Theme.faint
                    font.family: Theme.fontFamily; font.pixelSize: 10
                }
                Item { Layout.fillWidth: true }
            }

            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }
            Text {
                text: backend.gpuEnabled || backend.threads > 0
                      ? "修改后立即生效，并会用于下一次搜索。"
                      : "所有搜索参数会立即生效。"
                color: Theme.muted; wrapMode: Text.WordWrap
                font.family: Theme.fontFamily; font.pixelSize: 10
                Layout.fillWidth: true
            }
            Item { Layout.fillHeight: true }

            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                AppButton { text: "完成"; primary: true; onClicked: root.opened = false }
            }
        }
    }

    Shortcut {
        sequence: "Escape"; enabled: root.opened
        onActivated: root.opened = false
    }
}
