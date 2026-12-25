import QtQuick
import QtQuick.Layouts
import SlimeFinder

// v3.18.5：多人农场的一个并列最优方案卡片。
// 所有数据来自 bridge 的结构化模型；复制与地图联动通过信号交给结果容器处理。
Rectangle {
    id: root

    property var plan: ({})
    property int planIndex: 0
    property int planTotal: 1
    property bool selected: false
    property bool running: false
    property string copiedKey: ""

    signal focusRequested()
    signal copyRequested(string key, string text)

    readonly property var portals: plan.portals || []
    readonly property var tools: plan.tools || []

    function pkey(which, index) { return "p" + root.planIndex + "_" + which + "_" + index }

    color: selected ? Theme.brand50 : Theme.surface2
    radius: 10
    border.width: 1
    border.color: selected ? Theme.brand500 : Theme.line
    implicitHeight: body.implicitHeight + 20

    ColumnLayout {
        id: body
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 10
        spacing: 6

        RowLayout {
            Layout.fillWidth: true
            spacing: 7
            Rectangle {
                width: 24; height: 20; radius: 6
                color: root.selected ? Theme.brand500 : Theme.line
                Text {
                    anchors.centerIn: parent
                    text: "#" + (root.planIndex + 1)
                    color: root.selected ? "#FFFFFF" : Theme.ink2
                    font.family: Theme.fontFamily; font.pixelSize: 9; font.weight: Font.DemiBold
                }
            }
            Text {
                text: root.trf("方案 %1 / %2", root.planIndex + 1, root.planTotal)
                color: Theme.ink
                font.family: Theme.fontFamily; font.pixelSize: 12; font.weight: Font.DemiBold
            }
            Text {
                text: backend.tr("得分", backend.languageRevision) + " " + (root.plan.scoreText || "—")
                color: Theme.brand700
                font.family: Theme.fontFamily; font.pixelSize: 11; font.weight: Font.DemiBold
            }
            Item { Layout.fillWidth: true }
            AppButton {
                text: root.selected ? backend.tr("地图显示中", backend.languageRevision)
                                    : backend.tr("在地图查看", backend.languageRevision)
                small: true
                ghost: true
                enabled: !root.running
                onClicked: root.focusRequested()
            }
        }

        Text {
            Layout.fillWidth: true
            text: root.plan.smallRectText || ""
            color: Theme.ink2
            wrapMode: Text.WordWrap
            font.family: Theme.fontFamily; font.pixelSize: 10
        }

        Text {
            Layout.fillWidth: true
            visible: (root.plan.coverageText || "").length > 0
            text: root.plan.coverageText || ""
            color: root.plan.coverageComplete ? Theme.ink2 : Theme.danger
            wrapMode: Text.WordWrap
            font.family: Theme.fontFamily; font.pixelSize: 10
        }

        Text {
            Layout.fillWidth: true
            visible: (root.plan.coverageIncomplete || "").length > 0
            text: root.plan.coverageIncomplete || ""
            color: Theme.danger
            wrapMode: Text.WordWrap
            font.family: Theme.fontFamily; font.pixelSize: 10; font.weight: Font.DemiBold
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

        // ---- Portals ---------------------------------------------------
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Text {
                Layout.fillWidth: true
                text: root.plan.portalsHeaderText || ""
                color: Theme.muted
                wrapMode: Text.WordWrap
                font.family: Theme.fontFamily; font.pixelSize: 10; font.weight: Font.DemiBold
            }
        }
        Text {
            Layout.fillWidth: true
            text: backend.tr("复制为 /tp 指令；Y 用 ~ 保留当前高度，不编造传送门高度。", backend.languageRevision)
            color: Theme.faint
            wrapMode: Text.WordWrap
            font.family: Theme.fontFamily; font.pixelSize: 9
        }
        Repeater {
            model: root.portals
            delegate: RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    text: "#" + (index + 1)
                    color: Theme.muted
                    font.family: Theme.fontFamily; font.pixelSize: 10
                    Layout.preferredWidth: 22
                }
                Text {
                    Layout.fillWidth: true
                    text: backend.tr("地狱", backend.languageRevision) + " (" + modelData.netherX + ", " +
                          modelData.netherZ + ")  →  " + backend.tr("主世界", backend.languageRevision) +
                          " (" + modelData.overX + ", " + modelData.overZ + ")"
                    color: Theme.ink2
                    wrapMode: Text.WordWrap
                    font.family: Theme.fontFamily; font.pixelSize: 10
                }
                AppButton {
                    text: root.copiedKey === root.pkey("n", index)
                          ? backend.tr("已复制", backend.languageRevision)
                          : backend.tr("复制地狱", backend.languageRevision)
                    small: true; ghost: true
                    onClicked: root.copyRequested(root.pkey("n", index), modelData.netherCommand)
                }
                AppButton {
                    text: root.copiedKey === root.pkey("o", index)
                          ? backend.tr("已复制", backend.languageRevision)
                          : backend.tr("复制主世界", backend.languageRevision)
                    small: true; ghost: true
                    onClicked: root.copyRequested(root.pkey("o", index), modelData.overCommand)
                }
            }
        }

        // ---- AFK / fake-player tools -----------------------------------
        Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }
        Text {
            Layout.fillWidth: true
            text: root.plan.toolsHeaderText || ""
            color: Theme.muted
            wrapMode: Text.WordWrap
            font.family: Theme.fontFamily; font.pixelSize: 10; font.weight: Font.DemiBold
        }
        Repeater {
            model: root.tools
            delegate: RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    text: "#" + (index + 1)
                    color: Theme.muted
                    font.family: Theme.fontFamily; font.pixelSize: 10
                    Layout.preferredWidth: 22
                }
                Text {
                    Layout.fillWidth: true
                    text: "(" + modelData.x + ", " + modelData.y + ", " + modelData.z + ")"
                    color: Theme.ink2
                    font.family: Theme.fontFamily; font.pixelSize: 10
                }
                AppButton {
                    text: root.copiedKey === root.pkey("t", index)
                          ? backend.tr("已复制", backend.languageRevision)
                          : backend.tr("复制 tp", backend.languageRevision)
                    small: true; ghost: true
                    onClicked: root.copyRequested(root.pkey("t", index), modelData.command)
                }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: (root.plan.coverageToolsText || "").length > 0
            text: root.plan.coverageToolsText || ""
            color: Theme.muted
            wrapMode: Text.WordWrap
            font.family: Theme.fontFamily; font.pixelSize: 9
        }
    }

    function trf(source, arg1, arg2) {
        let s = backend.tr(source, backend.languageRevision)
        s = s.split("%1").join(String(arg1))
        s = s.split("%2").join(String(arg2))
        return s
    }
}
