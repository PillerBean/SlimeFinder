import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SlimeFinder

Item {
    id: root

    property bool opened: false
    property var cells: []
    property int brush: 2

    anchors.fill: parent
    visible: opened || opacity > 0.001
    enabled: opened
    opacity: opened ? 1 : 0
    scale: opened ? 1 : 0.985
    z: 118
    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
    Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

    function activeCount() {
        let n = 0
        for (let i = 0; i < cells.length; ++i) if (cells[i] !== 0) ++n
        return n
    }

    function sync() {
        const c = backend.patternCells
        cells = (c && c.length > 0) ? c.slice() : []
    }

    onOpenedChanged: if (opened) sync()

    Component.onCompleted: sync()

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

        width: Math.min(760, parent.width - 40)
        height: Math.min(650, parent.height - 40)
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
                AppIcon { name: "grid"; iconSize: 18; tone: "auto" }
                ColumnLayout {
                    spacing: 1
                    Text {
                        text: backend.tr("编辑图案", backend.languageRevision); color: Theme.ink
                        font.family: Theme.fontFamily; font.pixelSize: 15; font.weight: Font.DemiBold
                    }
                    Text {
                        text: backend.tr("大尺寸图案自动缩小显示；先选画笔颜色再点格子，右键清灰。", backend.languageRevision); color: Theme.muted
                        font.family: Theme.fontFamily; font.pixelSize: 10
                    }
                }
                Text {
                    text: backend.tr("有效格 ", backend.languageRevision) + root.activeCount()
                    color: Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                }
                Item { Layout.fillWidth: true }
                AppButton { iconName: "close"; small: true; onClicked: root.opened = false }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Field {
                    id: rowsField
                    label: backend.tr("行", backend.languageRevision); Layout.preferredWidth: 56; Layout.fillWidth: false
                    text: String(backend.patternRows)
                }
                Field {
                    id: colsField
                    label: backend.tr("列", backend.languageRevision); Layout.preferredWidth: 56; Layout.fillWidth: false
                    text: String(backend.patternCols)
                }
                AppButton {
                    text: backend.tr("应用规格", backend.languageRevision)
                    small: false
                    Layout.alignment: Qt.AlignTop
                    Layout.topMargin: 16
                    onClicked: {
                        backend.setPatternSize(
                            Math.max(1, Math.min(32, parseInt(rowsField.text) || 5)),
                            Math.max(1, Math.min(32, parseInt(colsField.text) || 5)))
                        root.sync()
                    }
                }
                Text { text: backend.tr("画笔", backend.languageRevision); color: Theme.faint; font.family: Theme.fontFamily; font.pixelSize: 9 }
                Repeater {
                    model: [0, 1, 2]
                    Rectangle {
                        width: 18; height: 18; radius: 4
                        color: modelData === 2 ? Theme.brand500
                               : (modelData === 1 ? Theme.surface : (Theme.dark ? "#34463A" : "#B7C4B4"))
                        border.width: root.brush === modelData ? 2 : 1
                        border.color: root.brush === modelData ? Theme.brand700 : Theme.line
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.brush = modelData
                        }
                    }
                }
                Item { Layout.fillWidth: true }
                Text {
                    text: backend.tr("方向固定", backend.languageRevision); color: Theme.ink2
                    font.family: Theme.fontFamily; font.pixelSize: 10
                }
                AppSwitch {
                    checked: backend.lockDirection
                    onToggled: backend.lockDirection = nextChecked
                }
                AppButton {
                    text: backend.tr("清空", backend.languageRevision)
                    small: true
                    ghost: true
                    onClicked: {
                        root.cells = []
                        backend.clearPattern()
                    }
                }
            }

            Rectangle {
                id: patternArea
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: 10
                color: Theme.surface2
                border.width: 1
                border.color: Theme.line
                clip: true

                    readonly property int gap: 3
                    readonly property int cellSize: Math.max(8, Math.min(30, Math.floor(Math.min(
                        (width - 20 - (backend.patternCols - 1) * gap) / Math.max(1, backend.patternCols),
                        (height - 20 - (backend.patternRows - 1) * gap) / Math.max(1, backend.patternRows)))))

                    Grid {
                        id: patternGrid
                        anchors.centerIn: parent
                        columns: backend.patternCols
                        spacing: patternArea.gap

                        Repeater {
                            model: backend.patternCells
                            delegate: Rectangle {
                                property int state: index >= 0 && index < root.cells.length
                                                      ? root.cells[index] : modelData
                                width: patternArea.cellSize
                                height: patternArea.cellSize
                                radius: Math.max(2, Math.min(5, width / 6))
                                color: state === 2 ? Theme.brand500
                                       : (state === 1 ? Theme.surface
                                                      : (Theme.dark ? "#34463A" : "#B7C4B4"))
                                border.width: 1
                                border.color: state === 2 ? Theme.brand600
                                              : (state === 1 ? Theme.line
                                                             : (Theme.dark ? "#43594A" : "#B9C8B7"))
                                Behavior on color { ColorAnimation { duration: 90 } }
                            }
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            const cs = patternArea.cellSize
                            const gap = patternArea.gap
                            const cols = backend.patternCols
                            const rows = backend.patternRows
                            const gw = cols * cs + (cols - 1) * gap
                            const gh = rows * cs + (rows - 1) * gap
                            const ox = (patternArea.width - gw) / 2
                            const oy = (patternArea.height - gh) / 2
                            const col = Math.floor((mouse.x - ox) / (cs + gap))
                            const row = Math.floor((mouse.y - oy) / (cs + gap))
                            if (col < 0 || row < 0 || col >= cols || row >= rows) return
                            const cellX = ox + col * (cs + gap)
                            const cellY = oy + row * (cs + gap)
                            if (mouse.x > cellX + cs || mouse.y > cellY + cs) return
                            const index = row * cols + col
                            const current = (index < root.cells.length ? root.cells[index] : backend.patternCells[index]) || 0
                            const next = mouse.button === Qt.RightButton ? 0 : root.brush
                            const c = root.cells.slice()
                            c[index] = next
                            root.cells = c
                            backend.setPatternCell(row, col, next)
                        }
                    }
                }

            RowLayout {
                Layout.fillWidth: true
                Text {
                    text: backend.tr("格子：", backend.languageRevision) + backend.patternCols + " × " + backend.patternRows
                    color: Theme.muted; font.family: Theme.fontFamily; font.pixelSize: 10
                    Layout.fillWidth: true
                }
                Text {
                    text: backend.tr("也可在命令终端使用 pattern 命令", backend.languageRevision)
                    color: Theme.faint; font.family: Theme.fontFamily; font.pixelSize: 9
                }
                AppButton { text: backend.tr("完成", backend.languageRevision); primary: true; onClicked: root.opened = false }
            }
        }
    }

    Shortcut {
        sequence: "Escape"; enabled: root.opened
        onActivated: root.opened = false
    }
}
