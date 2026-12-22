import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SlimeFinder

Rectangle {
    id: root

    property bool expanded: false
    property int tab: 0
    property bool progressFollow: true
    // 进度列表按“最新在上、旧记录在下”展示；数据源仍是按时间追加的 progressLog。
    property string progressDisplayText: ""
    property string terminalBuffer: backend.tr("SlimeFinder 命令终端\n输入 help 查看命令；↑↓ 历史，Tab 补全。\n", backend.languageRevision)

    Component.onCompleted: {
        const lines = backend.progressLog.split("\n")
        root.progressDisplayText = lines.reverse().join("\n")
    }

    height: expanded ? 300 : 0
    visible: height > 0.5
    enabled: expanded
    opacity: expanded ? 1 : 0
    color: Theme.paper
    clip: true
    radius: 0
    border.width: 1
    border.color: Theme.line
    z: 80
    Behavior on height { NumberAnimation { duration: 240; easing.type: Easing.OutCubic } }
    Behavior on opacity { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }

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
                text: backend.tr("活动", backend.languageRevision); color: Theme.faint
                font.family: Theme.fontFamily; font.pixelSize: 9; rightPadding: 8
            }
            Repeater {
                model: [backend.tr("进度", backend.languageRevision), backend.tr("反馈", backend.languageRevision), backend.tr("日志", backend.languageRevision), backend.tr("命令终端", backend.languageRevision)]
                Rectangle {
                    Layout.preferredWidth: tabText.implicitWidth + 14
                    height: 30
                    radius: 6
                    color: index === root.tab ? Theme.brand700 : "transparent"
                    Behavior on color { ColorAnimation { duration: Theme.motionFast } }
                    Text {
                        id: tabText
                        anchors.centerIn: parent
                        text: modelData
                        color: index === root.tab ? "#FFFFFF" : Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: index === root.tab ? Font.DemiBold : Font.Normal
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.tab = index
                    }
                }
            }
            Item { Layout.fillWidth: true }
            Text {
                text: backend.running
                      ? (backend.stage.length > 0 ? backend.stage : backend.tr("运行中", backend.languageRevision))
                      : (backend.resultCount > 0 ? backend.tr("完成 · ", backend.languageRevision) + backend.resultCount + backend.tr(" 个结果", backend.languageRevision) : backend.tr("就绪", backend.languageRevision))
                color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10
            }
            AppButton { iconName: "close"; small: true; onClicked: root.expanded = false }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: Theme.surface2
            clip: true

            ScrollView {
                id: progressScroll
                anchors.fill: parent
                anchors.margins: 10
                visible: root.tab === 0
                clip: true
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                ScrollBar.vertical.policy: ScrollBar.AsNeeded

                function scrollToTop() {
                    if (contentItem) contentItem.contentY = 0
                }
                onVisibleChanged: {
                    if (visible && root.progressFollow) Qt.callLater(scrollToTop)
                }
                Connections {
                    target: progressScroll.contentItem
                    function onContentYChanged() {
                        const ci = progressScroll.contentItem
                        if (!ci) return
                        root.progressFollow = ci.contentY <= 2
                    }
                }

                TextArea {
                    width: parent.width
                    readOnly: true
                    text: root.progressDisplayText.length > 0 ? root.progressDisplayText : backend.tr("搜索开始后，这里会显示累积进度。", backend.languageRevision)
                    color: Theme.muted
                    selectionColor: Theme.brand100
                    wrapMode: TextArea.WrapAnywhere
                    font.family: "Consolas"
                    font.pixelSize: 10
                    background: null
                    onTextChanged: if (root.progressFollow) Qt.callLater(progressScroll.scrollToTop)
                }
                Connections {
                    target: backend
                    function onProgressLogChanged() {
                        const lines = backend.progressLog.split("\n")
                        root.progressDisplayText = lines.reverse().join("\n")
                        if (root.progressFollow) Qt.callLater(progressScroll.scrollToTop)
                    }
                }
            }

            ScrollView {
                anchors.fill: parent
                anchors.margins: 10
                visible: root.tab === 1
                clip: true
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                ScrollBar.vertical.policy: ScrollBar.AsNeeded
                TextArea {
                    width: parent.width
                    readOnly: true
                    text: backend.feedbackLog.length > 0 ? backend.feedbackLog : backend.tr("暂无反馈。", backend.languageRevision)
                    color: Theme.muted
                    selectionColor: Theme.brand100
                    wrapMode: TextArea.Wrap
                    font.family: "Consolas"
                    font.pixelSize: 10
                    background: null
                }
            }

            ScrollView {
                anchors.fill: parent
                anchors.margins: 10
                visible: root.tab === 2
                clip: true
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                ScrollBar.vertical.policy: ScrollBar.AsNeeded
                TextArea {
                    width: parent.width
                    readOnly: true
                    text: backend.logText.length > 0 ? backend.logText : backend.tr("日志未启用。可在设置 → 日志中启用。", backend.languageRevision)
                    color: Theme.muted
                    selectionColor: Theme.brand100
                    wrapMode: TextArea.WrapAnywhere
                    font.family: "Consolas"
                    font.pixelSize: 10
                    background: null
                }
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
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                ScrollBar.vertical.policy: ScrollBar.AsNeeded
                    TextArea {
                        id: terminalOutput
                        width: parent.width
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
                        Text { text: "›"; color: Theme.brand600; font.family: "Consolas"; font.pixelSize: 13 }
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
                            text: backend.tr("Tab 补全 · Enter 执行", backend.languageRevision)
                            color: Theme.faint; font.family: Theme.fontFamily; font.pixelSize: 9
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
