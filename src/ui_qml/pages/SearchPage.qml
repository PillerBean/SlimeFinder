import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs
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
    property bool qaMultiPreviewDone: false
    // v3.18.5：结构化多人结果（随 multiResultChanged 与语言切换刷新）。
    property var multiPlansData: {
        backend.languageRevision
        return backend.multiPlans
    }
    property var multiMetaData: {
        backend.languageRevision
        return backend.multiResultMeta
    }

    function trf(source, arg1, arg2, arg3) {
        let s = backend.tr(source, backend.languageRevision)
        s = s.split("%1").join(String(arg1))
        s = s.split("%2").join(String(arg2))
        s = s.split("%3").join(String(arg3))
        return s
    }

    function clamp(v, lo, hi) { return Math.max(lo, Math.min(hi, v)) }
    function simPercent() {
        const n = Number(backend.multiSimPercent)
        return isFinite(n) ? Math.max(0, Math.min(100, n)) : 0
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
                    text: backend.tr("搜索工作台", backend.languageRevision)
                    color: Theme.ink
                    font.family: Theme.fontFamily
                    font.pixelSize: 21
                    font.weight: Font.DemiBold
                }
                Text {
                    text: backend.searchMode === 0
                          ? backend.tr("画出希望出现的史莱姆排列，在地图上找相同布局。", backend.languageRevision)
                          : backend.tr("寻找一个或多个适合挂机的农场位置。", backend.languageRevision)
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
                contentHeight: configColumn.implicitHeight
                flickableDirection: Flickable.VerticalFlick

                Behavior on contentY { SmoothedAnimation { velocity: 1400 } }
                onContentHeightChanged: contentY = Math.max(0, Math.min(contentY, Math.max(0, contentHeight - height)))
                onHeightChanged: contentY = Math.max(0, Math.min(contentY, Math.max(0, contentHeight - height)))

                ScrollBar.vertical: ScrollBar {
                    id: configScrollBar
                    policy: ScrollBar.AsNeeded
                    width: 8
                    contentItem: Rectangle {
                        implicitWidth: 5
                        radius: 3
                        color: Theme.lineStrong
                    }
                }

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
                    // 以 Flickable 视口宽度约束内容；用 parent.width 会在长英文文案下
                    // 被内容 implicitWidth 撑宽，导致卡片右侧被裁剪/文字溢出。
                    width: configFlick.width
                    spacing: 10

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 300 + (backend.platform === 0 && backend.worldGenIndex === 2 ? 72 : 0)
                    title: backend.tr("搜索设置", backend.languageRevision)
                    tag: backend.platform === 0 ? "Java" : backend.tr("基岩", backend.languageRevision)
                    hint: backend.tr("平台、版本与种子", backend.languageRevision)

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
                            text: backend.gpuProbing ? backend.tr("GPU 检测中…", backend.languageRevision)
                                  : (!backend.gpuEnabled ? backend.tr("GPU 已关闭 · 使用 CPU", backend.languageRevision)
                                     : (backend.gpuAvailable ? backend.tr("GPU 已启用", backend.languageRevision) : backend.tr("GPU 不可用 · 使用 CPU", backend.languageRevision)))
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
                            options: ["Java", backend.tr("基岩", backend.languageRevision)]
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
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            text: backend.tr("世界类型", backend.languageRevision)
                            color: Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                        }
                        AppComboBox {
                            id: worldGenCombo
                            Layout.preferredWidth: 160
                            enabled: backend.platform === 0 && !backend.running
                            model: backend.worldGenChoices
                            currentIndex: backend.worldGenIndex
                            onActivated: backend.worldGenIndex = currentIndex
                        }
                        Text {
                            Layout.fillWidth: true
                            text: backend.platform === 1
                                  ? backend.tr("仅 Java 可用；基岩版固定默认", backend.languageRevision)
                                  : (backend.worldGenIndex === 2
                                     ? backend.tr("单一群系：全主世界固定一个群系（1.13+）", backend.languageRevision)
                                     : (backend.worldGenIndex === 1
                                        ? backend.tr("群系巨大化：Large Biomes 群系布局", backend.languageRevision)
                                        : backend.tr("默认/巨大化：群系同默认，巨大化只改地形", backend.languageRevision)))
                            color: Theme.faint
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                            elide: Text.ElideRight
                        }
                    }
                    RowLayout {
                        visible: backend.platform === 0 && backend.worldGenIndex === 2
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            text: backend.tr("固定群系", backend.languageRevision)
                            color: Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                        }
                        AppComboBox {
                            id: singleBiomeCombo
                            Layout.fillWidth: true
                            enabled: backend.platform === 0 && !backend.running
                            model: backend.singleBiomeLabels
                            currentIndex: backend.singleBiomeIndex
                            onActivated: backend.singleBiomeIndex = currentIndex
                        }
                    }
                    Text {
                        visible: backend.platform === 0 && backend.worldGenIndex === 2
                        Layout.fillWidth: true
                        text: backend.singleBiomeInfo
                        color: backend.singleBiomeZeroWeight ? Theme.amber : Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: backend.singleBiomeZeroWeight ? Font.DemiBold : Font.Normal
                        wrapMode: Text.WordWrap
                    }
                    Field {
                        id: pageSeedField
                        label: backend.tr("世界种子", backend.languageRevision)
                        placeholder: backend.tr("填写后显示地图", backend.languageRevision)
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
                            options: [backend.tr("按图案寻找", backend.languageRevision), backend.tr("规划农场", backend.languageRevision)]
                            currentIndex: backend.searchMode === 0 ? 0 : 1
                            onActivated: index => backend.searchMode = index
                        }
                        AppButton {
                            text: backend.tr("更多选项", backend.languageRevision)
                            small: true
                            onClicked: advancedOverlay.opened = true
                        }
                    }
                }

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 124
                    visible: backend.searchMode === 0
                    title: backend.tr("希望出现的图案", backend.languageRevision)
                    tag: backend.patternRows + " × " + backend.patternCols
                    hint: backend.tr("有效格 ", backend.languageRevision) + page.activeCells()

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppButton {
                            text: backend.tr("编辑图案", backend.languageRevision)
                            primary: true
                            small: true
                            onClicked: patternEditor.opened = true
                        }
                        Item { Layout.fillWidth: true }
                        AppButton {
                            text: backend.tr("清空", backend.languageRevision)
                            small: true
                            ghost: true
                            onClicked: backend.clearPattern()
                        }
                    }
                }

                AppCard {
                    Layout.fillWidth: true
                    visible: backend.searchMode > 0
                    title: backend.tr("农场规划", backend.languageRevision)
                    tag: backend.searchMode === 2 ? backend.tr("多传送门", backend.languageRevision) : backend.tr("单人农场", backend.languageRevision)
                    hint: backend.tr("先选类型，再设定范围", backend.languageRevision)

                    SegmentedControl {
                        Layout.fillWidth: true
                        options: [backend.tr("单人农场", backend.languageRevision), backend.tr("多传送门农场", backend.languageRevision)]
                        currentIndex: backend.searchMode === 2 ? 1 : 0
                        onActivated: index => backend.searchMode = index === 0 ? 1 : 2
                    }

            ColumnLayout {
                visible: backend.searchMode === 1
                Layout.fillWidth: true
                spacing: 8
                Text {
                    text: backend.tr("搜索精度", backend.languageRevision)
                    color: Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                    Layout.fillWidth: true
                }
                SegmentedControl {
                    Layout.fillWidth: true
                    options: [backend.tr("快速", backend.languageRevision), backend.tr("平衡", backend.languageRevision), backend.tr("精确", backend.languageRevision)]
                    currentIndex: backend.ringScanMode
                    onActivated: function(index) { backend.ringScanMode = index }
                }
                Text {
                    text: backend.ringScanMode === 0
                          ? backend.tr("快速：先找候选，适合大范围初查", backend.languageRevision)
                          : (backend.ringScanMode === 1
                             ? backend.tr("平衡：先粗筛再复核，兼顾速度与精度", backend.languageRevision)
                             : backend.tr("精确：逐项精算，最慢但结果最稳", backend.languageRevision))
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
                        text: backend.tr("基岩模拟距离", backend.languageRevision); color: Theme.ink2
                        font.family: Theme.fontFamily; font.pixelSize: 11
                        Layout.fillWidth: true
                    }
                    Field {
                        width: 82
                        text: String(backend.bedrockSimDistance)
                        onEditingFinished: backend.setBedrockSimDistance(parseInt(text) || 8)
                    }
                    Text {
                        text: backend.tr("区块", backend.languageRevision); color: Theme.faint
                        font.family: Theme.fontFamily; font.pixelSize: 10
                    }
                }
                Text {
                    text: backend.tr("寻找有效面积最大的单人挂机区域；结果会标出建议挂机点与 Y 高度。", backend.languageRevision)
                    color: Theme.muted; wrapMode: Text.WordWrap
                    font.family: Theme.fontFamily; font.pixelSize: 11
                    Layout.fillWidth: true
                }
                Text {
                    visible: backend.platform === 1
                    text: backend.tr("基岩版 1.18+ 采用「棋盘多层式」：16 层平台（Y -64,-60,…,-4），每层平台上方 1 格按世界坐标 (x+z) 偶棋盘铺单格地狱门；最高门 Y=-3≤Y0；1.18 前保留旧版多层模型。挂机点按最终多层平均效率综合计算。", backend.languageRevision)
                    color: Theme.faint; wrapMode: Text.WordWrap
                    font.family: Theme.fontFamily; font.pixelSize: 9
                    Layout.fillWidth: true
                }
            }

            ColumnLayout {
                visible: backend.searchMode === 2
                Layout.fillWidth: true
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    text: backend.tr("同时规划多个农场与传送门；结果按并列最优方案输出，包含窗口、传送门与假人坐标。", backend.languageRevision)
                    color: Theme.muted
                    wrapMode: Text.WordWrap
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                }
                Text {
                    Layout.fillWidth: true
                    text: backend.tr("仅支持 Java 1.18+；每个方案会给出完整覆盖的假人挂机点。", backend.languageRevision)
                    color: Theme.faint
                    wrapMode: Text.WordWrap
                    font.family: Theme.fontFamily
                    font.pixelSize: 9
                }
            }

                }

                // ---- v3.18.5 多人农场：独立范围卡（隐藏下方单人通用范围卡） ----
                AppCard {
                    visible: backend.searchMode === 2
                    Layout.fillWidth: true
                    title: backend.tr("搜索范围", backend.languageRevision)
                    tag: backend.tr("多传送门", backend.languageRevision)
                    hint: backend.tr("中心与半径", backend.languageRevision)

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Field {
                            id: multiCenterXField
                            label: backend.tr("搜索中心 X", backend.languageRevision)
                            unit: backend.tr("区块", backend.languageRevision)
                            text: String(backend.multiCenterX)
                            onEditingFinished: backend.setMultiCenterX(parseInt(text) || 0)
                        }
                        Field {
                            id: multiCenterZField
                            label: backend.tr("搜索中心 Z", backend.languageRevision)
                            unit: backend.tr("区块", backend.languageRevision)
                            text: String(backend.multiCenterZ)
                            onEditingFinished: backend.setMultiCenterZ(parseInt(text) || 0)
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: page.trf("搜索中心的主世界方块坐标：(%1, %2)。",
                                       backend.multiCenterX * 16, backend.multiCenterZ * 16)
                        color: Theme.faint
                        wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Field {
                            id: multiSearchHalfField
                            label: backend.tr("搜索半径", backend.languageRevision)
                            unit: backend.tr("区块", backend.languageRevision)
                            text: String(backend.multiSearchHalf)
                            onEditingFinished: backend.setMultiSearchHalf(parseInt(text) || 128)
                        }
                        Field {
                            id: multiScatterHalfField
                            label: backend.tr("收集半径", backend.languageRevision)
                            unit: backend.tr("地狱格", backend.languageRevision)
                            text: String(backend.multiScatterHalf)
                            onEditingFinished: backend.setMultiScatterHalf(parseInt(text) || 64)
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: page.trf("搜索半径 %1 区块 = %2 方块；覆盖中心 ±%1 区块，总范围 %3×%3 方块。",
                                       backend.multiSearchHalf, backend.multiSearchHalf * 16,
                                       backend.multiSearchHalf * 32)
                        color: Theme.muted
                        wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                    }
                    Text {
                        Layout.fillWidth: true
                        text: page.trf("收集半径 %1 地狱格 = %2 主世界方块；不得超过搜索半径（%3 方块）。",
                                       backend.multiScatterHalf, backend.multiScatterHalf * 8,
                                       backend.multiSearchHalf * 16)
                        color: Theme.muted
                        wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                    }
                    Connections {
                        target: backend
                        function onMultiChanged() {
                            if (multiCenterXField.text !== String(backend.multiCenterX))
                                multiCenterXField.text = String(backend.multiCenterX)
                            if (multiCenterZField.text !== String(backend.multiCenterZ))
                                multiCenterZField.text = String(backend.multiCenterZ)
                            if (multiSearchHalfField.text !== String(backend.multiSearchHalf))
                                multiSearchHalfField.text = String(backend.multiSearchHalf)
                            if (multiScatterHalfField.text !== String(backend.multiScatterHalf))
                                multiScatterHalfField.text = String(backend.multiScatterHalf)
                        }
                    }
                }

                // ---- v3.18.5 多人农场：传送门数量与时间预算 ----
                AppCard {
                    visible: backend.searchMode === 2
                    Layout.fillWidth: true
                    title: backend.tr("传送门与时间预算", backend.languageRevision)
                    tag: backend.tr("多传送门", backend.languageRevision)
                    hint: backend.tr("数量与时限", backend.languageRevision)

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Field {
                            id: multiPortalCountField
                            label: backend.tr("传送门数量", backend.languageRevision)
                            unit: backend.tr("个", backend.languageRevision)
                            text: String(backend.multiPortalCount)
                            onEditingFinished: backend.setMultiPortalCount(parseInt(text) || 4)
                        }
                        Field {
                            id: multiTimeHoursField
                            label: backend.tr("时间预算", backend.languageRevision)
                            unit: backend.tr("小时", backend.languageRevision)
                            text: backend.multiTimeHours.toFixed(2)
                            onEditingFinished: backend.setMultiTimeHours(parseFloat(text) || 0.5)
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            text: backend.tr("无限时间", backend.languageRevision)
                            color: Theme.ink2
                            font.family: Theme.fontFamily
                            font.pixelSize: 11
                            Layout.fillWidth: true
                        }
                        AppSwitch {
                            checked: backend.multiInfiniteTime
                            onToggled: backend.setMultiInfiniteTime(nextChecked)
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: backend.tr("时间预算到期或手动取消时，会返回当前已知最优方案；不会丢弃已有结果。", backend.languageRevision)
                        color: Theme.faint
                        wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                    }
                    Connections {
                        target: backend
                        function onMultiChanged() {
                            if (multiPortalCountField.text !== String(backend.multiPortalCount))
                                multiPortalCountField.text = String(backend.multiPortalCount)
                            if (multiTimeHoursField.text !== backend.multiTimeHours.toFixed(2))
                                multiTimeHoursField.text = backend.multiTimeHours.toFixed(2)
                        }
                    }
                }

                // ---- v3.18.5 多人农场：搜索方式 / 预估 / 模拟上界 ----
                AppCard {
                    visible: backend.searchMode === 2
                    Layout.fillWidth: true
                    title: backend.tr("搜索方式与预估", backend.languageRevision)
                    tag: backend.tr("多传送门", backend.languageRevision)
                    hint: backend.tr("质量与耗时", backend.languageRevision)

                    Text {
                        text: backend.tr("搜索方式", backend.languageRevision)
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        Layout.fillWidth: true
                    }
                    AppComboBox {
                        Layout.fillWidth: true
                        model: [backend.tr("全量精确", backend.languageRevision), backend.tr("快速全图", backend.languageRevision)]
                        currentIndex: backend.multiMode
                        onActivated: function(index) { backend.multiMode = index }
                    }
                    Text {
                        Layout.fillWidth: true
                        text: backend.multiMode === 0
                              ? backend.tr("全量精确：逐 8 格点阵扫描全部小方形位置，质量最高；大范围可能耗时很久。", backend.languageRevision)
                              : backend.tr("快速全图：粗步长采样后细化高分区域，可完成全图范围，但不保证全局最优。", backend.languageRevision)
                        color: backend.multiMode === 1 ? Theme.amber : Theme.muted
                        wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                    }
                    Text {
                        Layout.fillWidth: true
                        text: backend.multiEstimate
                        color: Theme.muted
                        wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: multiSimColumn.implicitHeight + 18
                        radius: 9
                        color: Theme.surface2
                        border.width: 1
                        border.color: Theme.line
                        ColumnLayout {
                            id: multiSimColumn
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 9
                            spacing: 4
                            RowLayout {
                                Layout.fillWidth: true
                                Text {
                                    text: backend.tr("预计上限（估算）", backend.languageRevision)
                                    color: Theme.ink2
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 11
                                    font.weight: Font.DemiBold
                                    Layout.fillWidth: true
                                }
                                Text {
                                    text: backend.tr("未标定", backend.languageRevision)
                                    color: Theme.faint
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 9
                                }
                                Field {
                                    Layout.preferredWidth: 62
                                    Layout.maximumWidth: 62
                                    text: backend.multiSimQ.toFixed(2)
                                    onEditingFinished: backend.setMultiSimQ(parseFloat(text) || 5.0)
                                }
                                Text {
                                    text: "% q"
                                    color: Theme.faint
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 9
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                Text {
                                    text: backend.tr("上界", backend.languageRevision)
                                    color: Theme.muted
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 9
                                    Layout.fillWidth: true
                                }
                                Text {
                                    text: backend.multiSimUpper.length > 0 ? backend.multiSimUpper : "—"
                                    color: Theme.ink2
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 11
                                }
                            }
                            Rectangle {
                                id: multiSimBar
                                Layout.fillWidth: true
                                height: 5
                                radius: 3
                                color: Theme.line
                                Rectangle {
                                    width: multiSimBar.width * page.simPercent() / 100
                                    height: parent.height
                                    radius: 3
                                    color: Theme.brand500
                                    visible: page.simPercent() > 0
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                text: backend.tr("当前 / 上界 ", backend.languageRevision) +
                                      (backend.multiSimRatio.length > 0 ? backend.multiSimRatio : "—")
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 9
                            }
                            Text {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                text: backend.multiSimGap
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 9
                            }
                            Text {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                text: backend.multiSimPrevious
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 9
                            }
                            Text {
                                visible: backend.multiSimWarning.length > 0
                                text: backend.multiSimWarning
                                color: Theme.amber
                                wrapMode: Text.WordWrap
                                font.family: Theme.fontFamily
                                font.pixelSize: 9
                                Layout.fillWidth: true
                            }
                        }
                    }
                }

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 300
                    visible: backend.searchMode !== 2
                    title: backend.tr("搜索范围", backend.languageRevision)
                    hint: ""

                    Field {
                        id: radiusField
                        label: backend.tr("范围大小", backend.languageRevision)
                        unit: backend.tr("区块", backend.languageRevision)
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
                            model: [backend.tr("附近", backend.languageRevision), backend.tr("局部", backend.languageRevision), backend.tr("全局", backend.languageRevision), backend.tr("世界", backend.languageRevision)]
                            Rectangle {
                                Layout.fillWidth: true
                                height: 24
                                radius: 12
                                property bool hovered: presetHover.hovered
                                color: hovered ? Theme.surfaceHover : Theme.surface2
                                border.width: 1
                                border.color: hovered ? Theme.brand500 : Theme.line
                                scale: hovered ? 1.04 : 1.0
                                Behavior on color { ColorAnimation { duration: Theme.motionFast } }
                                Behavior on border.color { ColorAnimation { duration: Theme.motionFast } }
                                Behavior on scale { NumberAnimation { duration: Theme.motionFast; easing.type: Easing.OutCubic } }
                                HoverHandler { id: presetHover; cursorShape: Qt.PointingHandCursor }
                                Text {
                                    anchors.centerIn: parent
                                    text: modelData
                                    color: hovered ? Theme.brand700 : Theme.muted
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
                            label: backend.tr("从哪附近找 X", backend.languageRevision)
                            unit: backend.tr("方块", backend.languageRevision)
                            text: String(backend.startX)
                            onTextChanged: {
                                const v = parseInt(text)
                                if (!isNaN(v) && v !== backend.startX) backend.startX = v
                            }
                        }
                        Field {
                            id: startZField
                            label: backend.tr("从哪附近找 Z", backend.languageRevision)
                            unit: backend.tr("方块", backend.languageRevision)
                            text: String(backend.startZ)
                            onTextChanged: {
                                const v = parseInt(text)
                                if (!isNaN(v) && v !== backend.startZ) backend.startZ = v
                            }
                        }
                    }
                    Field {
                        id: targetField
                        label: backend.tr("最多找几个", backend.languageRevision)
                        unit: backend.tr("个", backend.languageRevision)
                        text: String(backend.targetCount)
                        onTextChanged: {
                            const v = parseInt(text)
                            if (!isNaN(v) && v !== backend.targetCount) backend.targetCount = v
                        }
                    }
                    Text {
                        text: backend.tr("结果按距离从近到远排列；范围越大耗时越长。", backend.languageRevision)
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
                visible: backend.searchMode !== 2
                spacing: 8
                Item { Layout.fillWidth: true }
                Rectangle {
                    id: timingHintChip
                    implicitWidth: timingHintRow.implicitWidth + 18
                    implicitHeight: 25
                    radius: 13
                    color: Theme.brand50
                    border.width: 1
                    border.color: Theme.dark ? "#2C4A35" : "#D4E6D6"
                    RowLayout {
                        id: timingHintRow
                        anchors.centerIn: parent
                        spacing: 5
                        AppIcon { name: "info"; iconSize: 12; tone: "auto" }
                        Text {
                            text: backend.tr("耗时预测", backend.languageRevision)
                            color: Theme.brand700
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            timingPopup.timingData = backend.timingPreview()
                            timingPopup.open()
                        }
                    }
                }
            }

            Rectangle {
                id: actionBar
                Layout.fillWidth: true
                Layout.preferredHeight: 50
                radius: 10
                clip: true
                color: {
                    if (backend.searchRunning) return Theme.dark ? "#173F29" : "#245138"
                    if (empty) return Theme.dark ? "#7A241D" : "#A9342B"
                    if (backend.canStart) return Theme.brand700
                    return Theme.surface2
                }
                border.width: backend.canStart || backend.searchRunning || empty ? 0 : 1
                border.color: Theme.line
                Behavior on color {
                    enabled: backend.searchRunning || actionBar.empty || backend.canStart
                    ColorAnimation { duration: 240 }
                }

                property bool empty: false
                property bool cancelledLastSearch: false
                property bool cancelRequested: false
                property bool hadSearch: false
                property int elapsedTicks: 0
                property bool hovered: actionMouse.containsMouse
                property bool progressStalled: false
                property real lastProgress: -1
                property int progressStallTicks: 0
                property bool cacheFxActive: false
                property real cacheFxStart: 0
                Component.onCompleted: {
                    if (typeof cacheFxPreview !== "undefined" && cacheFxPreview) {
                        actionBar.cacheFxStart = Date.now()
                        actionBar.cacheFxActive = true
                        cacheFxEndTimer.restart()
                        cacheFxPaintTimer.start()
                    }
                }

                function playCacheFx() {
                    cacheFxStart = Date.now()
                    cacheFxActive = true
                    cacheFxEndTimer.restart()
                    cacheFxPaintTimer.start()
                }
                function stopCacheFx() {
                    cacheFxActive = false
                    cacheFxPaintTimer.stop()
                }

                function clockText(sec) {
                    const s = Math.max(0, Math.floor(sec))
                    const r = s % 60
                    return Math.floor(s / 60) + ":" + (r < 10 ? "0" : "") + r
                }
                function markEmpty() {
                    if (backend.searchRunning || !actionBar.hadSearch || actionBar.cancelledLastSearch) return
                    if (backend.searchWasCancelled) return
                    if (backend.lastError.length > 0) return
                    if (backend.resultCount !== 0) return
                    // 多人农场完成时结果在 resultReport 中，结果列表本身可能为 0；
                    // 已有计划报告就不算“没有找到结果”。
                    if (backend.searchMode === 2 && backend.resultReport.length > 0) return
                    actionBar.empty = true
                }
                function clearEmptyOnConfigChange() {
                    if (backend.searchRunning || !actionBar.empty) return
                    actionBar.empty = false
                    actionBar.hadSearch = false
                    actionBar.cancelledLastSearch = false
                    actionBar.cancelRequested = false
                }

                Connections {
                    target: backend
                    function onRunningChanged() {
                        if (backend.searchRunning) {
                            actionBar.hadSearch = true
                            actionBar.empty = false
                            actionBar.cancelRequested = false
                            actionBar.cancelledLastSearch = false
                            actionBar.elapsedTicks = 0
                            actionBar.progressStalled = false
                            actionBar.lastProgress = backend.progressExact
                            actionBar.progressStallTicks = 0
                        } else if (!actionBar.cancelledLastSearch) {
                            actionBar.cancelRequested = false
                            actionBar.stopCacheFx()
                            emptyCheckTimer.restart()
                        } else {
                            actionBar.cancelRequested = false
                            actionBar.progressStalled = false
                        }
                    }
                    function onResultCountChanged() {
                        // 结果表被清空不等于“搜索完成且 0 结果”（例如切换搜索模式）。
                        // 只在 running -> false 的完成回调里检查空结果。
                        if (backend.resultCount > 0) actionBar.empty = false
                    }
                    function onResultReportChanged() {
                        if (backend.resultReport.length > 0) actionBar.empty = false
                    }
                    function onSeedChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onPatternChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onSearchModeChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onRingScanModeChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onRadiusChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onStartXChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onStartZChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onTargetCountChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onPlatformChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onJavaVersionChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onWorldGenChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onBedrockVersionChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onGpuEnabledChanged() { actionBar.clearEmptyOnConfigChange() }
                    function onSearchPrescanCacheHitChanged() {
                        if (backend.searchPrescanCacheHit) actionBar.playCacheFx()
                    }
                    function onSessionChanged() {
                        // 统一状态机是空结果/取消的最终事实来源；本地 timer 只负责动画时序。
                        if (backend.sessionPhase === "empty" && actionBar.hadSearch &&
                                !actionBar.cancelledLastSearch && !actionBar.cancelRequested) {
                            actionBar.empty = true
                        } else if (backend.sessionPhase === "idle" || backend.sessionPhase === "cancelling") {
                            actionBar.empty = false
                        }
                    }
                }

                Timer {
                    interval: 1000
                    repeat: true
                    running: backend.searchRunning
                    onTriggered: actionBar.elapsedTicks++
                }
                Timer {
                    interval: 500
                    repeat: true
                    running: backend.searchRunning
                    onTriggered: {
                        if (!backend.progressDeterminate) {
                            actionBar.progressStallTicks = 0
                            actionBar.lastProgress = backend.progressExact
                            actionBar.progressStalled = false
                            return
                        }
                        if (Math.abs(backend.progressExact - actionBar.lastProgress) > 0.00005) {
                            actionBar.lastProgress = backend.progressExact
                            actionBar.progressStallTicks = 0
                            actionBar.progressStalled = false
                        } else {
                            actionBar.progressStallTicks++
                            // 3.0s 没有变化：说明当前阶段读不到可靠百分比，切回忙碌态
                            if (actionBar.progressStallTicks >= 6) actionBar.progressStalled = true
                        }
                    }
                }
                Timer {
                    id: emptyCheckTimer
                    interval: 220
                    repeat: false
                    onTriggered: actionBar.markEmpty()
                }
                Timer {
                    id: cacheFxEndTimer
                    interval: 2100
                    repeat: false
                    onTriggered: actionBar.stopCacheFx()
                }
                Timer {
                    id: cacheFxPaintTimer
                    interval: 16
                    repeat: true
                    running: false
                    onTriggered: cacheFxCanvas.requestPaint()
                }

                MouseArea {
                    id: actionMouse
                    anchors.fill: parent
                    z: 100
                    hoverEnabled: true
                    cursorShape: (backend.searchRunning || backend.canStart) ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: {
                        if (backend.searchRunning) {
                            if (actionBar.cancelRequested) return
                            actionBar.cancelRequested = true
                            actionBar.cancelledLastSearch = true
                            backend.cancel()
                        } else if (backend.canStart) {
                            actionBar.empty = false
                            backend.start()
                        }
                    }
                }

                /* ---- cache hit relative-motion effect: fixed bolt at left, meteors move left ---- */
                Canvas {
                    id: cacheFxCanvas
                    anchors.fill: parent
                    z: 5
                    visible: actionBar.cacheFxActive
                    onPaint: {
                        var ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        var w = width, h = height
                        // 与动作条相同的圆角裁剪：所有高光、闪光、粒子拖痕都不得越过圆角。
                        var rr = Math.min(actionBar.radius, w / 2, h / 2)
                        ctx.save()
                        ctx.beginPath()
                        ctx.moveTo(rr, 0)
                        ctx.lineTo(w - rr, 0)
                        ctx.quadraticCurveTo(w, 0, w, rr)
                        ctx.lineTo(w, h - rr)
                        ctx.quadraticCurveTo(w, h, w - rr, h)
                        ctx.lineTo(rr, h)
                        ctx.quadraticCurveTo(0, h, 0, h - rr)
                        ctx.lineTo(0, rr)
                        ctx.quadraticCurveTo(0, 0, rr, 0)
                        ctx.closePath()
                        ctx.clip()
                        var bg = ctx.createLinearGradient(0, 0, w, 0)
                        bg.addColorStop(0, "rgba(15,51,31,0.97)")
                        bg.addColorStop(0.55, "rgba(24,74,44,0.95)")
                        bg.addColorStop(1, "rgba(11,38,23,0.97)")
                        ctx.fillStyle = bg
                        ctx.fillRect(0, 0, w, h)

                        var t = Math.max(0, Math.min(1.25, (Date.now() - actionBar.cacheFxStart) / 2100))
                        // moving highlight band, also drifting left with the meteor stream
                        var bx = w * (1.10 - t * 1.35)
                        var hg = ctx.createLinearGradient(bx - w * 0.34, 0, bx + w * 0.10, 0)
                        hg.addColorStop(0, "rgba(133,242,167,0)")
                        hg.addColorStop(0.55, "rgba(148,247,180,0.06)")
                        hg.addColorStop(0.82, "rgba(201,255,219,0.20)")
                        hg.addColorStop(1, "rgba(133,242,167,0)")
                        ctx.fillStyle = hg
                        ctx.fillRect(0, 0, w, h)

                        // fixed ship / bolt at far left
                        ctx.save()
                        ctx.translate(24, h / 2 - 14)
                        ctx.shadowColor = "rgba(151,246,182,0.85)"
                        ctx.shadowBlur = 14
                        ctx.beginPath()
                        ctx.moveTo(13, 0); ctx.lineTo(1, 16); ctx.lineTo(9, 16)
                        ctx.lineTo(7, 28); ctx.lineTo(21, 10); ctx.lineTo(12, 10)
                        ctx.lineTo(16, 0); ctx.closePath()
                        ctx.fillStyle = "#d7ffe4"
                        ctx.fill()
                        ctx.shadowBlur = 0
                        ctx.strokeStyle = "rgba(148,247,180,0.85)"
                        ctx.lineWidth = 1
                        ctx.stroke()
                        ctx.restore()

                        // 12 meteors (template C, doubled): heads right, trails left, all moving left
                        for (var i = 0; i < 12; ++i) {
                            var speed = 0.72 + ((i * 37) % 13) / 18.0
                            var phase = (t * speed + i / 12.0) % 1.0
                            var headX = w + 26 - phase * (w + 120)
                            var y = 7 + ((i * 53) % Math.max(1, h - 14))
                            var size = 0.9 + ((i * 17) % 4) * 0.32
                            var tail = 12 + ((i * 19) % 20)
                            var alpha = Math.min(1.0, (1.0 - phase) * 1.6 + 0.25)
                            var tg = ctx.createLinearGradient(headX - tail, 0, headX, 0)
                            tg.addColorStop(0, "rgba(164,246,188,0)")
                            tg.addColorStop(0.55, "rgba(190,255,213," + (0.20 * alpha) + ")")
                            tg.addColorStop(1, "rgba(224,255,236," + (0.85 * alpha) + ")")
                            ctx.strokeStyle = tg
                            ctx.lineWidth = Math.max(0.8, size * 0.5)
                            ctx.beginPath()
                            ctx.moveTo(headX - tail, y)
                            ctx.lineTo(headX, y)
                            ctx.stroke()
                            ctx.beginPath()
                            ctx.arc(headX, y, size, 0, Math.PI * 2)
                            ctx.fillStyle = "rgba(228,255,238," + alpha + ")"
                            ctx.shadowColor = "rgba(150,245,181,0.9)"
                            ctx.shadowBlur = 4
                            ctx.fill()
                            ctx.shadowBlur = 0
                        }
                        ctx.restore()
                    }
                }
                Text {
                    anchors.centerIn: parent
                    z: 7
                    visible: actionBar.cacheFxActive
                    text: backend.tr("缓存命中 · 正在复用候选种子", backend.languageRevision)
                    color: "#E8FFF0"
                    font.family: Theme.fontFamily
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    style: Text.Outline
                    styleColor: "#8C092315"
                }

                /* ---- determinate: background fill + centered two-decimal percent ---- */
                Item {
                    id: determinateLayer
                    anchors.fill: parent
                    visible: backend.searchRunning && backend.progressDeterminate && !backend.patternGpuActive && !actionBar.progressStalled
                    z: 1

                    Rectangle {
                        id: progressFill
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        width: parent.width * Math.max(0, Math.min(1, backend.progressExact))
                        radius: actionBar.radius
                        visible: false
                        Behavior on width { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
                    }

                    Canvas {
                        id: highlightCanvas
                        anchors.fill: parent
                        clip: true
                        visible: backend.searchRunning && backend.progressDeterminate
                                 && !backend.patternGpuActive && !actionBar.progressStalled
                        property real lineWidth: actionBar.width * 0.70
                        property real sheenStart: Date.now()
                        property color fillStart: Theme.brand700
                        property color fillEnd: Theme.brand500
                        onWidthChanged: requestPaint()
                        onHeightChanged: requestPaint()
                        onFillStartChanged: requestPaint()
                        onFillEndChanged: requestPaint()
                        onVisibleChanged: {
                            if (visible) sheenStart = Date.now()
                            requestPaint()
                        }
                        Component.onCompleted: requestPaint()
                        Connections {
                            target: progressFill
                            function onWidthChanged() { highlightCanvas.requestPaint() }
                        }
                        onPaint: {
                            var ctx = getContext("2d")
                            ctx.clearRect(0, 0, width, height)
                            var pw = progressFill.width
                            if (pw <= 0.5) return
                            var radius = Math.min(actionBar.radius, width / 2, height / 2)
                            ctx.save()
                            // 1) 先裁到按钮自身的圆角矩形：进度条起点在左圆角内，不允许顶到方角。
                            ctx.beginPath()
                            ctx.moveTo(radius, 0)
                            ctx.lineTo(width - radius, 0)
                            ctx.quadraticCurveTo(width, 0, width, radius)
                            ctx.lineTo(width, height - radius)
                            ctx.quadraticCurveTo(width, height, width - radius, height)
                            ctx.lineTo(radius, height)
                            ctx.quadraticCurveTo(0, height, 0, height - radius)
                            ctx.lineTo(0, radius)
                            ctx.quadraticCurveTo(0, 0, radius, 0)
                            ctx.closePath()
                            ctx.clip()
                            // 2) 再裁到当前进度条的圆角形状：填充与高光都只在进度条内部，
                            //    进度很窄时自动变成胶囊形；同时保留按钮圆角裁切。
                            var pr = Math.min(actionBar.radius, pw / 2, height / 2)
                            ctx.beginPath()
                            ctx.moveTo(pr, 0)
                            ctx.lineTo(pw - pr, 0)
                            ctx.quadraticCurveTo(pw, 0, pw, pr)
                            ctx.lineTo(pw, height - pr)
                            ctx.quadraticCurveTo(pw, height, pw - pr, height)
                            ctx.lineTo(pr, height)
                            ctx.quadraticCurveTo(0, height, 0, height - pr)
                            ctx.lineTo(0, pr)
                            ctx.quadraticCurveTo(0, 0, pr, 0)
                            ctx.closePath()
                            ctx.clip()

                            var fg = ctx.createLinearGradient(0, 0, width, 0)
                            fg.addColorStop(0.0, highlightCanvas.fillStart)
                            fg.addColorStop(1.0, highlightCanvas.fillEnd)
                            ctx.fillStyle = fg
                            ctx.fillRect(0, 0, pw, height)

                            // 3) 高光也只在进度条内部扫过，左侧被按钮圆角裁掉。
                            var tt = ((Date.now() - highlightCanvas.sheenStart) % 1350) / 1350.0
                            var lx = -highlightCanvas.lineWidth + tt * tt
                                     * (actionBar.width + highlightCanvas.lineWidth)
                            ctx.translate(lx, 0)
                            var g = ctx.createLinearGradient(0, 0, highlightCanvas.lineWidth, 0)
                            g.addColorStop(0.000, "rgba(255,255,255,0)")
                            g.addColorStop(0.070, "rgba(255,255,255,0.02)")
                            g.addColorStop(0.200, "rgba(255,255,255,0.05)")
                            g.addColorStop(0.330, "rgba(255,255,255,0.09)")
                            g.addColorStop(0.470, "rgba(255,255,255,0.17)")
                            g.addColorStop(0.580, "rgba(255,255,255,0.30)")
                            g.addColorStop(0.670, "rgba(255,255,255,0.55)")
                            g.addColorStop(0.740, "rgba(255,255,255,0.82)")
                            g.addColorStop(0.800, "rgba(255,255,255,0.98)")
                            g.addColorStop(0.835, "rgba(255,255,255,1)")
                            g.addColorStop(0.843, "rgba(255,255,255,1)")
                            g.addColorStop(0.845, "rgba(255,255,255,0)")
                            g.addColorStop(1.000, "rgba(255,255,255,0)")
                            ctx.fillStyle = g
                            ctx.fillRect(0, 0, highlightCanvas.lineWidth, height)
                            ctx.restore()
                        }
                    }
                    Timer {
                        interval: 16
                        repeat: true
                        running: highlightCanvas.visible
                        onTriggered: highlightCanvas.requestPaint()
                    }
                }

                Text {
                    anchors.centerIn: parent
                    z: 6
                    visible: backend.searchRunning && backend.progressDeterminate && !backend.patternGpuActive && !actionBar.progressStalled
                    text: (backend.progressExact * 100).toFixed(2) + "%"
                    color: "#FFFFFF"
                    font.family: Theme.fontFamily
                    font.pixelSize: 25
                    font.weight: Font.Light
                }

                /* ---- busy: no background highlight, only spinning icon + elapsed ---- */
                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 16
                    spacing: 10
                    visible: backend.searchRunning && (backend.patternGpuActive || !backend.progressDeterminate || actionBar.progressStalled)
                    z: 4

                    AppIcon {
                        id: busySpinner
                        name: "refresh"
                        tone: "white"
                        iconSize: 17
                        RotationAnimation on rotation {
                            from: 0
                            to: 360
                            duration: 1100
                            loops: Animation.Infinite
                            running: backend.searchRunning && (backend.patternGpuActive || !backend.progressDeterminate || actionBar.progressStalled)
                        }
                    }
                    Text {
                        text: backend.tr("正在搜索", backend.languageRevision)
                        color: "#FFFFFF"
                        font.family: Theme.fontFamily
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        text: backend.tr("已用 ", backend.languageRevision) + actionBar.clockText(actionBar.elapsedTicks)
                        color: "#D7EBDD"
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                }

                /* ---- idle / disabled / empty ---- */
                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 15
                    spacing: 10
                    visible: !backend.searchRunning
                    z: 3

                    AppIcon {
                        id: stateIcon
                        name: actionBar.empty ? "warning" : "search"
                        tone: backend.canStart || actionBar.empty ? "white" : "muted"
                        iconSize: 19
                        scale: 1
                    }
                    Text {
                        text: actionBar.empty ? backend.tr("没有找到结果", backend.languageRevision)
                              : (backend.canStart ? backend.tr("开始搜索", backend.languageRevision) : backend.tr("缺少必要信息", backend.languageRevision))
                        color: backend.canStart || actionBar.empty ? "#FFFFFF" : Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    Item { Layout.fillWidth: true }
                }

                /* ---- hover: cancel for the whole button ---- */
                Rectangle {
                    anchors.fill: parent
                    z: 8
                    radius: actionBar.radius
                    color: Theme.amber
                    opacity: backend.searchRunning && actionBar.hovered && !actionBar.cancelRequested ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: 120 } }
                    RowLayout {
                        anchors.centerIn: parent
                        spacing: 8
                        AppIcon { name: "stop"; tone: "white"; iconSize: 15 }
                        Text {
                            text: backend.tr("取消", backend.languageRevision)
                            color: "#FFFFFF"
                            font.family: Theme.fontFamily
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }
                    }
                }

                /* ---- cancel requested but engine not stopped yet ---- */
                Rectangle {
                    anchors.fill: parent
                    z: 9
                    radius: actionBar.radius
                    visible: backend.searchRunning && actionBar.cancelRequested
                    color: Theme.amber
                    RowLayout {
                        anchors.centerIn: parent
                        spacing: 9
                        AppIcon {
                            name: "refresh"
                            tone: "white"
                            iconSize: 15
                            RotationAnimation on rotation {
                                from: 0
                                to: 360
                                duration: 900
                                loops: Animation.Infinite
                                running: backend.searchRunning && actionBar.cancelRequested
                            }
                        }
                        Text {
                            text: backend.tr("正在取消中…", backend.languageRevision)
                            color: "#FFFFFF"
                            font.family: Theme.fontFamily
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }
                    }
                }

                /* ---- empty result: red flash + warning pop, cancelled path skipped ---- */
                Rectangle {
                    id: emptyFlash
                    anchors.fill: parent
                    z: 7
                    radius: actionBar.radius
                    color: "#FFF2EF"
                    opacity: 0
                    visible: opacity > 0.001
                }
                NumberAnimation {
                    id: emptyFlashAnim
                    target: emptyFlash
                    property: "opacity"
                    from: 0.58
                    to: 0
                    duration: 720
                    easing.type: Easing.OutCubic
                }
                NumberAnimation {
                    id: warningPop
                    target: stateIcon
                    property: "scale"
                    from: 0.55
                    to: 1
                    duration: 460
                    easing.type: Easing.OutBack
                }
                onEmptyChanged: {
                    if (actionBar.empty) {
                        emptyFlashAnim.restart()
                        warningPop.restart()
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
                                text: backend.tr("地图", backend.languageRevision)
                                color: Theme.ink
                                font.family: Theme.fontFamily
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                            Text {
                                text: backend.platform === 1 ? backend.tr("基岩版", backend.languageRevision) : "Java"
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                            }
                            Text {
                                visible: backend.platform === 0
                                text: "· " + backend.worldGenSummary
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                elide: Text.ElideRight
                                Layout.maximumWidth: 260
                            }
                            Item { Layout.fillWidth: true }
                            AppButton { text: backend.tr("适配", backend.languageRevision); ghost: true; small: true; onClicked: mapView.resetView() }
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
                                text: backend.tr("请先填写世界种子，再显示地图", backend.languageRevision)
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
                    Layout.preferredHeight: backend.searchMode === 2
                                             ? Math.min(430, Math.max(300, Math.round(page.height * 0.44)))
                                             : 226
                    radius: Theme.radius
                    color: Theme.surface
                    border.width: 1
                    border.color: Theme.line
                    clip: true

                    ColumnLayout {
                        anchors.fill: parent
                        visible: backend.searchMode !== 2
                        spacing: 0
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.margins: 11
                            Text {
                                text: backend.tr("结果", backend.languageRevision)
                                color: Theme.ink
                                font.family: Theme.fontFamily
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                            Text {
                                text: backend.resultCount + backend.tr(" 个", backend.languageRevision)
                                color: Theme.brand700
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                            }
                            AppButton {
                                visible: backend.resultCount > 0
                                text: backend.tr("导出投影…", backend.languageRevision)
                                small: true
                                ghost: true
                                onClicked: projectionOverlay.openFor(0)
                            }
                            Item { Layout.fillWidth: true }
                            Text {
                                text: backend.resultCount > 0 ? backend.tr("点击行复制 /tp（落点为方块中心）；百分比=可刷怪面积占比", backend.languageRevision) : backend.tr("还没有结果", backend.languageRevision)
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
                                text: backend.tr("填写种子并开始搜索后，结果会显示在这里。", backend.languageRevision)
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 11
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
                                        text: modelData.ring ? modelData.coverage.toFixed(2) + "%" : backend.tr("距离 ", backend.languageRevision) + modelData.distance.toFixed(0)
                                        color: Theme.muted
                                        font.family: Theme.fontFamily
                                        font.pixelSize: 10
                                        Layout.preferredWidth: 92
                                    }
                                    Item { Layout.fillWidth: true }
                                    AppButton {
                                        visible: modelData.platform === 0
                                        text: backend.tr("导出投影", backend.languageRevision)
                                        small: true
                                        ghost: true
                                        z: 2
                                        onClicked: projectionOverlay.openFor(index)
                                    }
                                    AppButton {
                                        text: backend.tr("复制 /tp", backend.languageRevision)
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
                                        backend.copyResultCommand(index)
                                    }
                                }
                            }
                        }
                        }
                    }
                    MultiFarmResultView {
                        id: multiResultView
                        anchors.fill: parent
                        visible: backend.searchMode === 2
                        plans: page.multiPlansData
                        meta: page.multiMetaData
                        state: page.multiMetaData.state || "idle"
                        running: backend.running
                        rawReport: backend.resultReport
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


    Popup {
        id: timingPopup
        width: 360
        height: Math.max(180, contentItem ? contentItem.implicitHeight + 26 : 180)
        padding: 13
        modal: false
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        property var timingData: ({})
        property var d: timingData

        x: {
            const p = timingHintChip.mapToItem(page, 0, 0)
            return Math.max(8, Math.min(page.width - width - 8, p.x + timingHintChip.width - width))
        }
        y: Math.max(8, page.height - height - 76)

        onOpened: timingData = backend.timingPreview()
        Component.onCompleted: {
            if (typeof timingBubblePreview !== "undefined" && timingBubblePreview)
                Qt.callLater(function() { timingPopup.timingData = backend.timingPreview(); timingPopup.open() })
        }

        background: Rectangle {
            radius: 13
            color: Theme.paper
            border.width: 1
            border.color: Theme.lineStrong
        }

        contentItem: ColumnLayout {
            spacing: 7
            implicitWidth: 330

            RowLayout {
                Layout.fillWidth: true
                Text {
                    text: backend.tr("耗时预测说明", backend.languageRevision)
                    color: Theme.ink
                    font.family: Theme.fontFamily
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    Layout.fillWidth: true
                }
                Text {
                    text: backend.tr("本机样本", backend.languageRevision)
                    color: Theme.brand700
                    font.family: Theme.fontFamily
                    font.pixelSize: 9
                }
            }

            Text {
                Layout.fillWidth: true
                visible: !backend.settings.timingFitEnabled
                text: backend.tr("自动耗时拟合已关闭，不显示预测。", backend.languageRevision)
                color: Theme.muted
                wrapMode: Text.WordWrap
                font.family: Theme.fontFamily
                font.pixelSize: 10
            }

            RowLayout {
                Layout.fillWidth: true
                visible: backend.settings.timingFitEnabled && timingPopup.d.ok === true
                spacing: 8
                Text {
                    text: timingPopup.d.ok === true ? Number(timingPopup.d.seconds).toFixed(1) + "s" : "—"
                    color: Theme.brand700
                    font.family: Theme.fontFamily
                    font.pixelSize: 22
                    font.weight: Font.DemiBold
                }
                Text {
                    text: timingPopup.d.hasInterval === true
                          ? backend.tr("区间 ", backend.languageRevision) + Number(timingPopup.d.lowSec).toFixed(1) + "–" + Number(timingPopup.d.highSec).toFixed(1) + "s"
                          : backend.tr("无区间", backend.languageRevision)
                    color: Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                    Layout.alignment: Qt.AlignBottom
                }
            }

            Text {
                Layout.fillWidth: true
                visible: backend.settings.timingFitEnabled && !(timingPopup.d.ok === true)
                text: timingPopup.d.kind === "multi"
                      ? backend.tr("多人农场搜索暂不提供耗时预测。", backend.languageRevision)
                      : backend.tr("暂无本机样本，不显示模拟耗时。完成一次搜索后会写入第一份样本。", backend.languageRevision)
                color: Theme.muted
                wrapMode: Text.WordWrap
                font.family: Theme.fontFamily
                font.pixelSize: 10
            }

            Rectangle {
                Layout.fillWidth: true
                height: 1
                color: Theme.line
                visible: backend.settings.timingFitEnabled && timingPopup.d.ok === true
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                rowSpacing: 4
                columnSpacing: 10
                visible: backend.settings.timingFitEnabled && timingPopup.d.ok === true
                Text { text: backend.tr("样本", backend.languageRevision); color: Theme.faint; font.pixelSize: 9; font.family: Theme.fontFamily }
                Text { text: (timingPopup.d.sampleCount || 0) + backend.tr(" 条本机记录", backend.languageRevision); color: Theme.ink2; font.pixelSize: 9; font.family: Theme.fontFamily; Layout.fillWidth: true }
                Text { text: backend.tr("模型", backend.languageRevision); color: Theme.faint; font.pixelSize: 9; font.family: Theme.fontFamily }
                Text { text: timingPopup.d.fromDefault === true ? backend.tr("内置粗估校准", backend.languageRevision) : (timingPopup.d.model || ""); color: Theme.ink2; font.pixelSize: 9; font.family: Theme.fontFamily; Layout.fillWidth: true }
                Text { text: backend.tr("来源", backend.languageRevision); color: Theme.faint; font.pixelSize: 9; font.family: Theme.fontFamily }
                Text { text: backend.tr("本机历史搜索", backend.languageRevision); color: Theme.ink2; font.pixelSize: 9; font.family: Theme.fontFamily; Layout.fillWidth: true }
            }

            Text {
                Layout.fillWidth: true
                text: backend.tr("预测来自本机历史样本，不是承诺。完成后会记录实际耗时并回写；无本机样本时不显示模拟时间。", backend.languageRevision)
                color: Theme.muted
                wrapMode: Text.WordWrap
                font.family: Theme.fontFamily
                font.pixelSize: 9
            }
        }
    }

    Component.onCompleted: {
        if (typeof initialAdvanced !== "undefined" && initialAdvanced > 0)
            advancedOverlay.opened = true
        if (typeof initialPatternEditor !== "undefined" && initialPatternEditor > 0)
            patternEditor.opened = true
        if (typeof initialConfigScroll !== "undefined" && initialConfigScroll > 0)
            qaConfigScrollTimer.restart()
    }

    Timer {
        id: qaConfigScrollTimer
        interval: 700
        repeat: false
        onTriggered: configFlick.contentY = Math.max(0, configFlick.contentHeight - configFlick.height)
    }

    Connections {
        target: backend
        function onResultsChanged() { page.activeResultIndex = -1 }
        function onRadiusChanged() { if (timingPopup.visible) timingPopup.timingData = backend.timingPreview() }
        function onSearchModeChanged() {
            if (timingPopup.visible) timingPopup.timingData = backend.timingPreview()
            configFlick.contentY = 0
        }
        function onRingScanModeChanged() { if (timingPopup.visible) timingPopup.timingData = backend.timingPreview() }
        function onTargetCountChanged() { if (timingPopup.visible) timingPopup.timingData = backend.timingPreview() }
        function onPlatformChanged() { if (timingPopup.visible) timingPopup.timingData = backend.timingPreview() }
        function onRunningChanged() {
            if (typeof initialExportPreview !== "undefined" && initialExportPreview > 0 &&
                    !backend.running && backend.resultCount > 0 && !projectionOverlay.opened)
                projectionOverlay.openFor(0)
        }
        function onResultCountChanged() {
            if (typeof initialExportPreview !== "undefined" && initialExportPreview > 0 &&
                    !backend.running && backend.resultCount > 0 && !projectionOverlay.opened)
                projectionOverlay.openFor(0)
        }
        function onMultiResultChanged() {
            if (typeof initialMultiQa !== "undefined" && initialMultiQa > 0 &&
                    !page.qaMultiPreviewDone && !backend.running &&
                    backend.multiResultMeta.state !== "running" &&
                    backend.multiResultMeta.state !== "idle") {
                page.qaMultiPreviewDone = true
                qaMultiTimer.restart()
            }
        }
    }

    Timer {
        id: qaMultiTimer
        interval: 1400
        repeat: false
        onTriggered: {
            if (initialMultiQa === 1) {
                multiResultView.qaScrollToEnd()
            } else if (initialMultiQa === 2) {
                multiResultView.qaScrollToEnd()
                multiResultView.qaSelectPlan(1)
            } else if (initialMultiQa === 3) {
                multiResultView.qaShowRaw()
            } else if (initialMultiQa === 4) {
                multiResultView.qaCopyAll()
            } else if (initialMultiQa === 5) {
                backend.setMultiSearchHalf(backend.multiSearchHalf + 1)
            } else if (initialMultiQa === 6) {
                multiResultView.qaCopyFirstTool()
            }
        }
    }

    function activeCells() {
        let n = 0
        const cells = backend.patternCells
        for (let i = 0; i < cells.length; ++i) if (cells[i] !== 0) ++n
        return n
    }

    ProjectionExportOverlay {
        id: projectionOverlay
        anchors.fill: parent
    }

}
