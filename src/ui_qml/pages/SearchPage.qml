import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: page

    function clamp(v, lo, hi) { return Math.max(lo, Math.min(hi, v)) }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.pageMargin
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 12

            ColumnLayout {
                spacing: 2
                Text {
                    text: "搜索工作台"
                    color: Theme.ink
                    font.family: Theme.fontFamily
                    font.pixelSize: 21
                    font.weight: Font.DemiBold
                }
                Text {
                    text: backend.searchMode === 0
                          ? "画出希望出现的史莱姆排列，在地图上找相同布局。"
                          : "寻找一个或多个适合挂机的农场位置。"
                    color: Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                }
            }
            Item { Layout.fillWidth: true }
            SegmentedControl {
                width: 230
                options: ["按图案寻找", "规划农场"]
                currentIndex: backend.searchMode === 0 ? 0 : 1
                onActivated: index => backend.searchMode = index
            }
            AppButton {
                text: "更多选项"
                small: true
            }
        }

        Rectangle {
            Layout.fillWidth: true
            height: 30
            visible: backend.lastError.length > 0
            radius: 8
            color: Theme.amberSoft
            border.width: 1
            border.color: Qt.rgba(Theme.amber.r, Theme.amber.g, Theme.amber.b, 0.35)
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 9
                anchors.rightMargin: 7
                Text {
                    text: "⚠ " + backend.lastError
                    color: Theme.amber
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                    Layout.fillWidth: true
                }
                Text {
                    text: "知道了"
                    color: Theme.amber
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: backend.clearError()
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 10

            ColumnLayout {
                Layout.preferredWidth: 340
                Layout.minimumWidth: 340
                Layout.maximumWidth: 340
                Layout.fillHeight: true
                spacing: 10

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 300
                    visible: backend.searchMode === 0
                    title: "希望出现的图案"
                    tag: backend.patternRows + " × " + backend.patternCols
                    hint: "有效格 " + page.activeCells()

                    Grid {
                        id: patternGrid
                        columns: backend.patternCols
                        spacing: 3
                        Repeater {
                            model: backend.patternCells
                            delegate: Rectangle {
                                property int state: modelData
                                width: 30
                                height: 30
                                radius: 4
                                color: state === 2 ? Theme.brand500 : (state === 1 ? Theme.surface : Theme.surface2)
                                border.width: 1
                                border.color: state === 2 ? Theme.brand600 : (state === 1 ? Theme.line : Theme.lineStrong)
                                Behavior on color { ColorAnimation { duration: 90 } }
                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        const next = (state + 1) % 3
                                        backend.setPatternCell(
                                            Math.floor(index / backend.patternCols),
                                            index % backend.patternCols, next)
                                    }
                                    onPressed: parent.scale = 0.92
                                    onReleased: parent.scale = 1.0
                                }
                                Behavior on scale { NumberAnimation { duration: 80 } }
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 5
                        Field { id: patternRowsField; Layout.preferredWidth: 54; text: String(backend.patternRows) }
                        Field { id: patternColsField; Layout.preferredWidth: 54; text: String(backend.patternCols) }
                        AppButton {
                            text: "应用"
                            small: true
                            onClicked: backend.setPatternSize(
                                parseInt(patternRowsField.text) || 5,
                                parseInt(patternColsField.text) || 5)
                        }
                        Item { Layout.fillWidth: true }
                        AppButton { text: "清空"; small: true; onClicked: backend.clearPattern() }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 5
                        AppButton { text: "图案方向固定"; small: true; ghost: true }
                        Item { Layout.fillWidth: true }
                        Text {
                            text: "左键切换 灰 / 白 / 绿"
                            color: Theme.faint
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                        }
                    }
                }

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 300
                    visible: backend.searchMode > 0
                    title: "农场规划"
                    tag: "按结果找位置"
                    hint: "先选类型，再设定范围"

                    SegmentedControl {
                        Layout.fillWidth: true
                        options: ["单人农场", "多传送门农场"]
                        currentIndex: backend.searchMode === 2 ? 1 : 0
                        onActivated: index => backend.searchMode = index === 0 ? 1 : 2
                    }
                    Text {
                        text: backend.searchMode === 1
                              ? "寻找有效面积最大的单人挂机区域。"
                              : "同时规划多个农场与传送门；搜索中心与半区在更多选项中设置。"
                        color: Theme.muted
                        wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                        Layout.fillWidth: true
                    }
                    Item { Layout.fillHeight: true }
                }

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 300
                    title: "搜索范围"
                    hint: "与缓存构建同步"

                    Field {
                        id: radiusField
                        label: "范围大小"
                        unit: "区块"
                        text: String(backend.radius)
                        onTextChanged: {
                            const v = parseInt(text)
                            if (!isNaN(v) && v !== backend.radius) backend.radius = v
                        }
                        Connections {
                            target: backend
                            function onRadiusChanged() {
                                if (radiusField.text !== String(backend.radius))
                                    radiusField.text = backend.radius
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 5
                        Repeater {
                            model: ["附近", "局部", "全局", "世界"]
                            Rectangle {
                                Layout.fillWidth: true
                                height: 24
                                radius: 12
                                color: Theme.surface2
                                border.width: 1
                                border.color: Theme.line
                                Text {
                                    anchors.centerIn: parent
                                    text: modelData
                                    color: Theme.muted
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 10
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: backend.applyPreset(index)
                                }
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Field {
                            id: startXField
                            label: "从哪附近找 X"
                            unit: "方块"
                            text: String(backend.startX)
                            onTextChanged: {
                                const v = parseInt(text)
                                if (!isNaN(v) && v !== backend.startX) backend.startX = v
                            }
                        }
                        Field {
                            id: startZField
                            label: "从哪附近找 Z"
                            unit: "方块"
                            text: String(backend.startZ)
                            onTextChanged: {
                                const v = parseInt(text)
                                if (!isNaN(v) && v !== backend.startZ) backend.startZ = v
                            }
                        }
                    }
                    Field {
                        id: targetField
                        label: "最多找几个"
                        unit: "个"
                        text: String(backend.targetCount)
                        onTextChanged: {
                            const v = parseInt(text)
                            if (!isNaN(v) && v !== backend.targetCount) backend.targetCount = v
                        }
                    }
                    Text {
                        text: "结果按距离从近到远排列；范围越大耗时越长。"
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        Layout.fillWidth: true
                    }
                }

                Item { Layout.fillHeight: true }
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: 320
                Layout.fillHeight: true
                spacing: 10

                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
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
                                text: "地图"
                                color: Theme.ink
                                font.family: Theme.fontFamily
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                            Text {
                                text: backend.platform === 1 ? "基岩版" : "Java"
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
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
                                    border.width: 1
                                    border.color: Theme.brand700
                                }
                            }
                            Repeater {
                                model: [{x: 0.28, y: 0.43}, {x: 0.60, y: 0.38}, {x: 0.74, y: 0.72}]
                                Rectangle {
                                    x: parent.width * modelData.x
                                    y: parent.height * modelData.y
                                    width: 22; height: 22; radius: 11
                                    color: Theme.amber
                                    border.width: 3
                                    border.color: Theme.surface
                                    transform: Translate { x: -11; y: -11 }
                                }
                            }
                            Text {
                                anchors.left: parent.left
                                anchors.bottom: parent.bottom
                                anchors.margins: 10
                                text: "地图交互桥接将在下一步接入"
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 226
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
                                text: "结果"
                                color: Theme.ink
                                font.family: Theme.fontFamily
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                            Text {
                                text: backend.resultCount + " 个"
                                color: Theme.brand700
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                            }
                            Item { Layout.fillWidth: true }
                            Text {
                                text: backend.resultCount > 0 ? "点击行复制 /tp 命令" : "还没有结果"
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                            }
                            AppButton {
                                text: "复制全部 /tp"
                                small: true
                                ghost: true
                                enabled: backend.resultCount > 0
                                onClicked: backend.copyAllCommands()
                            }
                        }
                        Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }
                        Item {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Text {
                                anchors.centerIn: parent
                                visible: resultList.count === 0
                                text: "填写种子并开始搜索后，结果会显示在这里。"
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 11
                            }
                        ListView {
                            id: resultList
                            anchors.fill: parent
                            clip: true
                            model: backend.results
                            delegate: Rectangle {
                                width: ListView.view.width
                                height: 34
                                color: index === 0 ? Theme.amberSoft : (index % 2 === 0 ? Theme.surface : Theme.surface2)
                                Rectangle {
                                    visible: index === 0
                                    width: 3
                                    height: parent.height
                                    color: Theme.amber
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    Text {
                                        text: index + 1
                                        color: Theme.muted
                                        font.family: Theme.fontFamily
                                        font.pixelSize: 10
                                        Layout.preferredWidth: 24
                                    }
                                    Text {
                                        text: (modelData.hasY ? modelData.x + " / " + modelData.y + " / " + modelData.z
                                                             : modelData.x + " / " + modelData.z)
                                        color: Theme.ink2
                                        font.family: Theme.fontFamily
                                        font.pixelSize: 11
                                        Layout.preferredWidth: 150
                                    }
                                    Text {
                                        text: modelData.ring ? modelData.coverage.toFixed(2) + "%" : "距离 " + modelData.distance.toFixed(0)
                                        color: Theme.muted
                                        font.family: Theme.fontFamily
                                        font.pixelSize: 10
                                        Layout.preferredWidth: 92
                                    }
                                    Item { Layout.fillWidth: true }
                                    AppButton {
                                        text: "复制 /tp"
                                        small: true
                                        ghost: true
                                        onClicked: backend.copyResultCommand(index)
                                    }
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: backend.copyResultCommand(index)
                                }
                            }
                        }
                        }
                    }
                }
            }
        }
    }

    function activeCells() {
        let n = 0
        const cells = backend.patternCells
        for (let i = 0; i < cells.length; ++i) if (cells[i] !== 0) ++n
        return n
    }
}
