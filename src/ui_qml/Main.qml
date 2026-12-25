import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Layouts
import SlimeFinder

Window {
    id: root

    width: 1280
    height: 860
    minimumWidth: 1000
    minimumHeight: 650
    visible: true
    title: "SlimeFinder v3.18.4.0"
    color: Theme.paper

    property string fsMode: backend.settings.fullscreenMode

    onClosing: function(close) {
        // 关闭窗口 = 取消并等待后台搜索/构建，避免留下后台进程。
        backend.shutdown()
    }

    function toggleFullscreen() {
        if (backend.settings.fullscreenMode === "fullscreen") {
            backend.setSetting("fullscreenMode", "windowed")
            backend.applyFullscreen(false)
        } else {
            backend.setSetting("fullscreenMode", "fullscreen")
            backend.applyFullscreen(true)
        }
    }

    onFsModeChanged: {
        if (fsMode === "fullscreen" && visibility !== Window.FullScreen)
            showFullScreen()
        else if (fsMode !== "fullscreen" && visibility === Window.FullScreen)
            showMaximized()
    }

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
                    Image {
                        width: 34; height: 34
                        source: "qrc:/icons/brand-mark.svg"
                        sourceSize.width: 68
                        sourceSize.height: 68
                        fillMode: Image.PreserveAspectFit
                        smooth: true
                    }
                    ColumnLayout {
                        spacing: 0
                        Text {
                            text: "SlimeFinder"; color: "#F1F8F2"
                            font.family: Theme.fontFamily; font.pixelSize: 14; font.weight: Font.DemiBold
                        }
                        Text {
                            text: backend.tr("史莱姆区块查找器", backend.languageRevision); color: "#9DB5A3"
                            font.family: Theme.fontFamily; font.pixelSize: 9
                        }
                    }
                }

                Text {
                    text: backend.tr("工作区", backend.languageRevision); color: "#718A77"
                    font.family: Theme.fontFamily; font.pixelSize: 9
                    leftPadding: 8; bottomPadding: 4
                }

                Repeater {
                    model: [
                        { title: backend.tr("搜索工作台", backend.languageRevision), iconName: "search" },
                        { title: backend.tr("缓存中心", backend.languageRevision), iconName: "cache" },
                        { title: backend.tr("设置", backend.languageRevision), iconName: "settings" }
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

                HardwareActivityPanel {
                    Layout.fillWidth: true
                    // 最小窗口下给底部菜单留空间；正常高度保持设计值 230。
                    Layout.preferredHeight: Math.min(230, Math.max(150, sidebar.height - 470))
                    Layout.minimumHeight: 150
                    Layout.leftMargin: 2
                    Layout.rightMargin: 2
                }

                Item { Layout.fillHeight: true }

                Text {
                    text: backend.resourceText.length > 0 ? backend.resourceText : "CPU — · GPU — · RAM —"
                    color: "#6E8474"; font.family: Theme.fontFamily; font.pixelSize: 9
                    leftPadding: 8
                }
                Rectangle { Layout.fillWidth: true; height: 1; color: "#2B4936" }

                Rectangle {
                    Layout.fillWidth: true; height: 30; radius: 7
                    color: helpMouse.containsMouse ? "#1C3324" : "transparent"
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 9; anchors.rightMargin: 9
                        AppIcon { name: "help"; iconSize: 14; tone: "muted" }
                        Text { text: backend.tr("帮助与教程", backend.languageRevision); color: "#A8B9AB"; font.family: Theme.fontFamily; font.pixelSize: 11; Layout.fillWidth: true }
                    }
                    MouseArea { id: helpMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: {
                        infoOverlay.title = backend.tr("帮助与使用教程", backend.languageRevision)
                        infoOverlay.subtitle = backend.tr("面向第一次使用的用户", backend.languageRevision)
        infoOverlay.body = backend.helpHtml
        infoOverlay.richText = true
        infoOverlay.iconName = "help"
        infoOverlay.showTelemetrySwitch = false
        infoOverlay.opened = true
                    } }
                }
                Rectangle {
                    Layout.fillWidth: true; height: 30; radius: 7
                    color: gpuMouse.containsMouse ? "#1C3324" : "transparent"
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 9; anchors.rightMargin: 9
                        AppIcon { name: "target"; iconSize: 14; tone: "muted" }
                        Text { text: backend.tr("GPU 状态", backend.languageRevision); color: "#A8B9AB"; font.family: Theme.fontFamily; font.pixelSize: 11; Layout.fillWidth: true }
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
                        Text { text: backend.tr("关于 SlimeFinder", backend.languageRevision); color: "#A8B9AB"; font.family: Theme.fontFamily; font.pixelSize: 11; Layout.fillWidth: true }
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
                        Text { text: backend.tr("检查更新", backend.languageRevision); color: "#A8B9AB"; font.family: Theme.fontFamily; font.pixelSize: 11; Layout.fillWidth: true }
                    }
                    MouseArea { id: updateMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: updateOverlay.opened = true }
                }
                Rectangle {
                    Layout.fillWidth: true; height: 30; radius: 7
                    color: themeMouse.containsMouse ? "#1C3324" : "transparent"
                    Text {
                        anchors.left: parent.left; anchors.leftMargin: 9
                        anchors.verticalCenter: parent.verticalCenter
                        text: Theme.dark ? backend.tr("切换浅色主题", backend.languageRevision) : backend.tr("切换深色主题", backend.languageRevision)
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
                    text: "v" + Qt.application.version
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
                        text: backend.tr("工作台  /  ", backend.languageRevision) + [backend.tr("搜索", backend.languageRevision), backend.tr("缓存", backend.languageRevision), backend.tr("设置", backend.languageRevision)][root.currentPage]
                        color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 11
                    }
                    Item { Layout.fillWidth: true }

                    AppButton {
                        iconName: "terminal"
                        small: true
                        ghost: true
                        onClicked: activityDock.expanded = !activityDock.expanded
                        ToolTip.visible: hovered
                        ToolTip.text: backend.tr("活动与日志（Ctrl+`）", backend.languageRevision)
                    }
                    AppButton {
                        iconName: "fit"
                        small: true
                        ghost: true
                        onClicked: root.toggleFullscreen()
                        ToolTip.visible: hovered
                        ToolTip.text: backend.tr("全屏切换（F11）", backend.languageRevision)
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
        onShowInfo: function(title, subtitle, body, richText) {
            infoOverlay.title = title
            infoOverlay.subtitle = subtitle
            infoOverlay.body = body
        infoOverlay.richText = richText
        infoOverlay.iconName = "info"
        infoOverlay.showTelemetrySwitch = false
        infoOverlay.opened = true
    }
    onShowTelemetry: function(title, subtitle, body, richText) {
        infoOverlay.title = title
        infoOverlay.subtitle = subtitle
        infoOverlay.body = body
        infoOverlay.richText = richText
        infoOverlay.iconName = "info"
        infoOverlay.showTelemetrySwitch = true
        infoOverlay.opened = true
    }
    }

    GpuOverlay {
        id: gpuOverlay
    }

    UpdateOverlay {
        id: updateOverlay
    }

    ActivityDock {
        id: activityDock
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.rightMargin: 12
        anchors.bottomMargin: 12
        width: Math.min(520, root.width - sidebar.width - 24)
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
        function onSessionChanged() {
            if (typeof sessionTraceEnabled !== "undefined" && sessionTraceEnabled) {
                console.log("QML_SESSION", backend.sessionPhase, backend.sessionBackend,
                            backend.sessionDeterminate, backend.sessionProgress.toFixed(3))
                if (backend.sessionPhase === "completed" || backend.sessionPhase === "empty")
                    console.log("QML_RESULT", backend.sessionPhase, backend.resultCount)
            }
        }
    }

    Component.onCompleted: {
        if (typeof initialWidth !== "undefined" && initialWidth > 0) width = initialWidth
        if (typeof initialHeight !== "undefined" && initialHeight > 0) height = initialHeight
        syncTheme()
        if (typeof sessionTraceEnabled !== "undefined" && sessionTraceEnabled)
            console.log("QML_SESSION", backend.sessionPhase, backend.sessionBackend,
                        backend.sessionDeterminate, backend.sessionProgress.toFixed(3))
        if (backend.settings.fullscreenMode === "fullscreen") showFullScreen()
        if (typeof initialAbout !== "undefined" && initialAbout > 0)
            aboutOverlay.opened = true
        if (typeof initialGpu !== "undefined" && initialGpu > 0)
            gpuOverlay.opened = true
        if (typeof initialUpdate !== "undefined" && initialUpdate > 0)
            updateOverlay.opened = true
        if (typeof initialInfo !== "undefined" && initialInfo > 0) {
            infoOverlay.title = backend.tr("帮助与使用教程", backend.languageRevision)
            infoOverlay.subtitle = backend.tr("面向第一次使用的用户", backend.languageRevision)
            infoOverlay.body = backend.helpHtml
            if (initialInfo === 2) {
                infoOverlay.title = backend.tr("联系与鸣谢", backend.languageRevision)
                infoOverlay.subtitle = backend.tr("反馈渠道与贡献者", backend.languageRevision)
                infoOverlay.body = backend.contactHtml + backend.creditsHtml
                infoOverlay.iconName = "info"
            } else {
                infoOverlay.iconName = "help"
            }
            infoOverlay.richText = true
            infoOverlay.showTelemetrySwitch = false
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
