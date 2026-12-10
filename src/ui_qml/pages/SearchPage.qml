import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: page

    property int mode: 0

    RowLayout {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: Theme.pageMargin
        height: 52
        spacing: 12

        ColumnLayout {
            spacing: 2
            Text {
                text: "搜索工作台"; color: Theme.ink
                font.family: Theme.fontFamily; font.pixelSize: 21; font.weight: Font.DemiBold
            }
            Text {
                text: "设定目标、范围和图案；搜索期间可随时查看地图与结果。"
                color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 11
            }
        }
        Item { Layout.fillWidth: true }
        SegmentedControl {
            width: 214
            options: ["按图案寻找", "规划农场"]
            currentIndex: page.mode
            onActivated: index => page.mode = index
        }
        AppButton { text: "更多选项"; small: true }
    }

    Item {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        anchors.leftMargin: Theme.pageMargin
        anchors.rightMargin: Theme.pageMargin
        anchors.bottomMargin: Theme.pageMargin

        Column {
            id: config
            width: 340
            anchors.left: parent.left
            anchors.top: parent.top
            spacing: 10

            AppCard {
                width: 340
                height: 236
                title: page.mode === 0 ? "希望出现的图案" : "农场规划"
                tag: "5 × 5"
                hint: page.mode === 0 ? "地图寻找相同布局" : "按结果找位置"

                Grid {
                    visible: page.mode === 0
                    columns: 5
                    spacing: 3
                    Repeater {
                        model: [0,0,1,0,0, 0,1,1,0,0, 0,0,1,1,0, 0,0,0,1,0, 0,0,0,0,0]
                        Rectangle {
                            width: 30; height: 30; radius: 4
                            color: modelData === 1 ? Theme.brand500 : Theme.surface
                            border.width: 1
                            border.color: modelData === 1 ? Theme.brand600 : Theme.line
                        }
                    }
                }

                ColumnLayout {
                    visible: page.mode === 1
                    Layout.fillWidth: true
                    spacing: 8
                    SegmentedControl {
                        Layout.fillWidth: true
                        options: ["单人农场", "多传送门农场"]
                        currentIndex: 0
                    }
                    Field { label: "覆盖优先"; text: "平衡"; Layout.fillWidth: true }
                    Text {
                        text: "会在地图中寻找有效面积最大的位置，并标出建议挂机区域。"
                        color: Theme.muted; wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily; font.pixelSize: 11
                        Layout.fillWidth: true
                    }
                }
            }

            AppCard {
                width: 340
                height: 268
                title: "搜索范围"
                hint: "与缓存构建同步"

                Field { label: "范围大小"; text: "131072"; unit: "区块" }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 5
                    Repeater {
                        model: ["附近", "局部", "全局", "世界"]
                        Rectangle {
                            Layout.fillWidth: true
                            height: 24; radius: 12
                            color: index === 2 ? Theme.brand50 : Theme.surface2
                            border.width: 1
                            border.color: index === 2 ? Theme.brand500 : Theme.line
                            Text {
                                anchors.centerIn: parent; text: modelData
                                color: index === 2 ? Theme.brand700 : Theme.muted
                                font.family: Theme.fontFamily; font.pixelSize: 10
                            }
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Field { label: "从哪附近找 X"; text: "0"; unit: "方块" }
                    Field { label: "从哪附近找 Z"; text: "0"; unit: "方块" }
                }
                Field { label: "最多找几个"; text: "50"; unit: "个" }
            }

            AppButton {
                width: 340
                text: "搜索偏好、性能与缓存  →"
                ghost: true
            }
        }

        Item {
            id: workspace
            anchors.left: config.right
            anchors.leftMargin: 10
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom

            Rectangle {
                id: mapCard
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.bottom: resultsCard.top
                anchors.bottomMargin: 10
                radius: Theme.radius
                color: Theme.surface
                border.width: 1
                border.color: Theme.line
                clip: true

                ColumnLayout {
                    anchors.fill: parent
                    spacing: 0
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.margins: 12
                        Text {
                            text: "地图"; color: Theme.ink
                            font.family: Theme.fontFamily; font.pixelSize: 13; font.weight: Font.DemiBold
                        }
                        Text {
                            text: "Java · 1.21.4"; color: Theme.muted
                            font.family: Theme.fontFamily; font.pixelSize: 10
                        }
                        Item { Layout.fillWidth: true }
                        AppButton { text: "适配"; ghost: true; small: true }
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: Theme.dark ? "#142019" : "#F1F7EC"
                        border.width: 1
                        border.color: Theme.line
                        clip: true

                        Repeater {
                            model: [
                                {x: 0.00, y: 0.08, s: 0.38, c: "#CFE3C2"},
                                {x: 0.32, y: -0.06, s: 0.36, c: "#E6E8C6"},
                                {x: 0.62, y: 0.20, s: 0.42, c: "#CFE3D5"},
                                {x: 0.12, y: 0.62, s: 0.44, c: "#E8E0C3"}
                            ]
                            Rectangle {
                                x: parent.width * modelData.x
                                y: parent.height * modelData.y
                                width: parent.width * modelData.s
                                height: parent.width * modelData.s
                                radius: width / 2
                                color: modelData.c
                                opacity: Theme.dark ? 0.14 : 0.5
                            }
                        }

                        Repeater {
                            model: [
                                {x: 0.20, y: 0.25}, {x: 0.25, y: 0.25}, {x: 0.30, y: 0.25},
                                {x: 0.25, y: 0.31}, {x: 0.33, y: 0.36},
                                {x: 0.58, y: 0.60}, {x: 0.63, y: 0.60}, {x: 0.68, y: 0.60},
                                {x: 0.63, y: 0.66}
                            ]
                            Rectangle {
                                x: parent.width * modelData.x
                                y: parent.height * modelData.y
                                width: 16; height: 16; radius: 4
                                color: Qt.rgba(Theme.brand600.r, Theme.brand600.g, Theme.brand600.b, 0.55)
                                border.width: 1; border.color: Theme.brand700
                            }
                        }

                        Repeater {
                            model: [{x: 0.28, y: 0.43}, {x: 0.60, y: 0.38}, {x: 0.74, y: 0.72}]
                            Rectangle {
                                x: parent.width * modelData.x
                                y: parent.height * modelData.y
                                width: 22; height: 22; radius: 11
                                color: Theme.amber
                                border.width: 3; border.color: Theme.surface
                                transform: Translate { x: -11; y: -11 }
                            }
                        }

                        Text {
                            anchors.left: parent.left; anchors.bottom: parent.bottom; anchors.margins: 10
                            text: "X 128, Z -256 · 平原 · 缩放 1.0×"
                            color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10
                        }
                    }
                }
            }

            Rectangle {
                id: resultsCard
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 218
                radius: Theme.radius
                color: Theme.surface
                border.width: 1
                border.color: Theme.line
                clip: true

                ColumnLayout {
                    anchors.fill: parent
                    spacing: 0
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.margins: 11
                        Text {
                            text: "结果"; color: Theme.ink
                            font.family: Theme.fontFamily; font.pixelSize: 13; font.weight: Font.DemiBold
                        }
                        Text {
                            text: "50 / 50"; color: Theme.brand700
                            font.family: Theme.fontFamily; font.pixelSize: 10
                        }
                        Item { Layout.fillWidth: true }
                        Text {
                            text: "找到 50 个符合图案的位置，最近距离 1,402 格。"
                            color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10
                        }
                    }
                    Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }
                    ListView {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        model: [
                            {id: 1, x: "128, -256", d: "1,402", c: "0.842"},
                            {id: 2, x: "-512, 1024", d: "2,998", c: "0.817"},
                            {id: 3, x: "2048, 96", d: "4,113", c: "0.801"},
                            {id: 4, x: "-96, -4096", d: "6,540", c: "0.789"}
                        ]
                        delegate: Rectangle {
                            width: ListView.view.width
                            height: 34
                            color: index === 0 ? Theme.amberSoft : (index % 2 === 0 ? Theme.surface : Theme.surface2)
                            Rectangle {
                                visible: index === 0
                                width: 3; height: parent.height; color: Theme.amber
                            }
                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 10; anchors.rightMargin: 10
                                Text { text: modelData.id; color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10; Layout.preferredWidth: 20 }
                                Text { text: modelData.x; color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 11; Layout.preferredWidth: 120 }
                                Text { text: modelData.d; color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10; Layout.preferredWidth: 60 }
                                Text { text: modelData.c; color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 10; Layout.preferredWidth: 50 }
                                Item { Layout.fillWidth: true }
                                AppButton { text: "复制 /tp"; ghost: true; small: true }
                            }
                        }
                    }
                }
            }
        }
    }
}
