import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: root

    property bool opened: false
    property string currentVersion: Qt.application.version.length > 0
                                   ? Qt.application.version : "3.18.1.10"

    anchors.fill: parent
    visible: opened || opacity > 0.001
    enabled: opened
    opacity: opened ? 1 : 0
    scale: opened ? 1 : 0.985
    z: 132
    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

    onOpenedChanged: if (opened) backend.checkUpdate()

    Rectangle {
        anchors.fill: parent
        color: "#00000066"
        MouseArea { anchors.fill: parent; onClicked: root.opened = false }
    }

    Rectangle {
        anchors.centerIn: parent
        MouseArea {
            anchors.fill: parent
            z: -1
            onClicked: {}
        }

        width: 470
        height: 330
        radius: 16
        color: Theme.paper
        border.width: 1
        border.color: Theme.line

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 18
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                AppIcon { name: "update"; iconSize: 18; tone: "auto" }
                ColumnLayout {
                    spacing: 1
                    Text {
                        text: backend.tr("检查更新", backend.languageRevision); color: Theme.ink
                        font.family: Theme.fontFamily; font.pixelSize: 15; font.weight: Font.DemiBold
                    }
                    Text {
                        text: backend.tr("当前版本 v", backend.languageRevision) + root.currentVersion; color: Theme.muted
                        font.family: Theme.fontFamily; font.pixelSize: 10
                    }
                }
                Item { Layout.fillWidth: true }
                AppButton { iconName: "close"; small: true; onClicked: root.opened = false }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 140
                radius: 10
                color: Theme.surface2
                border.width: 1
                border.color: Theme.line

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 10
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        AppIcon {
                            visible: backend.updateChecking
                            name: "refresh"
                            iconSize: 16
                            tone: "auto"
                            RotationAnimator on rotation {
                                from: 0; to: 360; duration: 800; loops: Animation.Infinite
                                running: backend.updateChecking
                            }
                        }
                        Text {
                            text: backend.updateStatus.length > 0
                                  ? backend.updateStatus : backend.tr("点击「重新检查」获取最新版本。", backend.languageRevision)
                            color: backend.updateAvailable ? Theme.brand700 : Theme.muted
                            wrapMode: Text.WordWrap
                            font.family: Theme.fontFamily
                            font.pixelSize: 11
                            font.weight: backend.updateAvailable ? Font.DemiBold : Font.Normal
                            Layout.fillWidth: true
                        }
                    }
                    Text {
                        visible: backend.updateLatestVersion.length > 0
                        text: backend.tr("最新版本：v", backend.languageRevision) + backend.updateLatestVersion
                        color: Theme.ink2
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                    }
                    Item { Layout.fillHeight: true }
                    Text {
                        text: backend.tr("更新由 GitHub Releases 提供，下载后手动替换程序。", backend.languageRevision)
                        color: Theme.faint
                        wrapMode: Text.WordWrap
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                        Layout.fillWidth: true
                    }
                }
            }

            Item { Layout.fillHeight: true }
            RowLayout {
                Layout.fillWidth: true
                AppButton { text: backend.tr("打开 GitHub Releases", backend.languageRevision); small: true; onClicked: backend.openReleasePage() }
                Item { Layout.fillWidth: true }
                AppButton {
                    text: backend.updateChecking ? backend.tr("检查中…", backend.languageRevision) : backend.tr("重新检查", backend.languageRevision)
                    small: true
                    busy: backend.updateChecking
                    onClicked: backend.checkUpdate()
                }
                AppButton { text: backend.tr("关闭", backend.languageRevision); primary: true; onClicked: root.opened = false }
            }
        }
    }

    Shortcut {
        sequence: "Escape"; enabled: root.opened
        onActivated: root.opened = false
    }
}
