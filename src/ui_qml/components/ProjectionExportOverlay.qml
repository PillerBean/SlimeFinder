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
    property var materialIds: ["minecraft:white_stained_glass", "minecraft:glass", "custom"]
    property var architectureModel: [
        { id: "regular_stacked", name: "堆门式", desc: "每区块 6 门；门内长 15 格，相邻门共用端部门框（部分方向多出 1 格门框）；只用完整门框（含边框/地毯，可越出平台最多4格）；门框不随刷怪平台裁剪", available: true },
        { id: "cut", name: "切门式", desc: "无门框；每区块 6 条门带，每条 15 格，位于 t=0..14（内部更密、边界无兜底）；仅保留基座为黑曜石/岩浆的传送门；相邻连续门带自动合并（≤21 格，不改位置）", available: true },
        { id: "checker", name: "稀疏棋盘式", desc: "无门框；平台内按 100010001 / 001000100 周期铺单格门；边界漏覆盖用 2×2 大传送门块兜底", available: true }
    ]

    visible: opened || opacity > 0.001
    enabled: opened
    opacity: opened ? 1 : 0
    scale: opened ? 1 : 0.985
    z: 110

    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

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
        if (materialCombo.currentIndex === 2) {
            let t = customField.text.trim()
            if (t.length === 0) return "minecraft:white_stained_glass"
            if (t.indexOf(":") < 0) t = "minecraft:" + t
            return t
        }
        return materialIds[Math.max(0, materialCombo.currentIndex)]
    }

    Rectangle {
        anchors.fill: parent
        color: "#00000055"
        MouseArea { anchors.fill: parent; onClicked: root.opened = false }
    }

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(760, parent.width - 40)
        height: Math.min(660, parent.height - 24)
        radius: 16
        color: Theme.paper
        border.width: 1
        border.color: Theme.line

        MouseArea {
            anchors.fill: parent
            z: -1
            onClicked: {}
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 18
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                ColumnLayout {
                    spacing: 2
                    Text {
                        text: backend.tr("导出 Litematica 投影", backend.languageRevision)
                        color: Theme.ink
                        font.family: Theme.fontFamily
                        font.pixelSize: 16
                        font.weight: Font.DemiBold
                    }
                    Text {
                        text: backend.tr("选择农场架构与主要材料，按当前结果生成投影文件。", backend.languageRevision)
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                    }
                }
                Item { Layout.fillWidth: true }
                AppButton { iconName: "close"; small: true; onClicked: root.opened = false }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

            // Result identity strip
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 42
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
                        text: "Java " + root.info.version + "  ·  " + backend.tr("种子", backend.languageRevision) + " " + root.info.seed
                        color: Theme.ink2
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        text: backend.tr("挂机点", backend.languageRevision) + " " + root.info.afkX + " / " + root.info.afkY + " / " + root.info.afkZ
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                    }
                }
            }

            Text {
                text: backend.tr("农场架构", backend.languageRevision)
                color: Theme.muted
                font.family: Theme.fontFamily
                font.pixelSize: 11
                font.weight: Font.DemiBold
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Repeater {
                    model: root.architectureModel
                    delegate: Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 66
                        radius: Theme.radiusSmall
                        color: !modelData.available ? Theme.surface2
                             : (root.architectureId === modelData.id ? Theme.brand50 : Theme.surface)
                        border.width: 1
                        border.color: root.architectureId === modelData.id ? Theme.brand500 : Theme.line
                        opacity: modelData.available ? 1.0 : 0.55

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 10
                            spacing: 2
                            RowLayout {
                                spacing: 6
                                Rectangle {
                                    width: 9
                                    height: 9
                                    radius: 5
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
                            }
                            Text {
                                Layout.fillWidth: true
                                text: backend.tr(modelData.desc, backend.languageRevision)
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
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

            Text {
                text: backend.tr("主要材料替换", backend.languageRevision)
                color: Theme.muted
                font.family: Theme.fontFamily
                font.pixelSize: 11
                font.weight: Font.DemiBold
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: backend.tr("底层主要材料：白色染色玻璃 →", backend.languageRevision)
                    color: Theme.ink2
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                }
                AppComboBox {
                    id: materialCombo
                    Layout.preferredWidth: 168
                    model: [backend.tr("白色染色玻璃", backend.languageRevision),
                            backend.tr("普通玻璃", backend.languageRevision),
                            backend.tr("自定义方块 ID", backend.languageRevision)]
                    currentIndex: 0
                    onActivated: root.refresh()
                }
                Field {
                    id: customField
                    visible: materialCombo.currentIndex === 2
                    Layout.fillWidth: true
                    Layout.preferredWidth: 210
                    placeholder: "minecraft:white_concrete"
                    inputHeight: 30
                    onEditingFinished: root.refresh()
                }
                Item { Layout.fillWidth: true }
            }
            Text {
                Layout.fillWidth: true
                text: backend.tr("其余黑曜石、岩浆块、传送门与白色地毯固定不变。", backend.languageRevision)
                color: Theme.faint
                font.family: Theme.fontFamily
                font.pixelSize: 10
            }
            Text {
                Layout.fillWidth: true
                text: backend.tr("选中史莱姆区块的平台严格铺在 24<r≤128 环带；24 球内只铺底层填充或岩浆，不放黑曜石、不留空洞（d≤24 全填充闭合）。可刷怪面积仍只算 24<r≤128 与 2.08³ 碰撞检查。外圈游走缓冲 = 128 球在该层截面的半径 + 固定 8 格（H=0 为 136）。所有传送门柱基座必须是黑曜石或岩浆；玻璃/填充上的传送门会被删除，岩浆上的保留。堆门/切门传送门长度改为 15：堆门共用端部门框，切门条带更密；门框可向平台外越界最多 4 格，门框不是刷怪平台、不随平台裁剪。岩浆只围绕真正刷怪平台的 8 邻域铺 1 格；门框/底框外伸不再额外包一层岩浆，最外圈全填充。", backend.languageRevision)
                color: Theme.faint
                wrapMode: Text.WordWrap
                font.family: Theme.fontFamily
                font.pixelSize: 10
            }
            Text {
                Layout.fillWidth: true
                text: backend.tr("堆门式只用完整门框（可向壳外延伸至多4格覆盖边界平台）；切门/棋盘边界用 2×2 大传送门块兜底。已取消空气填充。文件名用十进制 x_y_z，Metadata.Name 显示完整坐标；挂机点坐标为方块坐标，/tp 会到方块中心；无高度结果默认底层+6。", backend.languageRevision)
                color: Theme.faint
                wrapMode: Text.WordWrap
                font.family: Theme.fontFamily
                font.pixelSize: 10
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: backend.tr("地狱门朝向", backend.languageRevision)
                    color: Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
                AppComboBox {
                    id: axisCombo
                    Layout.preferredWidth: 170
                    model: [backend.tr("沿 Z 排列（默认）", backend.languageRevision),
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
                Text {
                    Layout.fillWidth: true
                    text: backend.tr("旋转堆门/切门/棋盘的传送门排列方向；平台、球壳与材料不变。", backend.languageRevision)
                    color: Theme.faint
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                    elide: Text.ElideRight
                }
            }

            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

            // Supported summary
            ColumnLayout {
                visible: root.info.supported === true
                Layout.fillWidth: true
                spacing: 5
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 18
                    Text {
                        text: backend.tr("选中区块", backend.languageRevision) + " " + root.info.slimeChunks +
                              "  ·  " + backend.tr("建造区块", backend.languageRevision) + " " + root.info.builtChunks
                        color: Theme.ink2
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                    Text {
                        text: backend.tr("传送门方块", backend.languageRevision) + " " + root.info.portalCount
                        color: Theme.ink2
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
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
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: backend.tr("可刷怪面积", backend.languageRevision) + " " +
                          root.info.usableSpawnBlocks + "  (" +
                          Number(root.info.usableSpawnPercent || 0).toFixed(2) + "%)"
                    color: Theme.brand700
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        text: backend.tr("放置基准点（Litematica 原点）", backend.languageRevision)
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
                    Text {
                        text: backend.tr("（局部 0,0,0 对应的世界坐标）", backend.languageRevision)
                        color: Theme.faint
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: backend.tr("建议文件名", backend.languageRevision) + "：" + root.info.fileName
                    color: Theme.muted
                    font.family: "Consolas"
                    font.pixelSize: 10
                    elide: Text.ElideMiddle
                }
            }

            // Unsupported reason
            Rectangle {
                visible: root.info.supported !== true
                Layout.fillWidth: true
                Layout.preferredHeight: 86
                radius: Theme.radiusSmall
                color: Theme.amberSoft
                border.width: 1
                border.color: Theme.line
                Text {
                    anchors.fill: parent
                    anchors.margins: 12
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

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    Layout.fillWidth: true
                    text: root.info.supported === true
                          ? backend.tr("保存后可在 Litematica 中把放置原点设为上面的基准点。", backend.languageRevision)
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
