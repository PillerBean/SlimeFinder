import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: root

    property bool opened: false
    signal showInfo(string title, string subtitle, string body, bool richText)
    signal showTelemetry(string title, string subtitle, string body, bool richText)
    visible: opened || opacity > 0.001
    enabled: opened
    opacity: opened ? 1 : 0
    scale: opened ? 1 : 0.985
    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    z: 130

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
        height: 410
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
                Image {
                    width: 34; height: 34
                    source: "qrc:/icons/brand-mark.svg"
                    sourceSize.width: 68; sourceSize.height: 68
                    fillMode: Image.PreserveAspectFit
                }
                ColumnLayout {
                    spacing: 1
                    Text {
                        text: "SlimeFinder"; color: Theme.ink
                        font.family: Theme.fontFamily; font.pixelSize: 17; font.weight: Font.DemiBold
                    }
                    Text {
                        text: backend.tr("史莱姆区块查找器 · v3.18.1.11", backend.languageRevision); color: Theme.muted
                        font.family: Theme.fontFamily; font.pixelSize: 10
                    }
                }
                Item { Layout.fillWidth: true }
                AppButton { iconName: "close"; small: true; onClicked: root.opened = false }
            }

            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

            Text {
                text: backend.tr("快速找到 Java / 基岩版的史莱姆区块与挂机位置。", backend.languageRevision)
                color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 12
                Layout.fillWidth: true
            }
            Text {
                text: backend.tr("Minecraft 史莱姆区块查找与农场规划工具", backend.languageRevision)
                color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10
                Layout.fillWidth: true
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: Theme.line
            }

            Repeater {
                model: [
                    { label: backend.tr("发布页 / 版本历史", backend.languageRevision), value: "GitHub Releases", action: "release" },
                    { label: backend.tr("开源许可", backend.languageRevision), value: "PolyForm Noncommercial 1.0.0", action: "license" },
                    { label: backend.tr("联系与鸣谢", backend.languageRevision), value: backend.tr("查看联系方式和贡献者", backend.languageRevision), action: "credits" },
                    { label: backend.tr("匿名统计", backend.languageRevision), value: backend.tr("默认关闭 · 查看说明", backend.languageRevision), action: "telemetry" }
                ]
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        text: modelData.label; color: Theme.muted
                        font.family: Theme.fontFamily; font.pixelSize: 10
                        Layout.preferredWidth: 120
                    }
                    Text {
                        text: modelData.value; color: Theme.brand700
                        font.family: Theme.fontFamily; font.pixelSize: 10
                        Layout.fillWidth: true
                    }
                    Text {
                        text: backend.tr("打开", backend.languageRevision); color: Theme.brand700
                        font.family: Theme.fontFamily; font.pixelSize: 10; font.underline: true
                        Layout.preferredWidth: 30
                        MouseArea {
                            anchors.fill: parent; anchors.margins: -4
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                if (modelData.action === "release")
                                    Qt.openUrlExternally("https://github.com/PillerBean/SlimeFinder/releases")
                                else if (modelData.action === "license")
                                    Qt.openUrlExternally("https://github.com/PillerBean/SlimeFinder/blob/main/LICENSE")
                                else if (modelData.action === "credits") {
                                    root.opened = false
                                    root.showInfo(backend.tr("联系与鸣谢", backend.languageRevision), backend.tr("反馈渠道与贡献者", backend.languageRevision),
                                                  backend.contactHtml + backend.creditsHtml, true)
                                } else {
                                    root.opened = false
                                    root.showTelemetry(backend.tr("匿名统计说明", backend.languageRevision), backend.tr("默认关闭；只在你主动开启后发送", backend.languageRevision),
                                                       backend.telemetryHtml, true)
                                }
                            }
                        }
                    }
                }
            }

            Item { Layout.fillHeight: true }
            Text {
                text: backend.tr("PolyForm Noncommercial · 非商业使用许可", backend.languageRevision)
                color: Theme.faint; font.family: Theme.fontFamily; font.pixelSize: 9
                Layout.fillWidth: true
            }
        }
    }

    Shortcut {
        sequence: "Escape"; enabled: root.opened
        onActivated: root.opened = false
    }
}
