import QtQuick
import QtQuick.Layouts
import QtQuick.Dialogs
import SlimeFinder

Item {
    id: page

    MouseArea {
        anchors.fill: parent
        z: -1
        onClicked: page.forceActiveFocus()
        onWheel: wheel.accepted = false
    }

    property int tab: 0
    property int selectedIndex: -1

    onTabChanged: {
        packList.opacity = 0
        prescanList.opacity = 0
        tabFade.restart()
    }

    ParallelAnimation {
        id: tabFade
        NumberAnimation { target: packList; property: "opacity"; to: 1; duration: 180; easing.type: Easing.OutCubic }
        NumberAnimation { target: prescanList; property: "opacity"; to: 1; duration: 180; easing.type: Easing.OutCubic }
    }

    function packsForTab() {
        const src = tab === 0 ? "downloaded" : "local"
        const out = []
        const all = backend.cachePacks
        for (let i = 0; i < all.length; ++i)
            if (all[i].source === src) out.push(all[i])
        return out
    }

    function localMB() {
        let b = 0
        const all = backend.cachePacks
        for (let i = 0; i < all.length; ++i) b += all[i].bytes
        return (b / 1048576).toFixed(1)
    }

    function fmtBytes(b) {
        if (b >= 1073741824) return (b / 1073741824).toFixed(2) + " GB"
        if (b >= 1048576) return (b / 1048576).toFixed(1) + " MB"
        return (b / 1024).toFixed(0) + " KB"
    }

    function rangeText(e) {
        return e.minX + ".." + e.maxX + ", " + e.minZ + ".." + e.maxZ
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.pageMargin
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            ColumnLayout {
                spacing: 2
                Text {
                    text: backend.tr("缓存中心", backend.languageRevision)
                    color: Theme.ink
                    font.family: Theme.fontFamily
                    font.pixelSize: 21
                    font.weight: Font.DemiBold
                }
                Text {
                    text: backend.tr("优先下载官方缓存；也可以按范围本地构建。下载包与本地构建互不覆盖。", backend.languageRevision)
                    color: Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                }
            }
            Item { Layout.fillWidth: true }
            AppButton { text: backend.tr("打开缓存目录", backend.languageRevision); small: true; onClicked: backend.openCacheDir() }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 94
            radius: 14
            color: Theme.brand50
            border.width: 1
            border.color: Qt.rgba(Theme.brand500.r, Theme.brand500.g, Theme.brand500.b, 0.28)

            RowLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 13
                Rectangle {
                    width: 46; height: 46; radius: 13
                    color: Theme.brand700
                    AppIcon {
                        anchors.centerIn: parent
                        name: "download"
                        iconSize: 24
                        tone: "white"
                    }
                }
                ColumnLayout {
                    spacing: 3
                    RowLayout {
                        spacing: 7
                        Text {
                            text: backend.tr("下载官方缓存", backend.languageRevision)
                            color: Theme.ink
                            font.family: Theme.fontFamily
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }
                        Text {
                            text: backend.tr("优先推荐", backend.languageRevision)
                            color: Theme.brand700
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                        }
                    }
                    Text {
                        text: backend.tr("免扫描、免等待；下载包独立存放，不占用本地构建上限。", backend.languageRevision)
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                    Text {
                        text: backend.tr("已加载 ", backend.languageRevision) + backend.cachePacks.length + backend.tr(" 个缓存包 · ", backend.languageRevision) + page.localMB() + " MB"
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                    }
                }
                Item { Layout.fillWidth: true }
                AppButton { text: backend.tr("下载官方缓存", backend.languageRevision); primary: true; onClicked: downloadOverlay.opened = true }
                AppButton { text: backend.tr("导入网盘缓存", backend.languageRevision); onClicked: zipDialog.open() }
            }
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
                spacing: 10

                AppCard {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 300
                    title: backend.tr("本地构建", backend.languageRevision)
                    hint: ""

                    Field {
                        id: buildRadius
                        label: backend.tr("范围大小", backend.languageRevision)
                        unit: backend.tr("区块", backend.languageRevision)
                        text: String(backend.cacheBuildRadius)
                        onEditingFinished: backend.cacheBuildRadius = parseInt(text) || backend.cacheBuildRadius
                    }
                    Field {
                        id: buildMax
                        label: backend.tr("构建大小上限", backend.languageRevision)
                        unit: "MB"
                        text: String(backend.settings.cacheMaxMB)
                        onEditingFinished: backend.setSetting("cacheMaxMB", parseInt(text) || 5120)
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 90
                        radius: 9
                        color: Theme.surface2
                        border.width: 1
                        border.color: Theme.line
                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 9
                            spacing: 4
                            RowLayout {
                                Text { text: backend.tr("预计位图", backend.languageRevision); color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10 }
                                Item { Layout.fillWidth: true }
                                Text {
                                    text: "≈ " + Math.max(1, Math.round(backend.cacheBuildRadius * backend.cacheBuildRadius * 4 / 8 / 1048576)) + " MB"
                                    color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 10; font.weight: Font.DemiBold
                                }
                            }
                            RowLayout {
                                Text { text: backend.tr("容量上限", backend.languageRevision); color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10 }
                                Item { Layout.fillWidth: true }
                                Text {
                                    text: backend.settings.cacheMaxMB + " MB"
                                    color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 10; font.weight: Font.DemiBold
                                }
                            }
                            Text {
                                text: backend.running ? (backend.stage.length > 0 ? backend.stage : backend.tr("构建中…", backend.languageRevision)) : backend.tr("尚未构建 · 每段完成即写入磁盘", backend.languageRevision)
                                color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10
                                Layout.fillWidth: true
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        AppButton {
                            text: backend.running ? backend.tr("构建中…", backend.languageRevision) : backend.tr("开始构建", backend.languageRevision)
                            primary: true
                            busy: backend.running
                            enabled: !backend.running
                            onClicked: backend.startCacheBuild()
                        }
                        AppButton { text: backend.tr("取消", backend.languageRevision); enabled: backend.running; onClicked: backend.cancel() }
                        Item { Layout.fillWidth: true }
                    }
                }

                Item { Layout.fillHeight: true }
            }

            AppCard {
                Layout.fillWidth: true
                Layout.fillHeight: true
                title: backend.tr("缓存管理", backend.languageRevision)
                hint: backend.tr("下载包优先，本地构建包独立管理", backend.languageRevision)
                tag: backend.tr("总计 ", backend.languageRevision) + backend.cachePacks.length + backend.tr(" 个包", backend.languageRevision)

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 16
                    Repeater {
                        model: [
                            { label: backend.tr("下载缓存", backend.languageRevision), count: page.packsForTabCount("downloaded") },
                            { label: backend.tr("本地缓存", backend.languageRevision), count: page.packsForTabCount("local") },
                            { label: backend.tr("预扫描缓存", backend.languageRevision), count: backend.prescanCaches.length }
                        ]
                        Text {
                            text: modelData.label + "  " + modelData.count
                            color: index === page.tab ? Theme.brand700 : Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 12
                            font.weight: index === page.tab ? Font.DemiBold : Font.Normal
                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: page.tab = index
                            }
                        }
                    }
                    Item { Layout.fillWidth: true }
                    AppButton {
                        text: backend.tr("刷新", backend.languageRevision); small: true
                        onClicked: page.tab === 2 ? backend.refreshPrescan() : backend.refreshCache()
                    }
                    AppButton {
                        text: backend.tr("删除选中", backend.languageRevision)
                        small: true
                        visible: page.tab !== 2
                        enabled: page.selectedIndex >= 0
                        onClicked: {
                            const packs = page.packsForTab()
                            if (page.selectedIndex >= 0 && page.selectedIndex < packs.length)
                                backend.removeCachePack(packs[page.selectedIndex].file)
                            page.selectedIndex = -1
                        }
                    }
                    AppButton {
                        text: backend.tr("清空缓存", backend.languageRevision); small: true
                        visible: page.tab !== 2
                        onClicked: backend.clearCachePacks()
                    }
                    AppButton {
                        text: backend.tr("打开目录", backend.languageRevision); small: true; visible: page.tab === 2
                        onClicked: backend.openPrescanDir()
                    }
                    AppButton {
                        text: backend.tr("清空预扫描", backend.languageRevision); small: true; visible: page.tab === 2
                        onClicked: backend.clearPrescanCaches()
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 30
                    color: Theme.surface2
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10; anchors.rightMargin: 10
                        Text { text: page.tab === 2 ? backend.tr("文件 / 版本", backend.languageRevision) : backend.tr("范围", backend.languageRevision); color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10; Layout.fillWidth: true }
                        Text { text: backend.tr("大小", backend.languageRevision); color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10; Layout.preferredWidth: 78 }
                        Text { text: backend.tr("创建时间", backend.languageRevision); color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10; Layout.preferredWidth: 130 }
                    }
                }

                ListView {
                    highlightFollowsCurrentItem: false
            currentIndex: -1
            highlightRangeMode: ListView.NoHighlightRange
                    highlightMoveDuration: 0
                    id: packList
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    visible: page.tab !== 2
                    model: page.packsForTab()
                    add: Transition {
                        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 180; easing.type: Easing.OutCubic }
                    }
                    delegate: Rectangle {
                        id: packRow
                        width: ListView.view.width
                        height: 34
                        property bool hovered: packHover.hovered
                        color: index === page.selectedIndex ? Theme.amberSoft
                               : (hovered ? Theme.surfaceHover
                                          : (index % 2 === 0 ? Theme.surface : Theme.surface2))
                        Behavior on color { ColorAnimation { duration: 120 } }
                        HoverHandler { id: packHover }
                        Rectangle {
                            visible: index === page.selectedIndex
                            width: 3; height: parent.height; color: Theme.amber
                        }
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 10; anchors.rightMargin: 10
                            Text {
                                text: page.rangeText(modelData)
                                color: Theme.ink2
                                font.family: Theme.fontFamily
                                font.pixelSize: 11
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                            }
                            Text {
                                text: page.fmtBytes(modelData.bytes)
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                Layout.preferredWidth: 78
                            }
                            Text {
                                text: modelData.createdAt > 0
                                      ? Qt.formatDateTime(new Date(modelData.createdAt * 1000), "yyyy-MM-dd HH:mm")
                                      : "—"
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                Layout.preferredWidth: 130
                            }
                            AppButton {
                                text: backend.tr("删除", backend.languageRevision)
                                small: true
                                ghost: true
                                onClicked: backend.removeCachePack(modelData.file)
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: page.selectedIndex = index
                        }
                    }
                    Text {
                        anchors.centerIn: parent
                        visible: packList.count === 0
                        text: page.tab === 0 ? backend.tr("还没有下载缓存。点击上方“下载官方缓存”。", backend.languageRevision) : backend.tr("还没有本地构建缓存。", backend.languageRevision)
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                }

                ListView {
                    highlightFollowsCurrentItem: false
                    highlightMoveDuration: 0
                    id: prescanList
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    visible: page.tab === 2
                    model: backend.prescanCaches
                    add: Transition {
                        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 180; easing.type: Easing.OutCubic }
                    }
                    delegate: Rectangle {
                        id: prescanRow
                        width: ListView.view.width
                        height: 38
                        property bool hovered: prescanHover.hovered
                        color: hovered ? Theme.surfaceHover
                               : (index % 2 === 0 ? Theme.surface : Theme.surface2)
                        Behavior on color { ColorAnimation { duration: 120 } }
                        HoverHandler { id: prescanHover }
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            spacing: 8
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0
                                Text {
                                    text: modelData.name
                                    color: Theme.ink2
                                    font.family: "Consolas"
                                    font.pixelSize: 10
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }
                                Text {
                                    text: (modelData.appVersion ? "v" + modelData.appVersion : backend.tr("未知版本", backend.languageRevision)) +
                                          (modelData.gameVersion ? " · " + modelData.gameVersion : "")
                                    color: Theme.faint
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 9
                                }
                            }
                            Text {
                                text: page.fmtBytes(modelData.bytes)
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                Layout.preferredWidth: 78
                            }
                            Text {
                                text: modelData.modified > 0
                                      ? Qt.formatDateTime(new Date(modelData.modified * 1000), "yyyy-MM-dd HH:mm")
                                      : "—"
                                color: Theme.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: 10
                                Layout.preferredWidth: 130
                            }
                            AppButton {
                                text: backend.tr("删除", backend.languageRevision); small: true; ghost: true
                                onClicked: backend.deletePrescan(modelData.file)
                            }
                        }
                    }
                    Text {
                        anchors.centerIn: parent
                        visible: prescanList.count === 0
                        text: backend.tr("没有预扫描缓存。", backend.languageRevision)
                        color: Theme.muted
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                    }
                }
            }
        }
    }

    CacheDownloadOverlay {
        id: downloadOverlay
        anchors.fill: parent
    }

    FileDialog {
        id: zipDialog
        title: backend.tr("导入网盘缓存 ZIP", backend.languageRevision)
        nameFilters: [backend.tr("缓存压缩包 (*.zip)", backend.languageRevision), backend.tr("所有文件 (*.*)", backend.languageRevision)]
        onAccepted: backend.importCacheZip(selectedFile.toString())
    }

    Component.onCompleted: {
        if (typeof initialDownload !== "undefined" && initialDownload > 0)
            downloadOverlay.opened = true
    }

    function packsForTabCount(source) {
        let n = 0
        const all = backend.cachePacks
        for (let i = 0; i < all.length; ++i) if (all[i].source === source) ++n
        return n
    }
}
