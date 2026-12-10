import QtQuick
import QtQuick.Window
import QtQuick.Layouts
import SlimeFinder

Window {
    id: root

    width: 1280
    height: 860
    minimumWidth: 1000
    minimumHeight: 650
    visible: true
    title: "SlimeFinder v3.18.0 · QML UI Foundation"
    color: Theme.paper

    property int currentPage: 0
    property bool running: false
    property real runProgress: 0.0
    property int searchMode: 0

    Component { id: searchComp; SearchPage { mode: root.searchMode } }
    Component { id: cacheComp; CachePage {} }
    Component { id: settingsComp; SettingsPage {} }

    Rectangle {
        anchors.fill: parent
        color: Theme.paper

        Rectangle {
            id: sidebar
            width: 232
            height: parent.height
            color: Theme.brand950

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 12
                spacing: 4

                RowLayout {
                    Layout.fillWidth: true
                    Layout.topMargin: 4
                    Layout.bottomMargin: 14
                    spacing: 9
                    Rectangle {
                        width: 34; height: 34; radius: 10
                        color: Theme.brand500
                        Text {
                            anchors.centerIn: parent
                            text: "S"; color: "#FFFFFF"
                            font.family: Theme.fontFamily; font.pixelSize: 16; font.weight: Font.Bold
                        }
                    }
                    ColumnLayout {
                        spacing: 0
                        Text {
                            text: "SlimeFinder"; color: "#F1F8F2"
                            font.family: Theme.fontFamily; font.pixelSize: 14; font.weight: Font.DemiBold
                        }
                        Text {
                            text: "Slime Chunk Finder"; color: "#9DB5A3"
                            font.family: Theme.fontFamily; font.pixelSize: 9
                        }
                    }
                }

                Text {
                    text: "工作区"; color: "#718A77"
                    font.family: Theme.fontFamily; font.pixelSize: 9
                    leftPadding: 8; bottomPadding: 4
                }

                Repeater {
                    model: [
                        { title: "搜索工作台", icon: "⌕" },
                        { title: "缓存中心", icon: "▤" },
                        { title: "设置", icon: "⚙" }
                    ]
                    Rectangle {
                        Layout.fillWidth: true
                        height: 36
                        radius: 8
                        color: index === root.currentPage ? Theme.brand700 : "transparent"
                        Behavior on color { ColorAnimation { duration: Theme.motionBase } }

                        Text {
                            anchors.left: parent.left; anchors.leftMargin: 10
                            anchors.verticalCenter: parent.verticalCenter
                            width: 20; text: modelData.icon
                            color: index === root.currentPage ? "#FFFFFF" : "#B9CDBD"
                            font.pixelSize: 14
                        }
                        Text {
                            anchors.left: parent.left; anchors.leftMargin: 38
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.title
                            color: index === root.currentPage ? "#FFFFFF" : "#B9CDBD"
                            font.family: Theme.fontFamily; font.pixelSize: 12
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.switchPage(index)
                        }
                    }
                }

                Item { Layout.fillHeight: true }

                Text {
                    text: "CPU 0% · GPU 1% · RAM 5%"
                    color: "#6E8474"; font.family: Theme.fontFamily; font.pixelSize: 9
                    leftPadding: 8
                }
                Rectangle { Layout.fillWidth: true; height: 1; color: "#2B4936" }

                Rectangle {
                    Layout.fillWidth: true; height: 30; radius: 7
                    color: themeMouse.containsMouse ? "#1C3324" : "transparent"
                    Text {
                        anchors.left: parent.left; anchors.leftMargin: 9
                        anchors.verticalCenter: parent.verticalCenter
                        text: Theme.dark ? "切换浅色主题" : "切换深色主题"
                        color: "#A8B9AB"; font.family: Theme.fontFamily; font.pixelSize: 11
                    }
                    MouseArea {
                        id: themeMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: Theme.dark = !Theme.dark
                    }
                }
                Text {
                    text: "v3.18.0 · QML foundation"
                    color: "#6E8474"; font.family: Theme.fontFamily; font.pixelSize: 9
                    leftPadding: 8
                }
            }
        }

        ColumnLayout {
            anchors.left: sidebar.right
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            spacing: 0

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 64
                color: Theme.paper
                Rectangle {
                    anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                    height: 1; color: Theme.line
                }
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 18; anchors.rightMargin: 18
                    spacing: 10

                    Text {
                        text: "工作台  /  " + ["搜索", "缓存", "设置"][root.currentPage]
                        color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 11
                    }
                    Item { Layout.fillWidth: true }

                    SegmentedControl { width: 112; options: ["Java", "基岩"]; currentIndex: 0 }
                    Item {
                        Layout.preferredWidth: 88
                        height: 32
                        Field { anchors.fill: parent; text: "1.21.4" }
                    }
                    Item {
                        Layout.preferredWidth: 140
                        height: 32
                        Field { anchors.fill: parent; text: "12345"; placeholder: "世界种子" }
                    }
                    AppButton {
                        text: root.running ? "搜索中…" : "开始搜索"
                        primary: true
                        onClicked: root.startRun()
                    }
                    AppButton {
                        text: "取消"
                        enabled: root.running
                        onClicked: root.stopRun()
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 2
                color: Theme.line
                Rectangle {
                    width: parent.width * root.runProgress
                    height: parent.height
                    color: Theme.brand500
                    Behavior on width { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                }
            }

            Loader {
                id: pageLoader
                Layout.fillWidth: true
                Layout.fillHeight: true
                sourceComponent: searchComp
                opacity: 1
                transform: Translate { id: pageOffset; y: 0 }
                onSourceComponentChanged: {
                    opacity = 0
                    pageOffset.y = 8
                    pageIn.restart()
                }
                ParallelAnimation {
                    id: pageIn
                    NumberAnimation { target: pageLoader; property: "opacity"; to: 1; duration: Theme.motionBase; easing.type: Easing.OutCubic }
                    NumberAnimation { target: pageOffset; property: "y"; to: 0; duration: Theme.motionBase; easing.type: Easing.OutCubic }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 42
                color: Theme.paper
                Rectangle {
                    anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                    height: 1; color: Theme.line
                }
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 18; anchors.rightMargin: 18
                    spacing: 3
                    Text {
                        text: "活动"; color: Theme.faint
                        font.family: Theme.fontFamily; font.pixelSize: 9; rightPadding: 8
                    }
                    Repeater {
                        model: ["进度", "反馈", "日志", "命令终端"]
                        Text {
                            text: modelData
                            color: index === 0 ? Theme.brand700 : Theme.muted
                            font.family: Theme.fontFamily; font.pixelSize: 11
                            padding: 7
                        }
                    }
                    Item { Layout.fillWidth: true }
                    Text {
                        text: root.running ? "运行中 · " + Math.round(root.runProgress * 100) + "%" : "就绪 · 等待开始"
                        color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10
                    }
                }
            }
        }
    }

    Component.onCompleted: {
        if (typeof initialPage !== "undefined" && initialPage > 0)
            switchPage(initialPage)
    }

    Timer {
        id: runTimer
        interval: 70
        repeat: true
        onTriggered: {
            root.runProgress = Math.min(1.0, root.runProgress + 0.01)
            if (root.runProgress >= 1.0) root.stopRun()
        }
    }

    function switchPage(index) {
        if (root.currentPage === index) return
        root.currentPage = index
        pageLoader.sourceComponent = index === 0 ? searchComp : (index === 1 ? cacheComp : settingsComp)
    }

    function startRun() {
        if (root.running) return
        root.running = true
        root.runProgress = 0
        runTimer.start()
    }

    function stopRun() {
        root.running = false
        runTimer.stop()
        root.runProgress = 0
    }
}
