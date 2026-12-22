import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: root

    property bool opened: false
    property var selected: ({})

    visible: opened || opacity > 0.001
    enabled: opened
    opacity: opened ? 1 : 0
    scale: opened ? 1 : 0.985
    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    z: 100

    function selectedCount() {
        let n = 0
        for (const k in selected) if (selected[k]) ++n
        return n
    }
    function selectedIndexes() {
        const out = []
        for (const k in selected) if (selected[k]) out.push(Number(k))
        return out
    }
    function toggle(index) {
        const copy = Object.assign({}, selected)
        copy[index] = !copy[index]
        selected = copy
    }
    function clearSelection() { selected = ({}) }
    function closeOverlay() {
        if (backend.cacheDownloadActive) backend.cancelCacheDownloads()
        if (backend.cacheManifestLoading) backend.cancelCacheManifest()
        opened = false
    }
    function fmtBytes(b) {
        if (b >= 1073741824) return (b / 1073741824).toFixed(2) + " GB"
        if (b >= 1048576) return (b / 1048576).toFixed(1) + " MB"
        return (b / 1024).toFixed(0) + " KB"
    }

    onOpenedChanged: {
        if (opened) selected = ({})
    }

    Rectangle {
        anchors.fill: parent
        color: "#00000066"
        MouseArea { anchors.fill: parent; onClicked: root.closeOverlay() }
    }

    Rectangle {
        anchors.centerIn: parent
        MouseArea {
            anchors.fill: parent
            z: -1
            onClicked: {}
        }

        width: Math.min(880, parent.width - 40)
        height: Math.min(620, parent.height - 40)
        radius: 16
        color: Theme.paper
        border.width: 1
        border.color: Theme.line

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 0
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 16
                AppIcon { name: "download"; iconSize: 18; tone: "auto" }
                Text {
                    text: backend.tr("下载官方缓存", backend.languageRevision); color: Theme.ink
                    font.family: Theme.fontFamily; font.pixelSize: 15; font.weight: Font.DemiBold
                }
                Text {
                    text: backend.tr("优先 R2 主源，失败自动切换镜像", backend.languageRevision); color: Theme.muted
                    font.family: Theme.fontFamily; font.pixelSize: 10
                }
                Item { Layout.fillWidth: true }
                AppButton {
                    iconName: "close"
                    small: true
                    onClicked: root.closeOverlay()
                }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 14
                spacing: 8
                AppButton {
                    text: backend.cacheManifestLoading ? backend.tr("获取中…", backend.languageRevision) : backend.tr("获取清单", backend.languageRevision)
                    iconName: "refresh"
                    small: true
                    busy: backend.cacheManifestLoading
                    enabled: !backend.cacheManifestLoading
                    onClicked: backend.loadCacheManifest()
                }
                Text {
                    text: backend.cacheManifestStatus
                    color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }
                AppButton { text: backend.tr("打开网盘", backend.languageRevision); iconName: "external"; small: true; onClicked: backend.openCacheNetdisk() }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                Text { text: backend.tr("范围", backend.languageRevision); color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10; Layout.fillWidth: true }
                Text { text: backend.tr("大小", backend.languageRevision); color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10; Layout.preferredWidth: 110 }
                Text { text: backend.tr("状态", backend.languageRevision); color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10; Layout.preferredWidth: 90 }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

            ListView {
                highlightFollowsCurrentItem: false
            currentIndex: -1
            highlightRangeMode: ListView.NoHighlightRange
                highlightMoveDuration: 0
                id: remoteList
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.leftMargin: 10
                Layout.rightMargin: 10
                clip: true
                model: backend.remoteCachePacks
                Item {
                    anchors.fill: parent
                    visible: remoteList.count === 0
                    ColumnLayout {
                        anchors.centerIn: parent
                        width: Math.min(420, parent.width - 30)
                        spacing: 10
                        AppIcon {
                            id: spinner
                            Layout.alignment: Qt.AlignHCenter
                            name: "refresh"
                            iconSize: 26
                            tone: "auto"
                            RotationAnimator on rotation {
                                from: 0; to: 360
                                duration: 900
                                loops: Animation.Infinite
                                running: backend.cacheManifestLoading
                            }
                            visible: backend.cacheManifestLoading
                        }
                        Text {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            text: backend.cacheManifestLoading
                                  ? backend.tr("正在获取 R2 缓存清单…", backend.languageRevision)
                                  : backend.tr("为避免频繁请求 R2，打开本页不会自动加载清单。", backend.languageRevision)
                            color: Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                        }
                        Text {
                            visible: !backend.cacheManifestLoading
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            text: backend.tr("如果 R2 下载较慢，也可以直接走网盘通道。", backend.languageRevision)
                            color: Theme.faint
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                        }
                        RowLayout {
                            Layout.alignment: Qt.AlignHCenter
                            spacing: 8
                            AppButton {
                                text: backend.cacheManifestLoading ? backend.tr("获取中…", backend.languageRevision) : backend.tr("获取清单", backend.languageRevision)
                                primary: true
                                iconName: "refresh"
                                busy: backend.cacheManifestLoading
                                enabled: !backend.cacheManifestLoading
                                onClicked: backend.loadCacheManifest()
                            }
                            AppButton {
                                text: backend.tr("打开网盘下载", backend.languageRevision)
                                iconName: "external"
                                onClicked: backend.openCacheNetdisk()
                            }
                        }
                    }
                }
                delegate: Rectangle {
                    width: ListView.view.width
                    height: 34
                    color: index % 2 === 0 ? "transparent" : Theme.surface2
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        spacing: 8
                        Rectangle {
                            width: 18; height: 18; radius: 4
                            color: root.selected[index] ? Theme.brand600 : Theme.surface
                            border.width: 1
                            border.color: root.selected[index] ? Theme.brand600 : Theme.lineStrong
                            AppIcon {
                                anchors.centerIn: parent
                                visible: root.selected[index] === true
                                name: "check"; iconSize: 11; tone: "white"
                            }
                            MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: root.toggle(index) }
                        }
                        Text {
                            text: modelData.name.length > 0 ? modelData.name : modelData.file
                            color: Theme.ink2; font.family: Theme.fontFamily; font.pixelSize: 11
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                        Text {
                            text: modelData.minX + ".." + modelData.maxX + ", " + modelData.minZ + ".." + modelData.maxZ
                            color: Theme.muted; font.family: "Consolas"; font.pixelSize: 10
                            Layout.preferredWidth: 170
                        }
                        Text {
                            text: root.fmtBytes(modelData.bytes)
                            color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10
                            Layout.preferredWidth: 80
                        }
                        Text {
                            text: backend.tr("可下载", backend.languageRevision); color: Theme.brand600
                            font.family: Theme.fontFamily; font.pixelSize: 10
                            Layout.preferredWidth: 64
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: root.toggle(index)
                        z: -1
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.margins: 14
                spacing: 6
                Rectangle {
                    Layout.fillWidth: true
                    height: 6
                    radius: 3
                    visible: backend.cacheDownloadActive || backend.cacheDownloadProgress > 0.01
                    color: Theme.line
                    Rectangle {
                        width: parent.width * backend.cacheDownloadProgress
                        height: parent.height
                        radius: 3
                        color: Theme.brand500
                        Behavior on width { NumberAnimation { duration: 180 } }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        text: backend.cacheDownloadStatus.length > 0
                              ? backend.cacheDownloadStatus
                              : (root.selectedCount() > 0 ? backend.tr("已选择 ", backend.languageRevision) + root.selectedCount() + backend.tr(" 个包", backend.languageRevision) : backend.tr("选择缓存包后开始下载", backend.languageRevision))
                        color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                    }
                    AppButton {
                        text: backend.tr("全选", backend.languageRevision)
                        small: true
                        ghost: true
                        enabled: remoteList.count > 0
                        onClicked: {
                            const all = {}
                            for (let i = 0; i < remoteList.count; ++i) all[i] = true
                            root.selected = all
                        }
                    }
                    AppButton {
                        text: backend.tr("清空选择", backend.languageRevision)
                        small: true
                        ghost: true
                        enabled: root.selectedCount() > 0
                        onClicked: root.clearSelection()
                    }
                    AppButton {
                        text: backend.cacheDownloadActive ? backend.tr("下载中…", backend.languageRevision) : backend.tr("下载选中", backend.languageRevision)
                        primary: true
                        enabled: !backend.cacheDownloadActive && root.selectedCount() > 0
                        onClicked: {
                            backend.downloadCachePacks(root.selectedIndexes())
                            root.clearSelection()
                        }
                    }
                    AppButton {
                        text: backend.tr("关闭", backend.languageRevision)
                        onClicked: root.closeOverlay()
                    }
                }
            }
        }
    }
}
