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
    property var materialIds: ["minecraft:white_stained_glass", "minecraft:glass", "air", "custom"]
    property var architectureModel: [
        { id: "regular_stacked", name: "堆门式", desc: "每区块固定 6 门，门宽沿 Z；当前可用", available: true },
        { id: "alternating", name: "切门式", desc: "结构尚未说明，暂未开放", available: false },
        { id: "sparse_checkerboard", name: "稀疏棋盘式", desc: "结构尚未说明，暂未开放", available: false }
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
        architectureId = "regular_stacked"
        materialCombo.currentIndex = 0
        customField.text = ""
        info = backend.projectionInfo(index)
        opened = true
    }

    function refresh() {
        info = backend.projectionInfo(resultIndex)
    }

    function resolvedFill() {
        if (materialCombo.currentIndex === 3) {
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
        height: Math.min(610, parent.height - 24)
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
                        text: backend.tr("挂机点", backend.languageRevision) + " " + root.info.afkX +
                              (root.info.hasY === true ? " / " + root.info.afkY : "") + " / " + root.info.afkZ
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
                            onClicked: root.architectureId = modelData.id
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
                            backend.tr("空气（不铺底层）", backend.languageRevision),
                            backend.tr("自定义方块 ID", backend.languageRevision)]
                    currentIndex: 0
                }
                Field {
                    id: customField
                    visible: materialCombo.currentIndex === 3
                    Layout.fillWidth: true
                    Layout.preferredWidth: 210
                    placeholder: "minecraft:white_concrete"
                    inputHeight: 30
                    onEditingFinished: {}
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
                        text: backend.tr("选中区块", backend.languageRevision) + " " + root.info.selectedChunks
                        color: Theme.ink2
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                    Text {
                        text: backend.tr("传送门", backend.languageRevision) + " " + root.info.portalCount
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
                        return backend.tr("该 Java 版本暂不支持投影导出。当前支持 Java 1.13.2–26.3；1.12.2 及更早版本需要旧版 Litematica v4 格式，暂未适配。", backend.languageRevision)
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
                    enabled: root.info.supported === true && root.architectureId === "regular_stacked"
                    text: backend.tr("导出 .litematic", backend.languageRevision)
                    onClicked: {
                        const p = backend.projectionDefaultPath(root.resultIndex)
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
            if (backend.exportFarmProjection(root.resultIndex, root.architectureId,
                                             root.resolvedFill(), selectedFile.toString())) {
                root.opened = false
            }
        }
    }
}
