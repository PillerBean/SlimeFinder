import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: page

    property int section: 0

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.pageMargin
        spacing: 12

        ColumnLayout {
            spacing: 2
            Text {
                text: "设置"
                color: Theme.ink
                font.family: Theme.fontFamily
                font.pixelSize: 21
                font.weight: Font.DemiBold
            }
            Text {
                text: "常用设置优先展示；修改后自动生效，无需点“应用”。"
                color: Theme.muted
                font.family: Theme.fontFamily
                font.pixelSize: 11
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 10

            AppCard {
                Layout.preferredWidth: 210
                Layout.fillHeight: true
                title: "设置分类"

                Repeater {
                    model: ["通用", "搜索", "缓存", "日志", "高级"]
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 30
                        radius: 7
                        color: index === page.section ? Theme.brand50 : "transparent"
                        Text {
                            anchors.left: parent.left
                            anchors.leftMargin: 9
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData
                            color: index === page.section ? Theme.brand700 : Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 12
                            font.weight: index === page.section ? Font.DemiBold : Font.Normal
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: page.section = index
                        }
                    }
                }
                Item { Layout.fillHeight: true }
            }

            AppCard {
                Layout.fillWidth: true
                Layout.fillHeight: true
                title: ["界面行为", "搜索默认值", "缓存", "日志", "高级"][page.section]
                hint: "改动自动保存"

                Repeater {
                    model: page.section === 0 ? ["滚轮调整数值", "界面语言", "全屏方式", "记住窗口大小", "需要重启的设置自动重启"] :
                           page.section === 1 ? ["默认线程数", "默认目标数量", "默认范围预设", "默认启用 GPU 加速", "图案 GPU 流式匹配"] :
                           page.section === 2 ? ["启动时自动加载缓存", "缓存目录", "缓存容量上限", "预扫描缓存上限", "清空所有缓存"] :
                           page.section === 3 ? ["启动时启用日志", "日志级别", "日志子目录", "保留天数", "日志自动滚动"] :
                           ["内存上限", "更新提醒天数", "崩溃转储", "调试模式", "自动耗时拟合"]
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 42
                        spacing: 10
                        Text {
                            text: modelData
                            color: Theme.ink2
                            font.family: Theme.fontFamily
                            font.pixelSize: 12
                            Layout.fillWidth: true
                        }
                        Rectangle {
                            width: 32; height: 18; radius: 9
                            color: index % 2 === 0 ? Theme.brand600 : Theme.lineStrong
                            Rectangle {
                                width: 14; height: 14; radius: 7; color: "#FFFFFF"
                                x: index % 2 === 0 ? 16 : 2; y: 2
                                Behavior on x { NumberAnimation { duration: Theme.motionFast } }
                            }
                        }
                    }
                }
                Item { Layout.fillHeight: true }
            }
        }
    }
}
