import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SlimeFinder
import SlimeFinder.Native

Item {
    id: page

    MouseArea {
        anchors.fill: parent
        z: -1
        onClicked: page.forceActiveFocus()
    }

    property int activeResultIndex: -1
    property var localPattern: []

    function syncPatternFromBackend() {
        const cells = backend.patternCells
        if (cells && cells.length > 0) localPattern = cells.slice()
        else localPattern = []
    }

    function clamp(v, lo, hi) { return Math.max(lo, Math.min(hi, v)) }
    function simPercent() {
        const n = parseFloat(backend.multiSimRatio)
        return isNaN(n) ? 0 : Math.max(0, Math.min(100, n))
    }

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
                onClicked: advancedOverlay.opened = true
            }
        }

        Rectangle {
            Layout.fillWidth: true
            height: 30
            visible: opacity > 0.001
            opacity: backend.lastError.length > 0 ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
            radius: 8
            color: Theme.amberSoft
            border.width: 1
            border.color: Qt.rgba(Theme.amber.r, Theme.amber.g, Theme.amber.b, 0.35)
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 9
                anchors.rightMargin: 7
                AppIcon { name: "warning"; iconSize: 13; tone: "auto" }
                Text {
                    text: backend.lastError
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
                spacing: 8

            Flickable {
                id: configFlick
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                contentHeight: configColumn.height
                flickableDirection: Flickable.VerticalFlick

                ColumnLayout {
                    id: configColumn
                    width: parent.width
                    spacing: 10

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 170
                    title: "搜索设置"
                    tag: backend.platform === 0 ? "Java" : "基岩"
                    hint: "平台、版本与种子"

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        SegmentedControl {
                            Layout.fillWidth: true
                            options: ["Java", "基岩"]
                            currentIndex: backend.platform
                            onActivated: index => backend.platform = index
                        }
                        AppComboBox {
                            Layout.preferredWidth: 116
                            model: backend.platform === 0 ? backend.javaVersions : backend.bedrockVersions
                            currentIndex: Math.max(0, (backend.platform === 0 ? backend.javaVersions : backend.bedrockVersions)
                                                       .indexOf(backend.platform === 0 ? backend.javaVersion : backend.bedrockVersion))
                            onActivated: {
                                if (backend.platform === 0) backend.javaVersion = currentText
                                else backend.bedrockVersion = currentText
                            }
                        }
                    }
                    Field {
                        id: pageSeedField
                        label: "世界种子"
                        placeholder: "填写后显示地图"
                        text: backend.seed
                        onTextChanged: {
                            if (text !== backend.seed) backend.seed = text
                        }
                        Connections {
                            target: backend
                            function onSeedChanged() {
                                if (pageSeedField.text !== backend.seed)
                                    pageSeedField.text = backend.seed
                            }
                        }
                    }
                }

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
                                property int state: index >= 0 && index < page.localPattern.length
                                                      ? page.localPattern[index] : modelData
                                width: 30
                                height: 30
                                radius: 4
                                color: state === 2 ? Theme.brand500
                                       : (state === 1 ? Theme.surface
                                                      : (Theme.dark ? "#2D3D33" : "#D5DFD2"))
                                border.width: 1
                                border.color: state === 2 ? Theme.brand600
                                              : (state === 1 ? Theme.line
                                                             : (Theme.dark ? "#43594A" : "#B9C8B7"))
                                Behavior on color { ColorAnimation { duration: 90 } }
                                MouseArea {
                                    anchors.fill: parent
                                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        const next = mouse.button === Qt.RightButton ? 0 : (state + 1) % 3
                                        const cells = page.localPattern.slice()
                                        cells[index] = next
                                        page.localPattern = cells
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
                            text: "左键 灰 → 白 → 绿 · 右键清灰"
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
                    tag: backend.searchMode === 2 ? "多传送门" : "单人农场"
                    hint: "先选类型，再设定范围"

                    SegmentedControl {
                        Layout.fillWidth: true
                        options: ["单人农场", "多传送门农场"]
                        currentIndex: backend.searchMode === 2 ? 1 : 0
                        onActivated: index => backend.searchMode = index === 0 ? 1 : 2
                    }

                    ScrollView {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        contentWidth: availableWidth
                        ScrollBar.vertical.policy: ScrollBar.AsNeeded
                        ColumnLayout {
                            width: parent.width
                            spacing: 8

                    ColumnLayout {
                        visible: backend.searchMode === 1
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            text: "搜索精度"
                            color: Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            Layout.fillWidth: true
                        }
                        SegmentedControl {
                            Layout.fillWidth: true
                            options: ["快速预览", "K3 折中", "精确逐区块"]
                            currentIndex: backend.ringScanMode
                            onActivated: backend.ringScanMode = index
                        }
                        Text {
                            text: backend.ringScanMode === 0
                                  ? "快速预览：先大范围粗扫，适合先找候选"
                                  : (backend.ringScanMode === 1
                                     ? "K3 折中：按步长抽样，速度和精度平衡"
                                     : "精确逐区块：逐格精算，最慢但结果最稳")
                            color: Theme.faint
                            wrapMode: Text.WordWrap
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                            Layout.fillWidth: true
                            Layout.preferredHeight: 26
                            verticalAlignment: Text.AlignTop
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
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
                            spacing: 8
                            visible: backend.platform === 1
                            Text {
                                text: "基岩模拟距离"; color: Theme.ink2
                                font.family: Theme.fontFamily; font.pixelSize: 11
                                Layout.fillWidth: true
                            }
                            Field {
                                width: 82
                                text: String(backend.bedrockSimDistance)
                                onEditingFinished: backend.setBedrockSimDistance(parseInt(text) || 8)
                            }
                            Text {
                                text: "区块"; color: Theme.faint
                                font.family: Theme.fontFamily; font.pixelSize: 10
                            }
                        }
                        Text {
                            text: "寻找有效面积最大的单人挂机区域；结果会标出建议挂机点与 Y 高度。"
                            color: Theme.muted; wrapMode: Text.WordWrap
                            font.family: Theme.fontFamily; font.pixelSize: 11
                            Layout.fillWidth: true
                        }
                    }

                    ColumnLayout {
                        visible: backend.searchMode === 2
                        Layout.fillWidth: true
                        spacing: 8
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Field {
                                label: "搜索中心 X"; unit: "区块"
                                text: String(backend.multiCenterX)
                                onEditingFinished: backend.setMultiCenterX(parseInt(text) || 0)
                            }
                            Field {
                                label: "搜索中心 Z"; unit: "区块"
                                text: String(backend.multiCenterZ)
                                onEditingFinished: backend.setMultiCenterZ(parseInt(text) || 0)
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Field {
                                label: "搜索半区"; unit: "区块"
                                text: String(backend.multiSearchHalf)
                                onEditingFinished: backend.setMultiSearchHalf(parseInt(text) || 128)
                            }
                            Field {
                                label: "收集半区"; unit: "地狱格"
                                text: String(backend.multiScatterHalf)
                                onEditingFinished: backend.setMultiScatterHalf(parseInt(text) || 64)
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Field {
                                label: "传送门数量"; unit: "个"
                                text: String(backend.multiPortalCount)
                                onEditingFinished: backend.setMultiPortalCount(parseInt(text) || 4)
                            }
                            Field {
                                label: "时间预算"; unit: "小时"
                                text: backend.multiTimeHours.toFixed(2)
                                onEditingFinished: backend.setMultiTimeHours(parseFloat(text) || 0.5)
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Text {
                                text: "无限时间"; color: Theme.ink2
                                font.family: Theme.fontFamily; font.pixelSize: 11
                                Layout.fillWidth: true
                            }
                            AppSwitch {
                                checked: backend.multiInfiniteTime
                                onToggled: backend.setMultiInfiniteTime(checked)
                            }
                        }
                        Text {
                            text: "算法模式"
                            color: Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            Layout.fillWidth: true
                        }
                        AppComboBox {
                            Layout.fillWidth: true
                            model: ["全量精确", "快速全图"]
                            currentIndex: backend.multiMode
                            onActivated: backend.multiMode = index
                        }
                        Text {
                            text: "同时规划多个农场与传送门；结果会给出窗口、传送门、假人坐标和建议挂机层。"
                            color: Theme.muted; wrapMode: Text.WordWrap
                            font.family: Theme.fontFamily; font.pixelSize: 11
                            Layout.fillWidth: true
                        }
                        Text {
                            text: backend.multiEstimate
                            color: Theme.muted; wrapMode: Text.WordWrap
                            font.family: Theme.fontFamily; font.pixelSize: 10
                            Layout.fillWidth: true
                        }
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 152
                            radius: 9
                            color: Theme.surface2
                            border.width: 1
                            border.color: Theme.line
                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: 9
                                spacing: 4
                                RowLayout {
                                    Layout.fillWidth: true
                                    Text {
                                        text: "预计上限（估算）"; color: Theme.ink2
                                        font.family: Theme.fontFamily; font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                        Layout.fillWidth: true
                                    }
                                    Text {
                                        text: "未标定"; color: Theme.faint
                                        font.family: Theme.fontFamily; font.pixelSize: 9
                                    }
                                    Field {
                                        width: 62
                                        text: backend.multiSimQ.toFixed(2)
                                        onEditingFinished: backend.setMultiSimQ(parseFloat(text) || 5.0)
                                    }
                                    Text {
                                        text: "% q"; color: Theme.faint
                                        font.family: Theme.fontFamily; font.pixelSize: 9
                                    }
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    Text {
                                        text: "上界"; color: Theme.muted
                                        font.family: Theme.fontFamily; font.pixelSize: 9
                                        Layout.fillWidth: true
                                    }
                                    Text {
                                        text: backend.multiSimUpper.length > 0 ? backend.multiSimUpper : "—"
                                        color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 11
                                    }
                                }
                                Rectangle {
                                    Layout.fillWidth: true
                                    height: 5
                                    radius: 3
                                    color: Theme.line
                                    Rectangle {
                                        width: parent.width * page.simPercent() / 100
                                        height: parent.height
                                        radius: 3
                                        color: Theme.brand500
                                    }
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    Text {
                                        text: "当前 / 上界 " + (backend.multiSimRatio.length > 0 ? backend.multiSimRatio : "—")
                                        color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 9
                                        Layout.fillWidth: true
                                    }
                                    Text {
                                        text: backend.multiSimGap
                                        color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 9
                                    }
                                }
                                Text {
                                    text: backend.multiSimPrevious
                                    color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 9
                                    Layout.fillWidth: true
                                }
                                Text {
                                    visible: backend.multiSimWarning.length > 0
                                    text: backend.multiSimWarning
                                    color: Theme.amber; wrapMode: Text.WordWrap
                                    font.family: Theme.fontFamily; font.pixelSize: 9
                                    Layout.fillWidth: true
                                }
                            }
                        }
                    }
                        }
                    }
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

                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                AppButton {
                    Layout.fillWidth: true
                    text: backend.running ? "搜索中…" : "开始搜索"
                    primary: true
                    busy: backend.running
                    enabled: !backend.running
                    onClicked: backend.start()
                }
                AppButton {
                    text: "取消"
                    enabled: backend.running
                    onClicked: backend.cancel()
                }
            }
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
                        Item {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true

                            Rectangle {
                                anchors.fill: parent
                                color: Theme.dark ? "#1B241E" : "#F4F7F2"
                            }
                            MapView {
                                id: mapView
                                anchors.fill: parent
                                opacity: mapView.frameReady ? 1 : 0
                                Behavior on opacity { NumberAnimation { duration: 140; easing.type: Easing.OutCubic } }
                                Component.onCompleted: backend.attachMapItem(mapView)
                            }

                            RowLayout {
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                anchors.margins: 10
                                spacing: 5
                                AppButton { iconName: "minus"; small: true; onClicked: mapView.zoomOut() }
                                AppButton { iconName: "plus"; small: true; onClicked: mapView.zoomIn() }
                                AppButton { iconName: "fit"; small: true; onClicked: mapView.resetView() }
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
                                visible: resultList.count === 0 && backend.searchMode !== 2
                                text: "填写种子并开始搜索后，结果会显示在这里。"
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 11
                            }
                        TextArea {
                            anchors.fill: parent
                            anchors.margins: 8
                            visible: backend.searchMode === 2
                            readOnly: true
                            text: backend.resultReport.length > 0 ? backend.resultReport : "多人农场方案会显示在这里。"
                            color: Theme.muted
                            selectionColor: Theme.brand100
                            wrapMode: TextArea.WrapAnywhere
                            font.family: "Consolas"
                            font.pixelSize: 10
                            background: null
                        }
                        ListView {
                            id: resultList
                            anchors.fill: parent
                            visible: backend.searchMode !== 2
                            clip: true
                            add: Transition {
                                NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 180; easing.type: Easing.OutCubic }
                            }
                            model: backend.results
                            delegate: Rectangle {
                                width: ListView.view.width
                                height: 34
                                color: index === page.activeResultIndex ? Theme.amberSoft : (index % 2 === 0 ? Theme.surface : Theme.surface2)
                                Rectangle {
                                    visible: index === page.activeResultIndex
                                    width: 3
                                    height: parent.height
                                    color: Theme.amber
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    z: 2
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
                                        z: 2
                                        onClicked: backend.copyResultCommand(index)
                                    }
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    z: 1
                                    onClicked: {
                                        page.activeResultIndex = index
                                        backend.focusResult(index)
                                    }
                                }
                            }
                        }
                        }
                    }
                }
            }
        }
    }

    AdvancedOverlay {
        id: advancedOverlay
        anchors.fill: parent
    }

    Component.onCompleted: {
        page.syncPatternFromBackend()
        if (typeof initialAdvanced !== "undefined" && initialAdvanced > 0)
            advancedOverlay.opened = true
    }

    Connections {
        target: backend
        function onResultsChanged() { page.activeResultIndex = -1 }
        function onPatternChanged() { page.syncPatternFromBackend() }
    }

    function activeCells() {
        let n = 0
        const cells = backend.patternCells
        for (let i = 0; i < cells.length; ++i) if (cells[i] !== 0) ++n
        return n
    }
}
