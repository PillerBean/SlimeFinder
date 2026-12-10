import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SlimeFinder

Rectangle {
    id: root

    property bool expanded: false
    property int tab: 0
    property string terminalBuffer: "SlimeFinder 命令终端\n输入 help 查看命令；↑↓ 历史，Tab 补全。\n"

    implicitHeight: expanded ? 250 : 42
    color: Theme.paper
    clip: true
    Behavior on implicitHeight { NumberAnimation { duration: Theme.motionSlow; easing.type: Easing.OutCubic } }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: Theme.line
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 42
            Layout.leftMargin: 18
            Layout.rightMargin: 18
            spacing: 3

            Text {
                text: "活动"
                color: Theme.faint
                font.family: Theme.fontFamily
                font.pixelSize: 9
                rightPadding: 8
            }
            Repeater {
                model: ["进度", "反馈", "日志", "命令终端"]
                Rectangle {
                    Layout.preferredWidth: tabText.implicitWidth + 14
                    height: 30
                    radius: 6
                    color: index === root.tab ? Theme.brand50 : "transparent"
                    Text {
                        id: tabText
                        anchors.centerIn: parent
                        text: modelData
                        color: index === root.tab ? Theme.brand700 : Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: index === root.tab ? Font.DemiBold : Font.Normal
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            root.tab = index
                            root.expanded = true
                        }
                    }
                }
            }
            Item { Layout.fillWidth: true }
            Text {
                text: backend.running
                      ? (backend.stage.length > 0 ? backend.stage : "运行中")
                      : (backend.resultCount > 0 ? "完成 · " + backend.resultCount + " 个结果" : "就绪 · 等待开始")
                color: Theme.muted
                font.family: Theme.fontFamily
                font.pixelSize: 10
            }
            AppButton {
                text: root.expanded ? "收起" : "展开"
                small: true
                ghost: true
                onClicked: root.expanded = !root.expanded
            }
        }

        Rectangle {
            visible: root.expanded
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: Theme.surface2
            border.width: 0
            clip: true

            TextArea {
                anchors.fill: parent
                anchors.margins: 10
                visible: root.tab === 0
                readOnly: true
                text: backend.progressLog.length > 0 ? backend.progressLog : "搜索开始后，这里会显示累积进度。"
                color: Theme.muted
                selectionColor: Theme.brand100
                wrapMode: TextArea.WrapAnywhere
                font.family: "Consolas"
                font.pixelSize: 10
                background: null
            }

            TextArea {
                anchors.fill: parent
                anchors.margins: 10
                visible: root.tab === 1
                readOnly: true
                text: backend.feedbackLog.length > 0 ? backend.feedbackLog : "暂无反馈。"
                color: Theme.muted
                selectionColor: Theme.brand100
                wrapMode: TextArea.Wrap
                font.family: "Consolas"
                font.pixelSize: 10
                background: null
            }

            TextArea {
                anchors.fill: parent
                anchors.margins: 10
                visible: root.tab === 2
                readOnly: true
                text: backend.logText.length > 0 ? backend.logText : "日志未启用。可在设置 → 日志中启用。"
                color: Theme.muted
                selectionColor: Theme.brand100
                wrapMode: TextArea.WrapAnywhere
                font.family: "Consolas"
                font.pixelSize: 10
                background: null
            }

            ColumnLayout {
                anchors.fill: parent
                visible: root.tab === 3
                anchors.margins: 10
                spacing: 6

                ScrollView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    TextArea {
                        id: terminalOutput
                        readOnly: true
                        text: root.terminalBuffer
                        color: Theme.muted
                        selectionColor: Theme.brand100
                        wrapMode: TextArea.WrapAnywhere
                        font.family: "Consolas"
                        font.pixelSize: 10
                        background: null
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    height: 30
                    radius: 6
                    color: Theme.surface
                    border.width: 1
                    border.color: Theme.line
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        Text {
                            text: "›"
                            color: Theme.brand600
                            font.family: "Consolas"
                            font.pixelSize: 13
                        }
                        TextInput {
                            id: commandInput
                            Layout.fillWidth: true
                            color: Theme.ink
                            font.family: "Consolas"
                            font.pixelSize: 11
                            clip: true
                            onAccepted: {
                                const line = text.trim()
                                if (line.length === 0) return
                                const out = backend.runCommand(line)
                                if (out === "__CLEAR__") root.terminalBuffer = ""
                                else root.terminalBuffer += "› " + line + "\n" + (out.length > 0 ? out + "\n" : "")
                                text = ""
                            }
                            Keys.onPressed: event => {
                                if (event.key === Qt.Key_Tab) {
                                    const c = backend.completeCommand(text, cursorPosition)
                                    const items = c.items || []
                                    if (items.length > 0) {
                                        text = text.slice(0, c.replaceStart) + items[0] + (c.appendSpace ? " " : "")
                                        cursorPosition = text.length
                                    }
                                    event.accepted = true
                                }
                            }
                        }
                        Text {
                            text: "Tab 补全 · Enter 执行"
                            color: Theme.faint
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: commandInput.forceActiveFocus()
                    }
                }
            }
        }
    }
}
