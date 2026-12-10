import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: page

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.pageMargin
        spacing: 12

        ColumnLayout {
            spacing: 2
            Text {
                text: "缓存中心"
                color: Theme.ink
                font.family: Theme.fontFamily
                font.pixelSize: 21
                font.weight: Font.DemiBold
            }
            Text {
                text: "优先下载官方缓存；也可以按范围本地构建。下载包与本地构建互不覆盖。"
                color: Theme.muted
                font.family: Theme.fontFamily
                font.pixelSize: 11
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 92
            radius: Theme.radius
            color: Theme.brand50
            border.width: 1
            border.color: Qt.rgba(Theme.brand500.r, Theme.brand500.g, Theme.brand500.b, 0.3)

            RowLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 13

                Rectangle {
                    width: 44
                    height: 44
                    radius: 13
                    color: Theme.brand700
                    Text {
                        anchors.centerIn: parent
                        text: "↓"
                        color: "#FFFFFF"
                        font.pixelSize: 22
                    }
                }
                ColumnLayout {
                    spacing: 3
                    RowLayout {
                        spacing: 7
                        Text {
                            text: "下载官方缓存"
                            color: Theme.ink
                            font.family: Theme.fontFamily
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }
                        Text {
                            text: "优先推荐"
                            color: Theme.brand700
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                        }
                    }
                    Text {
                        text: "免扫描、免等待；下载包独立存放，不占用本地构建上限。"
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                }
                Item { Layout.fillWidth: true }
                AppButton { text: "下载官方缓存"; primary: true }
                AppButton { text: "导入网盘缓存" }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 10

            AppCard {
                Layout.preferredWidth: 340
                Layout.fillHeight: true
                title: "本地构建"
                hint: "范围跟随搜索页"

                Field { label: "范围"; text: "131072"; unit: "区块" }
                Field { label: "构建大小上限"; text: "10240"; unit: "MB" }
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 86
                    radius: 9
                    color: Theme.surface2
                    border.width: 1
                    border.color: Theme.line
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 9
                        spacing: 4
                        RowLayout {
                            Text { text: "预计位图"; color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10 }
                            Item { Layout.fillWidth: true }
                            Text { text: "8,192 MB"; color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 10; font.weight: Font.DemiBold }
                        }
                        RowLayout {
                            Text { text: "当前上限"; color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10 }
                            Item { Layout.fillWidth: true }
                            Text { text: "10,240 MB"; color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 10; font.weight: Font.DemiBold }
                        }
                        Rectangle {
                            Layout.fillWidth: true; Layout.preferredHeight: 5; radius: 3; color: Theme.line
                            Rectangle { width: parent.width * 0.8; height: parent.height; radius: 3; color: Theme.brand500 }
                        }
                    }
                }
                Text {
                    text: "尚未构建 · 每段完成即写入磁盘"
                    color: Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                }
            }

            AppCard {
                Layout.fillWidth: true
                Layout.fillHeight: true
                title: "缓存管理"
                hint: "下载包优先，本地构建包独立管理"
                tag: "总计 246 个包"

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 16
                    Repeater {
                        model: ["下载缓存 6", "本地缓存 240", "预扫描缓存 7"]
                        Text {
                            text: modelData
                            color: index === 0 ? Theme.brand700 : Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 11
                            font.weight: index === 0 ? Font.DemiBold : Font.Normal
                        }
                    }
                }
                Rectangle {
                    Layout.fillWidth: true; Layout.fillHeight: true
                    radius: 8; color: Theme.surface2; border.width: 1; border.color: Theme.line
                    Text {
                        anchors.centerIn: parent
                        text: "下载缓存列表 · 范围 / 大小 / 时间 / 状态\n（QML 表格模型将在 M3 接入）"
                        horizontalAlignment: Text.AlignHCenter
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                }
            }
        }
    }
}
