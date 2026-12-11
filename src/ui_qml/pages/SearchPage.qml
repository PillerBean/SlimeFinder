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
        onWheel: wheel.accepted = false
    }

    property int activeResultIndex: -1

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

                Behavior on contentY { SmoothedAnimation { velocity: 1400 } }

                WheelHandler {
                    onWheel: (event) => {
                        const maxY = Math.max(0, configFlick.contentHeight - configFlick.height)
                        configFlick.contentY = Math.max(0, Math.min(maxY,
                            configFlick.contentY - event.angleDelta.y * 0.55))
                        event.accepted = true
                    }
                }

                ColumnLayout {
                    id: configColumn
                    width: parent.width
                    spacing: 10

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 244
                    title: "搜索设置"
                    tag: backend.platform === 0 ? "Java" : "基岩"
                    hint: "平台、版本与种子"

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 7
                        Rectangle {
                            width: 7; height: 7; radius: 4
                            color: backend.gpuProbing ? Theme.muted
                                   : (backend.gpuEnabled && backend.gpuAvailable ? Theme.brand500
                                      : (backend.gpuEnabled ? Theme.amber : Theme.faint))
                        }
                        Text {
                            text: backend.gpuProbing ? "GPU 检测中…"
                                  : (!backend.gpuEnabled ? "GPU 已关闭 · 使用 CPU"
                                     : (backend.gpuAvailable ? "GPU 已启用" : "GPU 不可用 · 使用 CPU"))
                            color: backend.gpuEnabled && !backend.gpuAvailable ? Theme.amber : Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                            font.weight: Font.DemiBold
                        }
                        Text {
                            visible: backend.gpuEnabled && backend.gpuAvailable && backend.gpuDevice.length > 0
                            text: backend.gpuDevice
                            color: Theme.faint
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                        }
                    }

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

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        SegmentedControl {
                            Layout.fillWidth: true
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
                }

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 124
                    visible: backend.searchMode === 0
                    title: "希望出现的图案"
                    tag: backend.patternRows + " × " + backend.patternCols
                    hint: "有效格 " + page.activeCells()

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: "编辑图案"
                            primary: true
                            small: true
                            onClicked: patternEditor.opened = true
                        }
                        Item { Layout.fillWidth: true }
                        AppButton {
                            text: "清空"
                            small: true
                            ghost: true
                            onClicked: backend.clearPattern()
                        }
                    }
                }

                AppCard {
                    Layout.fillWidth: true
                    visible: backend.searchMode > 0
                    title: "农场规划"
                    tag: backend.searchMode === 2 ? "多传送门 · BETA" : "单人农场"
                    hint: "先选类型，再设定范围"

                    SegmentedControl {
                        Layout.fillWidth: true
                        options: ["单人农场", "多传送门农场"]
                        currentIndex: backend.searchMode === 2 ? 1 : 0
                        onActivated: index => backend.searchMode = index === 0 ? 1 : 2
                    }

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
                    options: ["快速", "平衡", "精确"]
                    currentIndex: backend.ringScanMode
                    onActivated: function(index) { backend.ringScanMode = index }
                }
                Text {
                    text: backend.ringScanMode === 0
                          ? "快速：先找候选，适合大范围初查"
                          : (backend.ringScanMode === 1
                             ? "平衡：先粗筛再复核，兼顾速度与精度"
                             : "精确：逐项精算，最慢但结果最稳")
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
                Text {
                    text: "BETA · 多人传送门农场仍在测试，请以游戏内实际结果校验。"
                    color: Theme.amber
                    wrapMode: Text.WordWrap
                    font.family: Theme.fontFamily
                    font.pixelSize: 9
                    Layout.fillWidth: true
                }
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
                    text: "搜索方式"
                    color: Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                    Layout.fillWidth: true
                }
                AppComboBox {
                    Layout.fillWidth: true
                    model: ["全量精确", "快速全图"]
                    currentIndex: backend.multiMode
                    onActivated: function(index) { backend.multiMode = index }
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

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 300
                    title: "搜索范围"
                    hint: ""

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

            Rectangle {
                id: actionBar
                Layout.fillWidth: true
                Layout.preferredHeight: backend.running ? 84 : 48
                radius: 10
                color: backend.running ? Theme.surface
                                       : (backend.canStart ? Theme.brand700 : Theme.surface2)
                border.width: backend.running ? 1 : 0
                border.color: Theme.line
                clip: true
                Behavior on color { ColorAnimation { duration: 140 } }

                property int elapsedTicks: 0
                property bool hovered: actionMouse.containsMouse

                Connections {
                    target: backend
                    function onRunningChanged() {
                        if (backend.running) actionBar.elapsedTicks = 0
                    }
                }

                function modeLabel() {
                    if (backend.searchMode === 0) return "图案搜索"
                    if (backend.searchMode === 2) return "多人农场"
                    return ["快速", "平衡", "精确"][backend.ringScanMode] + " · 单人农场"
                }
                function runningStage() {
                    const s = backend.stage
                    if (s.length > 0 && s !== "就绪" && s !== "Ready") return s
                    if (backend.searchMode === 0) return "图案搜索中…"
                    if (backend.searchMode === 2) return "多人农场规划中…"
                    return "农场规划中…"
                }
                function clockText(sec) {
                    const s = Math.max(0, Math.floor(sec))
                    const r = s % 60
                    return Math.floor(s / 60) + ":" + (r < 10 ? "0" : "") + r
                }
                function percentText() {
                    if (hovered) return "取消"
                    if (backend.progress > 0.001) {
                        return backend.progressPercentText.length > 0
                               ? backend.progressPercentText
                               : Math.round(backend.progress * 100) + "%"
                    }
                    return "搜索中"
                }

                Timer {
                    interval: 1000
                    repeat: true
                    running: backend.running
                    onTriggered: actionBar.elapsedTicks++
                }

                MouseArea {
                    id: actionMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: (backend.running || backend.canStart) ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: {
                        if (backend.running) backend.cancel()
                        else if (backend.canStart) backend.start()
                    }
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 15
                    spacing: 10
                    visible: !backend.running
                    AppIcon { name: "search"; tone: "white"; iconSize: 19 }
                    ColumnLayout {
                        spacing: 1
                        Text {
                            text: backend.canStart ? "开始搜索" : "暂不可搜索"
                            color: backend.canStart ? "#FFFFFF" : Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }
                        Text {
                            text: backend.canStart ? actionBar.modeLabel() : "请填写种子或图案"
                            color: backend.canStart ? "#D7EBDD" : Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                        }
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        text: backend.canStart ? "就绪" : "未就绪"
                        color: backend.canStart ? "#D7EBDD" : Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                    }
                }

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 13
                    spacing: 5
                    visible: backend.running

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppIcon { name: "play"; tone: "ink"; iconSize: 13 }
                        Text {
                            text: actionBar.runningStage()
                            color: Theme.ink
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                        }
                        Text {
                            text: actionBar.percentText()
                            color: actionBar.hovered ? Theme.amber : Theme.brand700
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                        }
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        height: 5
                        radius: 3
                        color: Theme.line
                        Rectangle {
                            visible: backend.progress > 0.001
                            width: Math.max(2, parent.width * Math.max(0, Math.min(1, backend.progress)))
                            height: parent.height
                            radius: 3
                            color: Theme.brand500
                            Behavior on width { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
                        }
                        Rectangle {
                            id: indeterminate
                            visible: backend.progress <= 0.001
                            width: parent.width * 0.24
                            height: parent.height
                            radius: 3
                            color: Theme.brand500
                            x: -width
                            SequentialAnimation on x {
                                running: backend.running && backend.progress <= 0.001
                                loops: Animation.Infinite
                                NumberAnimation {
                                    from: -indeterminate.width
                                    to: indeterminate.parent ? indeterminate.parent.width : 200
                                    duration: 950
                                    easing.type: Easing.InOutQuad
                                }
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            text: "结果 " + backend.resultCount + " 个"
                            color: Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                        }
                        Text {
                            text: "已用 " + actionBar.clockText(actionBar.elapsedTicks)
                            color: Theme.faint
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                        }
                        Text {
                            visible: backend.progress > 0.001 && backend.progressEtaText.length > 0
                            text: backend.progressEtaText
                            color: Theme.faint
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                        }
                    }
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
                            AppButton { text: "适配"; ghost: true; small: true; onClicked: mapView.resetView() }
                        }
                        Item {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true

                            Rectangle {
                                anchors.fill: parent
                                color: Theme.dark ? "#1B241E" : "#F4F7F2"
                            }
                            Image {
                                id: mapImage
                                anchors.fill: parent
                                source: mapView.frameUrl
                                fillMode: Image.Stretch
                                cache: false
                                asynchronous: false
                                visible: backend.seed.trim().length > 0 && mapView.frameReady
                                smooth: false
                            }
                            MapView {
                                id: mapView
                                anchors.fill: parent
                                visible: backend.seed.trim().length > 0
                                Component.onCompleted: backend.attachMapItem(mapView)
                            }
                            Text {
                                anchors.centerIn: parent
                                visible: backend.seed.trim().length === 0
                                text: "请先填写世界种子，再显示地图"
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 11
                            }

                            RowLayout {
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                anchors.margins: 10
                                spacing: 5
                                visible: backend.seed.trim().length > 0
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
                            highlightFollowsCurrentItem: false
            currentIndex: -1
            highlightRangeMode: ListView.NoHighlightRange
                            highlightMoveDuration: 0
                            id: resultList
                            anchors.fill: parent
                            visible: backend.searchMode !== 2
                            clip: true
                            add: Transition {
                                NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 180; easing.type: Easing.OutCubic }
                            }
                            model: backend.results
                            delegate: Rectangle {
                                id: resultRow
                                width: ListView.view.width
                                height: 34
                                property bool hovered: resultHover.hovered
                                color: index === page.activeResultIndex ? Theme.amberSoft
                                       : (hovered ? Theme.surfaceHover
                                                  : (index % 2 === 0 ? Theme.surface : Theme.surface2))
                                Behavior on color { ColorAnimation { duration: 120 } }
                                HoverHandler { id: resultHover }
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

    PatternEditorOverlay {
        id: patternEditor
        anchors.fill: parent
    }

    ChatToast {
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.margins: 16
        message: backend.lastError
    }

    Component.onCompleted: {
        if (typeof initialAdvanced !== "undefined" && initialAdvanced > 0)
            advancedOverlay.opened = true
        if (typeof initialPatternEditor !== "undefined" && initialPatternEditor > 0)
            patternEditor.opened = true
    }

    Connections {
        target: backend
        function onResultsChanged() { page.activeResultIndex = -1 }
    }

    function activeCells() {
        let n = 0
        const cells = backend.patternCells
        for (let i = 0; i < cells.length; ++i) if (cells[i] !== 0) ++n
        return n
    }
}
