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
    title: "SlimeFinder v3.18.0.0"
    color: Theme.paper

    property int currentPage: 0
    property bool running: false
    property real runProgress: 0.0
    property int searchMode: 0

    Component { id: searchComp; SearchPage {} }
    Component { id: cacheComp; CachePage {} }
    Component { id: settingsComp; SettingsPage {} }

    Rectangle {
        id: shell
        anchors.fill: parent
        color: Theme.paper
        opacity: 0

        Component.onCompleted: introFade.start()
        NumberAnimation {
            id: introFade
            target: shell
            property: "opacity"
            to: 1
            duration: 260
            easing.type: Easing.OutCubic
        }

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
                        { title: "搜索工作台", iconName: "search" },
                        { title: "缓存中心", iconName: "cache" },
                        { title: "设置", iconName: "settings" }
                    ]
                    Rectangle {
                        Layout.fillWidth: true
                        height: 36
                        radius: 8
                        color: index === root.currentPage ? Theme.brand700 : "transparent"
                        Behavior on color { ColorAnimation { duration: Theme.motionBase } }

                        AppIcon {
                            anchors.left: parent.left; anchors.leftMargin: 9
                            anchors.verticalCenter: parent.verticalCenter
                            name: modelData.iconName || "search"
                            iconSize: 17
                            tone: index === root.currentPage ? "white" : "muted"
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
                    color: activityMouse.containsMouse ? "#1C3324" : "transparent"
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 9; anchors.rightMargin: 9
                        AppIcon { name: "terminal"; iconSize: 14; tone: "muted" }
                        Text { text: "活动与日志"; color: "#A8B9AB"; font.family: Theme.fontFamily; font.pixelSize: 11; Layout.fillWidth: true }
                    }
                    MouseArea {
                        id: activityMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onClicked: activityDock.expanded = !activityDock.expanded
                    }
                }
                Rectangle {
                    Layout.fillWidth: true; height: 30; radius: 7
                    color: helpMouse.containsMouse ? "#1C3324" : "transparent"
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 9; anchors.rightMargin: 9
                        AppIcon { name: "help"; iconSize: 14; tone: "muted" }
                        Text { text: "帮助与教程"; color: "#A8B9AB"; font.family: Theme.fontFamily; font.pixelSize: 11; Layout.fillWidth: true }
                    }
                    MouseArea { id: helpMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: {
                        infoOverlay.title = "帮助与使用教程"
                        infoOverlay.subtitle = "面向第一次使用的用户"
                        infoOverlay.body = backend.helpHtml
                        infoOverlay.richText = true
                        infoOverlay.iconName = "help"
                        infoOverlay.opened = true
                    } }
                }
                Rectangle {
                    Layout.fillWidth: true; height: 30; radius: 7
                    color: gpuMouse.containsMouse ? "#1C3324" : "transparent"
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 9; anchors.rightMargin: 9
                        AppIcon { name: "target"; iconSize: 14; tone: "muted" }
                        Text { text: "GPU 状态"; color: "#A8B9AB"; font.family: Theme.fontFamily; font.pixelSize: 11; Layout.fillWidth: true }
                    }
                    MouseArea {
                        id: gpuMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onClicked: gpuOverlay.opened = true
                    }
                }
                Rectangle {
                    Layout.fillWidth: true; height: 30; radius: 7
                    color: aboutMouse.containsMouse ? "#1C3324" : "transparent"
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 9; anchors.rightMargin: 9
                        AppIcon { name: "info"; iconSize: 14; tone: "muted" }
                        Text { text: "关于 SlimeFinder"; color: "#A8B9AB"; font.family: Theme.fontFamily; font.pixelSize: 11; Layout.fillWidth: true }
                    }
                    MouseArea {
                        id: aboutMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onClicked: aboutOverlay.opened = true
                    }
                }
                Rectangle {
                    Layout.fillWidth: true; height: 30; radius: 7
                    color: updateMouse.containsMouse ? "#1C3324" : "transparent"
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 9; anchors.rightMargin: 9
                        AppIcon { name: "update"; iconSize: 14; tone: "muted" }
                        Text { text: "检查更新"; color: "#A8B9AB"; font.family: Theme.fontFamily; font.pixelSize: 11; Layout.fillWidth: true }
                    }
                    MouseArea { id: updateMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: backend.openUpdate() }
                }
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
                        onClicked: {
                            Theme.dark = !Theme.dark
                            backend.setSetting("theme", Theme.dark ? "dark" : "light")
                        }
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

                    SegmentedControl {
                        width: 112
                        opacity: root.currentPage === 0 ? 1 : 0
                        enabled: root.currentPage === 0
                        Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                        options: ["Java", "基岩"]
                        currentIndex: backend.platform
                        onActivated: index => backend.platform = index
                    }
                    AppComboBox {
                        Layout.preferredWidth: 132
                        opacity: root.currentPage === 0 ? 1 : 0
                        enabled: root.currentPage === 0
                        Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                        model: backend.platform === 0 ? backend.javaVersions : backend.bedrockVersions
                        currentIndex: Math.max(0, (backend.platform === 0 ? backend.javaVersions : backend.bedrockVersions)
                                                   .indexOf(backend.platform === 0 ? backend.javaVersion : backend.bedrockVersion))
                        onActivated: {
                            if (backend.platform === 0) backend.javaVersion = currentText
                            else backend.bedrockVersion = currentText
                        }
                    }
                    Item {
                        Layout.preferredWidth: 148
                        height: 32
                        opacity: root.currentPage === 0 ? 1 : 0
                        enabled: root.currentPage === 0
                        Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                        Field {
                            id: seedField
                            anchors.fill: parent
                            text: backend.seed
                            placeholder: "世界种子"
                            onTextChanged: {
                                if (text !== backend.seed) backend.seed = text
                            }
                        }
                        Connections {
                            target: backend
                            function onSeedChanged() {
                                if (seedField.text !== backend.seed)
                                    seedField.text = backend.seed
                            }
                        }
                    }
                    AppButton {
                        id: startButton
                        opacity: root.currentPage === 0 ? 1 : 0
                        enabled: root.currentPage === 0 && !backend.running
                        Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                        text: backend.running
                              ? (root.currentPage === 1 ? "构建中…" : "搜索中…")
                              : (root.currentPage === 1 ? "开始构建" : "开始搜索")
                        primary: true
                        onClicked: {
                            if (root.currentPage === 1) backend.startCacheBuild()
                            else backend.start()
                        }
                    }
                    AppButton {
                        opacity: root.currentPage === 0 ? 1 : 0
                        enabled: root.currentPage === 0 && backend.running
                        Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                        text: "取消"
                        onClicked: backend.cancel()
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 2
                color: Theme.line
                Rectangle {
                    width: parent.width * (backend.running ? backend.progress : 0)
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
        }
    }

    InfoOverlay {
        id: infoOverlay
        anchors.fill: parent
    }

    AboutOverlay {
        id: aboutOverlay
        anchors.fill: parent
    }

    GpuOverlay {
        id: gpuOverlay
    }

    ActivityDock {
        id: activityDock
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
    }

    Shortcut {
        sequence: "Ctrl+`"
        onActivated: activityDock.expanded = !activityDock.expanded
    }

    function syncTheme() {
        if (backend.settings.theme === "dark") Theme.dark = true
        else if (backend.settings.theme === "light") Theme.dark = false
    }

    Connections {
        target: backend
        function onSettingsChanged() { root.syncTheme() }
    }

    Component.onCompleted: {
        if (typeof initialWidth !== "undefined" && initialWidth > 0) width = initialWidth
        if (typeof initialHeight !== "undefined" && initialHeight > 0) height = initialHeight
        syncTheme()
        if (typeof initialAbout !== "undefined" && initialAbout > 0)
            aboutOverlay.opened = true
        if (typeof initialGpu !== "undefined" && initialGpu > 0)
            gpuOverlay.opened = true
        if (typeof initialInfo !== "undefined" && initialInfo > 0) {
            infoOverlay.title = "帮助与使用教程"
            infoOverlay.subtitle = "面向第一次使用的用户"
            infoOverlay.body = backend.helpHtml
            infoOverlay.richText = true
            infoOverlay.iconName = "help"
            infoOverlay.opened = true
        }
        if (typeof initialPage !== "undefined" && initialPage > 0)
            switchPage(initialPage)
        if (typeof initialActivity !== "undefined" && initialActivity > 0) {
            activityDock.expanded = true
            if (typeof initialActivityTab !== "undefined")
                activityDock.tab = initialActivityTab
        }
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
