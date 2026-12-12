import QtQuick
import QtQuick.Layouts
import SlimeFinder

Item {
    id: panel
    implicitHeight: 230
    implicitWidth: 208

    readonly property bool running: backend.searchRunning
    readonly property bool probing: backend.gpuProbing
    readonly property bool selectedGpu: backend.gpuEnabled
    readonly property bool available: backend.gpuAvailable
    readonly property bool activeGpu: running ? backend.searchUsesGpu : selectedGpu
    readonly property bool cpuRunning: running && !backend.searchUsesGpu
    readonly property bool gpuRunning: running && backend.searchUsesGpu
    readonly property bool unavailable: selectedGpu && !probing && !available
    property bool selfDemo: false
    property real fanAngle: 0
    property real heatPhase: 0
    property real heatOpacity: 0
    property color cpuColor: (cpuRunning || (running && !activeGpu)) ? Theme.amber : Theme.brand500
    property color gpuColor: unavailable ? Theme.muted : Theme.brand500

    Behavior on cpuColor { ColorAnimation { duration: 2200; easing.type: Easing.InOutQuad } }

    Timer {
        id: animTimer
        interval: 16
        repeat: true
        running: panel.gpuRunning || panel.selfDemo || panel.cpuRunning
        onTriggered: {
            if (panel.gpuRunning || panel.selfDemo)
                panel.fanAngle = (panel.fanAngle + 24) % 360
            if (panel.cpuRunning)
                panel.heatPhase += 0.08
        }
    }

    Timer {
        id: selfDemoTimer
        interval: 900
        repeat: false
        onTriggered: panel.selfDemo = false
    }

    Timer {
        id: heatDelayTimer
        interval: 1100
        repeat: false
        onTriggered: if (panel.cpuRunning) panel.heatOpacity = 1
    }

    onCpuRunningChanged: {
        if (cpuRunning) {
            heatDelayTimer.restart()
        } else {
            heatDelayTimer.stop()
            heatOpacity = 0
        }
    }
    onSelectedGpuChanged: {
        if (!running && selectedGpu) {
            selfDemo = true
            selfDemoTimer.restart()
        } else {
            selfDemo = false
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.topMargin: 8
        anchors.bottomMargin: 4
        spacing: 0

        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 112

            Item {
                id: cpuIcon
                anchors.centerIn: parent
                width: 112
                height: 106
                opacity: panel.activeGpu ? 0 : 1
                scale: panel.activeGpu ? 0.72 : 1
                Behavior on opacity { NumberAnimation { duration: 300; easing.type: Easing.OutCubic } }
                Behavior on scale { NumberAnimation { duration: 360; easing.type: Easing.OutCubic } }

                Rectangle {
                    id: cpuChip
                    anchors.centerIn: parent
                    anchors.verticalCenterOffset: 10
                    width: 44
                    height: 34
                    radius: 5
                    color: "transparent"
                    border.width: 1.6
                    border.color: panel.cpuColor
                    Behavior on border.color { ColorAnimation { duration: 2200 } }

                    Rectangle {
                        anchors.centerIn: parent
                        width: 17
                        height: 13
                        radius: 2
                        color: panel.cpuColor
                        opacity: panel.cpuRunning ? (0.55 + 0.45 * Math.abs(Math.sin(panel.heatPhase * 1.2))) : 0.9
                        Behavior on color { ColorAnimation { duration: 2200 } }
                    }
                }

                Repeater {
                    model: [
                        { x: -14, y: 0 }, { x: -3, y: 0 }, { x: 8, y: 0 },
                        { x: -14, y: 26 }, { x: -3, y: 26 }, { x: 8, y: 26 },
                        { x: -24, y: 0 }, { x: -24, y: 12 }, { x: 20, y: 0 }, { x: 20, y: 12 }
                    ]
                    Rectangle {
                        width: 7; height: 1.6; radius: 0.8
                        color: panel.cpuColor
                        opacity: 0.45
                        x: 55 + modelData.x
                        y: 48 + modelData.y
                        Behavior on color { ColorAnimation { duration: 2200 } }
                    }
                }

                Canvas {
                    id: heatCanvas
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: -2
                    width: 62
                    height: 30
                    opacity: panel.heatOpacity
                    Behavior on opacity { NumberAnimation { duration: 1500; easing.type: Easing.InOutQuad } }
                    onPaint: {
                        var ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        if (panel.heatOpacity <= 0.01) return
                        ctx.lineWidth = 1.6
                        ctx.lineCap = "round"
                        ctx.strokeStyle = Theme.amber
                        for (var i = 0; i < 3; i++) {
                            var baseX = 18 + i * 13
                            ctx.beginPath()
                            ctx.globalAlpha = (0.55 + 0.35 * Math.sin(panel.heatPhase + i * 1.7))
                            for (var k = 0; k <= 6; k++) {
                                var yy = 26 - k * 4
                                var xx = baseX + Math.sin(panel.heatPhase * 1.4 + k * 0.9 + i) * 2.4
                                if (k === 0) ctx.moveTo(xx, yy)
                                else ctx.lineTo(xx, yy)
                            }
                            ctx.stroke()
                        }
                    }
                }
            }

            Item {
                id: gpuIcon
                anchors.centerIn: parent
                width: 124
                height: 106
                opacity: panel.activeGpu ? 1 : 0
                scale: panel.activeGpu ? 1 : 0.72
                Behavior on opacity { NumberAnimation { duration: 300; easing.type: Easing.OutCubic } }
                Behavior on scale { NumberAnimation { duration: 360; easing.type: Easing.OutCubic } }

                Rectangle {
                    anchors.centerIn: parent
                    anchors.verticalCenterOffset: 3
                    width: 68
                    height: 36
                    radius: 5
                    color: "transparent"
                    border.width: 1.6
                    border.color: panel.gpuColor
                }

                Repeater {
                    model: 12
                    Rectangle {
                        width: 2.2; height: 5; radius: 0.6
                        color: "#C9A24A"
                        opacity: panel.unavailable ? 0.25 : 0.9
                        x: 40 + index * 4.5
                        y: 62
                    }
                }

                Canvas {
                    id: fanCanvas
                    width: 42; height: 42
                    anchors.centerIn: parent
                    anchors.verticalCenterOffset: 3
                    onPaint: {
                        var ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        ctx.save()
                        ctx.translate(width / 2, height / 2)
                        ctx.strokeStyle = panel.gpuColor
                        ctx.lineWidth = 1.4
                        ctx.beginPath()
                        ctx.arc(0, 0, 15, 0, Math.PI * 2)
                        ctx.stroke()
                        ctx.rotate(panel.fanAngle * Math.PI / 180)
                        ctx.fillStyle = panel.gpuColor
                        for (var i = 0; i < 4; i++) {
                            ctx.beginPath()
                            ctx.moveTo(0, 0)
                            ctx.quadraticCurveTo(9, -4, 13, 2)
                            ctx.quadraticCurveTo(7, 6, 0, 3)
                            ctx.closePath()
                            ctx.fill()
                            ctx.rotate(Math.PI / 2)
                        }
                        ctx.fillStyle = "#0A1710"
                        ctx.beginPath()
                        ctx.arc(0, 0, 2.6, 0, Math.PI * 2)
                        ctx.fill()
                        ctx.restore()
                    }
                }
            }

            // redraw driven by the timer
            Connections {
                target: panel
                function onFanAngleChanged() { fanCanvas.requestPaint() }
                function onGpuColorChanged() { fanCanvas.requestPaint() }
                function onHeatPhaseChanged() { heatCanvas.requestPaint() }
                function onHeatOpacityChanged() { heatCanvas.requestPaint() }
                function onCpuColorChanged() { heatCanvas.requestPaint() }
            }
        }

        Text {
            Layout.alignment: Qt.AlignHCenter
            text: panel.running
                  ? (panel.backendGpu ? "GPU 计算中" : "CPU 计算中")
                  : (panel.selectedGpu
                     ? (panel.unavailable ? "GPU 不可用" : (panel.probing ? "GPU 检测中…" : "GPU 模式"))
                     : "CPU 模式")
            color: panel.running && !panel.backendGpu ? "#FFE4C9"
                   : (panel.selectedGpu ? (panel.unavailable ? Theme.muted : Theme.brand500) : Theme.brand500)
            font.family: Theme.fontFamily
            font.pixelSize: 12
            font.weight: Font.DemiBold
            Behavior on color { ColorAnimation { duration: 500 } }
        }
        Text {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 2
            text: panel.running
                  ? (panel.backendGpu ? "gfx · 风扇全速" : "CPU 核心升温 · 正在计算")
                  : (panel.selectedGpu
                     ? (panel.unavailable ? "检测未通过 · 可切回 CPU" : "GPU 加速已开启 · 空闲")
                     : "使用 CPU 搜索 · 空闲")
            color: Theme.muted
            font.family: Theme.fontFamily
            font.pixelSize: 9
        }

        Item {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 8
            width: 100
            height: 22

            Text {
                anchors.verticalCenter: parent.verticalCenter
                x: 0
                text: "CPU"
                color: !panel.selectedGpu ? Theme.brand500 : Theme.faint
                font.family: Theme.fontFamily; font.pixelSize: 9
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                anchors.right: parent.right
                text: "GPU"
                color: panel.selectedGpu ? (panel.unavailable ? Theme.amber : Theme.brand500) : Theme.faint
                font.family: Theme.fontFamily; font.pixelSize: 9
            }
            Rectangle {
                id: modeSwitch
                width: 42; height: 21; radius: 11
                anchors.centerIn: parent
                color: panel.selectedGpu ? (panel.unavailable ? Theme.amberSoft : Theme.brand700)
                                          : (panel.cpuRunning ? Theme.amberSoft : Theme.brand800)
                border.width: 1
                border.color: panel.selectedGpu ? (panel.unavailable ? Theme.amber : Theme.brand600)
                                                 : (panel.cpuRunning ? Theme.amber : Theme.brand500)
                Behavior on color { ColorAnimation { duration: 260 } }
                Rectangle {
                    width: 15; height: 15; radius: 8
                    y: 2
                    x: panel.selectedGpu ? 24 : 2
                    color: panel.selectedGpu ? "#FFFFFF" : (panel.cpuRunning ? Theme.amber : Theme.brand500)
                    Behavior on x { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
                    Behavior on color { ColorAnimation { duration: 260 } }
                }
                MouseArea {
                    anchors.fill: parent
                    enabled: !panel.running
                    cursorShape: panel.running ? Qt.ArrowCursor : Qt.PointingHandCursor
                    onClicked: backend.gpuEnabled = !backend.gpuEnabled
                }
            }
        }

        Text {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 5
            text: panel.running ? "搜索中 · 模式已锁定" : "点击开关切换模式"
            color: Theme.faint
            font.family: Theme.fontFamily
            font.pixelSize: 8
        }
    }

    readonly property bool backendGpu: running ? backend.searchUsesGpu : selectedGpu
}
