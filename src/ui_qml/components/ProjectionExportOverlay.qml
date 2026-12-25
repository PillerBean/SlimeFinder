import QtQuick
import QtQuick.Layouts
import QtQuick.Dialogs
import SlimeFinder

Item {
    id: root

    property bool opened: false
    property int resultIndex: -1
    property var info: ({})
    property string architectureId: "regular_stacked"
    property string portalAxis: "z"
    property var materialIds: ["minecraft:white_stained_glass", "minecraft:glass", "minecraft:bedrock", "custom"]
    property int customMaterialIndex: 3
    property var architectureModel: [
        { id: "regular_stacked", name: "堆门式", short: "堆门", desc: "6 门/区块 · 门长 15 · 端框共用，门框可外伸 4 格", available: true },
        { id: "cut", name: "切门式", short: "切门", desc: "无框 · 6 条 15 格门带（t=0..14）· 无兜底", available: true },
        { id: "checker", name: "稀疏棋盘式", short: "棋盘", desc: "无框 · 棋盘单格门 · 边界 2×2 兜底", available: true }
    ]

    visible: opened || opacity > 0.001
    enabled: opened
    opacity: opened ? 1 : 0
    scale: opened ? 1 : 0.985
    z: 110

    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

    // Wheel events over the modal must never leak to the map zoom / result list
    // behind it. The overlay itself has no scrollable content, so consume all
    // wheel input while it is open (including over its dark backdrop).
    WheelHandler {
        enabled: root.opened
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        onWheel: function(event) { event.accepted = true }
    }

    function openFor(index) {
        resultIndex = index
        // Ring results carry the architecture that won the build-accurate usable
        // spawn-area comparison; default the export to that choice.
        let ba = ""
        if (index >= 0 && index < backend.results.length)
            ba = backend.results[index].bestArchitecture || ""
        architectureId = (ba === "regular_stacked" || ba === "cut" || ba === "checker")
                ? ba : "regular_stacked"
        portalAxis = "z"
        axisCombo.currentIndex = 0
        materialCombo.currentIndex = 0
        customField.text = ""
        info = backend.projectionInfo(index, architectureId, portalAxis, resolvedFill())
        opened = true
    }

    function refresh() {
        info = backend.projectionInfo(resultIndex, architectureId, portalAxis, resolvedFill())
    }

    function resolvedFill() {
        if (materialCombo.currentIndex === root.customMaterialIndex) {
            let t = customField.text.trim()
            if (t.length === 0) return "minecraft:white_stained_glass"
            if (t.indexOf(":") < 0) t = "minecraft:" + t
            return t
        }
        return materialIds[Math.max(0, materialCombo.currentIndex)]
    }

    function architectureText() {
        const a = root.architectureId
        const doors = root.info.doorCount || 0
        const groups = root.info.portalGroups || 0
        const columns = root.info.portalCount || 0
        if (a === "regular_stacked")
            return backend.tr("完整门", backend.languageRevision) + " " + doors +
                   "  ·  " + backend.tr("门组", backend.languageRevision) + " " + groups +
                   "  ·  " + backend.tr("门块", backend.languageRevision) + " " + columns
        if (a === "cut")
            return backend.tr("门/组", backend.languageRevision) + " " + groups +
                   "  ·  " + backend.tr("门柱", backend.languageRevision) + " " + columns
        return backend.tr("单格门柱", backend.languageRevision) + " " + columns
    }

    function fallbackText() {
        const c = root.info.fallbackCount || 0
        if (c <= 0) return backend.tr("兜底 0", backend.languageRevision)
        return backend.tr("兜底", backend.languageRevision) + " " + c +
               "  ·  " + (root.info.fallbackBlocks || 0) + " " +
               backend.tr("块", backend.languageRevision)
    }

    Rectangle {
        anchors.fill: parent
        color: "#00000055"
        MouseArea {
            anchors.fill: parent
            onClicked: root.opened = false
            onWheel: function(wheel) { wheel.accepted = true }
        }
    }

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(820, parent.width - 40)
        height: Math.min(620, parent.height - 24)
        radius: 16
        color: Theme.paper
        border.width: 1
        border.color: Theme.line

        MouseArea {
            anchors.fill: parent
            z: -1
            onClicked: {}
            onWheel: function(wheel) { wheel.accepted = true }
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 20
            spacing: 10

            // ---- Header ---------------------------------------------------
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                ColumnLayout {
                    spacing: 2
                    Text {
                        text: backend.tr("导出 Litematica 投影", backend.languageRevision)
                        color: Theme.ink
                        font.family: Theme.fontFamily
                        font.pixelSize: 17
                        font.weight: Font.DemiBold
                    }
                    Text {
                        text: backend.tr("选择农场架构与底层材料，按当前结果生成投影文件。", backend.languageRevision)
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                    }
                }
                Item { Layout.fillWidth: true }
                AppButton { iconName: "close"; small: true; onClicked: root.opened = false }
            }

            // ---- Result identity strip -----------------------------------
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 40
                radius: Theme.radiusSmall
                color: Theme.surface2
                border.width: 1
                border.color: Theme.line
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    spacing: 8
                    Text {
                        text: backend.tr("结果", backend.languageRevision) + " #" + (root.resultIndex + 1)
                        color: Theme.brand700
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                    }
                    Text {
                        text: "Java " + root.info.version + "  ·  " +
                              backend.tr("种子", backend.languageRevision) + " " + root.info.seed
                        color: Theme.ink2
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                    Text {
                        visible: root.info.worldGenLabel !== undefined
                        text: "· " + (root.info.worldGenLabel || "")
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        elide: Text.ElideRight
                        Layout.maximumWidth: 220
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        text: backend.tr("挂机点", backend.languageRevision) + "  " +
                              root.info.afkX + " / " + root.info.afkY + " / " + root.info.afkZ
                        color: Theme.muted
                        font.family: "Consolas"
                        font.pixelSize: 10
                    }
                }
            }

            // ---- Architecture --------------------------------------------
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text {
                    text: backend.tr("农场架构", backend.languageRevision)
                    color: Theme.ink2
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
                Item { Layout.fillWidth: true }
                Text {
                    text: backend.tr("默认选中可刷怪面积最优架构", backend.languageRevision)
                    color: Theme.faint
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: root.architectureModel
                    delegate: Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 74
                        radius: Theme.radiusSmall
                        color: !modelData.available ? Theme.surface2
                             : (root.architectureId === modelData.id ? Theme.brand50 : Theme.surface)
                        border.width: 1
                        border.color: root.architectureId === modelData.id ? Theme.brand500 : Theme.line
                        opacity: modelData.available ? 1.0 : 0.55

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 10
                            spacing: 3
                            RowLayout {
                                spacing: 6
                                Rectangle {
                                    width: 9; height: 9; radius: 5
                                    color: root.architectureId === modelData.id ? Theme.brand600 : "transparent"
                                    border.width: 1
                                    border.color: root.architectureId === modelData.id ? Theme.brand600 : Theme.faint
                                }
                                Text {
                                    text: backend.tr(modelData.name, backend.languageRevision)
                                    color: Theme.ink
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                }
                                Item { Layout.fillWidth: true }
                                Text {
                                    visible: root.architectureId === modelData.id
                                    text: backend.tr("已选", backend.languageRevision)
                                    color: Theme.brand700
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 9
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: backend.tr(modelData.desc, backend.languageRevision)
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                wrapMode: Text.WordWrap
                                lineHeight: 1.15
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            enabled: modelData.available
                            onClicked: {
                                if (root.architectureId === modelData.id) return
                                root.architectureId = modelData.id
                                root.refresh()
                            }
                        }
                    }
                }
            }

            // ---- Material & orientation ----------------------------------
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: backend.tr("底层材料", backend.languageRevision)
                    color: Theme.ink2
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
                AppComboBox {
                    id: materialCombo
                    Layout.preferredWidth: 176
                    model: [backend.tr("白色染色玻璃", backend.languageRevision),
                            backend.tr("普通玻璃", backend.languageRevision),
                            backend.tr("基岩", backend.languageRevision),
                            backend.tr("自定义方块 ID", backend.languageRevision)]
                    currentIndex: 0
                    onActivated: root.refresh()
                }
                Field {
                    id: customField
                    visible: materialCombo.currentIndex === root.customMaterialIndex
                    Layout.fillWidth: true
                    Layout.maximumWidth: 250
                    placeholder: "minecraft:white_concrete"
                    inputHeight: 30
                    onEditingFinished: root.refresh()
                }
                Item { Layout.fillWidth: true }
                Text {
                    text: backend.tr("地狱门朝向", backend.languageRevision)
                    color: Theme.ink2
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
                AppComboBox {
                    id: axisCombo
                    Layout.preferredWidth: 154
                    model: [backend.tr("沿 Z 排列", backend.languageRevision),
                            backend.tr("沿 X 排列", backend.languageRevision)]
                    currentIndex: 0
                    onCurrentIndexChanged: {
                        const a = currentIndex === 0 ? "z" : "x"
                        if (root.portalAxis !== a) {
                            root.portalAxis = a
                            root.refresh()
                        }
                    }
                }
            }
            Text {
                Layout.fillWidth: true
                text: backend.tr("其余黑曜石、岩浆块、传送门与白色地毯固定；已取消空气填充。朝向只旋转门排列，平台/球壳/材料不变。", backend.languageRevision)
                color: Theme.faint
                font.family: Theme.fontFamily
                font.pixelSize: 10
                elide: Text.ElideRight
            }

            // ---- Rule summary card ---------------------------------------
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: ruleColumn.implicitHeight + 20
                radius: Theme.radiusSmall
                color: Theme.surface2
                border.width: 1
                border.color: Theme.line
                ColumnLayout {
                    id: ruleColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 10
                    spacing: 4
                    Text {
                        text: backend.tr("最终排版规则速览", backend.languageRevision)
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: Font.DemiBold
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 16
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3
                            Text {
                                Layout.fillWidth: true
                                text: "• " + backend.tr("刷怪平台：选中史莱姆区块的 24<r≤128 环带；24 内无黑曜石。", backend.languageRevision)
                                color: Theme.ink2
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                wrapMode: Text.WordWrap
                            }
                            Text {
                                Layout.fillWidth: true
                                text: "• " + backend.tr("24 内只铺填充或岩浆，无空洞；外圈 = 128 球截面半径 + 8 格。", backend.languageRevision)
                                color: Theme.ink2
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                wrapMode: Text.WordWrap
                            }
                            Text {
                                Layout.fillWidth: true
                                text: "• " + backend.tr("堆门：门长 15、端框共用；门框可外伸 4 格，不随平台裁剪。", backend.languageRevision)
                                color: Theme.ink2
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                wrapMode: Text.WordWrap
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3
                            Text {
                                Layout.fillWidth: true
                                text: "• " + backend.tr("切门：6×15 格门带（t=0..14），基座过滤，无兜底。", backend.languageRevision)
                                color: Theme.ink2
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                wrapMode: Text.WordWrap
                            }
                            Text {
                                Layout.fillWidth: true
                                text: "• " + backend.tr("传送门柱必须落在黑曜石或岩浆上；玻璃基座的门删除。", backend.languageRevision)
                                color: Theme.ink2
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                wrapMode: Text.WordWrap
                            }
                            Text {
                                Layout.fillWidth: true
                                text: "• " + backend.tr("岩浆只围真正刷怪平台的 8 邻域 1 格；最外圈全部填充。", backend.languageRevision)
                                color: Theme.ink2
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                wrapMode: Text.WordWrap
                            }
                            Text {
                                Layout.fillWidth: true
                                text: "• " + backend.tr("1.14+：非史莱姆区块布 1×1 猪人诱杀柱（F 地狱岩 / F+1 玫瑰 / F+2 海龟蛋），覆盖全部平台。", backend.languageRevision)
                                color: Theme.ink2
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                wrapMode: Text.WordWrap
                            }
                        }
                    }
                }
            }

            // ---- Supported summary ---------------------------------------
            ColumnLayout {
                visible: root.info.supported === true
                Layout.fillWidth: true
                spacing: 7

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 16
                    Text {
                        text: backend.tr("选中区块", backend.languageRevision) + " " + root.info.slimeChunks +
                              "  ·  " + backend.tr("建造区块", backend.languageRevision) + " " + root.info.builtChunks
                        color: Theme.ink2
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                    Text {
                        text: root.architectureText()
                        color: Theme.ink2
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        text: root.fallbackText()
                        color: (root.info.fallbackCount || 0) > 0 ? Theme.brand700 : Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 16
                    Text {
                        text: backend.tr("可刷怪面积", backend.languageRevision) + " " +
                              root.info.usableSpawnBlocks + "  (" +
                              Number(root.info.usableSpawnPercent || 0).toFixed(2) + "%)"
                        color: Theme.brand700
                        font.family: Theme.fontFamily
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    Text {
                        text: backend.tr("投影尺寸", backend.languageRevision) + " " +
                              root.info.width + "×" + root.info.height + "×" + root.info.depth
                        color: Theme.ink2
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        text: "Litematic " + root.info.formatVersion +
                              (root.info.formatSubVersion >= 0 ? "." + root.info.formatSubVersion : "") +
                              "  ·  DV " + root.info.dataVersion
                        color: Theme.muted
                        font.family: "Consolas"
                        font.pixelSize: 10
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        text: backend.tr("猪人诱杀", backend.languageRevision)
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: Font.DemiBold
                    }
                    Text {
                        text: root.info.piglinTrapSupported === true
                              ? (root.info.piglinTraps + " " + backend.tr("组", backend.languageRevision) +
                                 "  ·  " + backend.tr("玫瑰", backend.languageRevision) + " " +
                                 root.info.piglinTrapRoses + " + " + backend.tr("海龟蛋", backend.languageRevision) + " " +
                                 root.info.piglinTrapEggs + " + " + backend.tr("地狱岩", backend.languageRevision) + " " +
                                 root.info.piglinTrapNetherrack + "  ·  " + backend.tr("吸引覆盖", backend.languageRevision) +
                                 " " + root.info.piglinTrapCovered + "/" + root.info.piglinTrapTarget +
                                 " (" + (root.info.piglinTrapTarget > 0
                                         ? Number(100 * root.info.piglinTrapCovered / root.info.piglinTrapTarget).toFixed(2)
                                         : "0.00") + "%)")
                              : backend.tr("不适用（需 Java 1.14.4+；海龟蛋 1.13+、凋零玫瑰 1.14+）", backend.languageRevision)
                        color: root.info.piglinTrapSupported === true ? Theme.brand700 : Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: root.info.piglinTrapSupported === true ? Font.DemiBold : Font.Normal
                    }
                }
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 40
                    radius: Theme.radiusSmall
                    color: Theme.surface
                    border.width: 1
                    border.color: Theme.line
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 8
                        Text {
                            text: backend.tr("放置基准点", backend.languageRevision)
                            color: Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                        }
                        Text {
                            text: root.info.placementX + ", " + root.info.placementY + ", " + root.info.placementZ
                            color: Theme.brand700
                            font.family: "Consolas"
                            font.pixelSize: 11
                            font.weight: Font.DemiBold
                        }
                        Item { Layout.fillWidth: true }
                        Text {
                            text: backend.tr("建议文件名", backend.languageRevision) + " " + root.info.fileName
                            color: Theme.muted
                            font.family: "Consolas"
                            font.pixelSize: 10
                            elide: Text.ElideMiddle
                            Layout.maximumWidth: 300
                        }
                    }
                }
            }

            // ---- Unsupported notice --------------------------------------
            Rectangle {
                visible: root.info.supported !== true
                Layout.fillWidth: true
                Layout.preferredHeight: 96
                radius: Theme.radiusSmall
                color: Theme.amberSoft
                border.width: 1
                border.color: Theme.line
                Text {
                    anchors.fill: parent
                    anchors.margins: 14
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    color: Theme.ink2
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                    text: {
                        if (root.info.reasonCode === "no_slime_chunks")
                            return backend.tr("128 格范围内没有史莱姆区块，无法生成投影。", backend.languageRevision)
                        if (root.info.reasonCode === "bedrock")
                            return backend.tr("Litematica 投影只支持 Java 版。", backend.languageRevision)
                        return backend.tr("该 Java 版本暂不支持投影导出。当前支持 Java 1.12.2–26.3；Java 1.11.2 及更早没有 Litematica 模组，暂不支持。", backend.languageRevision)
                    }
                }
            }

            Item { Layout.fillHeight: true }

            // ---- Footer ---------------------------------------------------
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    Layout.fillWidth: true
                    text: root.info.supported === true
                          ? backend.tr("保存后在 Litematica 中把放置原点设为上面的基准点。", backend.languageRevision)
                          : ""
                    color: Theme.faint
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                    elide: Text.ElideRight
                }
                AppButton {
                    text: backend.tr("取消", backend.languageRevision)
                    onClicked: root.opened = false
                }
                AppButton {
                    primary: true
                    enabled: root.info.supported === true
                    text: backend.tr("导出 .litematic", backend.languageRevision)
                    onClicked: {
                        const p = backend.projectionDefaultPath(root.resultIndex, root.architectureId,
                                                    root.portalAxis, root.resolvedFill())
                        if (p.length > 0)
                            fileDialog.selectedFile = "file:///" + p.replace(/\\/g, "/")
                        fileDialog.open()
                    }
                }
            }
        }
    }

    FileDialog {
        id: fileDialog
        title: backend.tr("导出 Litematica 投影", backend.languageRevision)
        nameFilters: ["Litematica (*.litematic)"]
        fileMode: FileDialog.SaveFile
        defaultSuffix: "litematic"
        onAccepted: {
            if (backend.exportFarmProjection(root.resultIndex, root.architectureId, root.portalAxis,
                                             root.resolvedFill(), selectedFile.toString())) {
                root.opened = false
            }
        }
    }
}
