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
    readonly property bool cacheHit: running && backend.searchPrescanCacheHit
    readonly property bool activeGpu: running ? (backend.searchUsesGpu || (cacheHit && selectedGpu)) : selectedGpu
    readonly property bool cpuRunning: running && !backend.searchUsesGpu && !cacheHit
    readonly property bool gpuRunning: running && backend.searchUsesGpu
    readonly property bool unavailable: selectedGpu && !probing && !available
    property bool selfDemo: false
    readonly property bool compact: height < 200
    property real fanAngle: 0
    property real heatPhase: 0
    property real heatOpacity: 0
    property color cpuColor: (cpuRunning || (running && !activeGpu && !cacheHit)) ? Theme.amber : Theme.brand500
    property color gpuColor: unavailable ? Theme.muted : Theme.brand500

    Behavior on cpuColor { ColorAnimation { duration: 2200; easing.type: Easing.InOutQuad } }

    Timer {
        id: animTimer
        interval: 16
        repeat: true
        running: panel.gpuRunning || panel.selfDemo || panel.cpuRunning
        onTriggered: {
            if (panel.gpuRunning || panel.selfDemo)
                panel.fanAngle = (panel.fanAngle + 32) % 360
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
        anchors.topMargin: panel.compact ? 4 : 8
        anchors.bottomMargin: panel.compact ? 2 : 4
        spacing: 0

        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: panel.compact ? 86 : 112

            Item {
                id: cpuIcon
                anchors.centerIn: parent
                width: 96
                height: 82
                opacity: panel.activeGpu ? 0 : 1
                scale: panel.activeGpu ? 0.72 : 1
                Behavior on opacity { NumberAnimation { duration: 300; easing.type: Easing.OutCubic } }
                Behavior on scale { NumberAnimation { duration: 360; easing.type: Easing.OutCubic } }

                Canvas {
                    id: heatCanvas
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: 0
                    width: 70
                    height: 34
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
                            var baseX = 20 + i * 15
                            ctx.beginPath()
                            ctx.globalAlpha = (0.55 + 0.35 * Math.sin(panel.heatPhase + i * 1.7))
                            for (var k = 0; k <= 6; k++) {
                                var yy = 30 - k * 4
                                var xx = baseX + Math.sin(panel.heatPhase * 1.4 + k * 0.9 + i) * 2.4
                                if (k === 0) ctx.moveTo(xx, yy)
                                else ctx.lineTo(xx, yy)
                            }
                            ctx.stroke()
                        }
                    }
                }

                Rectangle {
                    id: cpuChip
                    anchors.centerIn: parent
                    width: 44
                    height: 30
                    radius: 5
                    color: "transparent"
                    border.width: 1.6
                    border.color: panel.cpuColor
                    Behavior on border.color { ColorAnimation { duration: 2200 } }

                    Rectangle {
                        anchors.centerIn: parent
                        width: 16
                        height: 11
                        radius: 2
                        color: panel.cpuColor
                        opacity: panel.cpuRunning ? (0.55 + 0.45 * Math.abs(Math.sin(panel.heatPhase * 1.2))) : 0.9
                        Behavior on color { ColorAnimation { duration: 2200 } }
                    }
                }

                Repeater {
                    model: [
                        { px: 32, py: 20, w: 6, h: 2 },
                        { px: 45, py: 20, w: 6, h: 2 },
                        { px: 58, py: 20, w: 6, h: 2 },
                        { px: 32, py: 58, w: 6, h: 2 },
                        { px: 45, py: 58, w: 6, h: 2 },
                        { px: 58, py: 58, w: 6, h: 2 },
                        { px: 15, py: 34, w: 2, h: 6 },
                        { px: 15, py: 48, w: 2, h: 6 },
                        { px: 79, py: 34, w: 2, h: 6 },
                        { px: 79, py: 52, w: 2, h: 6 }
                    ]
                    Rectangle {
                        x: modelData.px; y: modelData.py
                        width: modelData.w; height: modelData.h
                        radius: 1
                        color: panel.cpuColor
                        opacity: 0.5
                        Behavior on color { ColorAnimation { duration: 2200 } }
                    }
                }
            }

            Item {
                id: gpuIcon
                anchors.centerIn: parent
                width: 104
                height: 82
                opacity: panel.activeGpu ? 1 : 0
                scale: panel.activeGpu ? 1 : 0.72
                Behavior on opacity { NumberAnimation { duration: 300; easing.type: Easing.OutCubic } }
                Behavior on scale { NumberAnimation { duration: 360; easing.type: Easing.OutCubic } }

                Rectangle {
                    width: 64
                    height: 30
                    radius: 5
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: 20
                    color: "transparent"
                    border.width: 1.6
                    border.color: panel.gpuColor
                }

                Repeater {
                    model: 12
                    Rectangle {
                        width: 2.4
                        height: 5
                        radius: 0.6
                        color: "#C9A24A"
                        opacity: panel.unavailable ? 0.2 : 0.9
                        x: 23 + index * 4.7
                        y: 52
                    }
                }

                Canvas {
                    id: fanCanvas
                    width: 44
                    height: 44
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: 13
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
                  ? (panel.cacheHit ? backend.tr("缓存命中 · 轻量计算", backend.languageRevision)
                                    : (panel.backendGpu ? backend.tr("GPU 计算中", backend.languageRevision)
                                                        : backend.tr("CPU 计算中", backend.languageRevision)))
                  : (panel.selectedGpu
                     ? (panel.unavailable ? backend.tr("GPU 不可用", backend.languageRevision) : (panel.probing ? backend.tr("GPU 检测中…", backend.languageRevision) : backend.tr("GPU 模式", backend.languageRevision)))
                     : backend.tr("CPU 模式", backend.languageRevision))
            color: panel.running && !panel.backendGpu && !panel.cacheHit ? "#FFE4C9"
                   : (panel.selectedGpu ? (panel.unavailable ? Theme.muted : Theme.brand500) : Theme.brand500)
            font.family: Theme.fontFamily
            font.pixelSize: panel.compact ? 10 : 12
            font.weight: Font.DemiBold
            Behavior on color { ColorAnimation { duration: 500 } }
        }
        Text {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 2
            text: panel.running
                  ? (panel.cacheHit ? backend.tr("复用预筛与高度缓存 · 仅做轻量统计", backend.languageRevision)
                                    : (panel.backendGpu ? backend.tr("GPU 风扇全速", backend.languageRevision)
                                                        : backend.tr("CPU 核心升温 · 正在计算", backend.languageRevision)))
                  : (panel.selectedGpu
                     ? (panel.unavailable ? backend.tr("检测未通过 · 可切回 CPU", backend.languageRevision) : backend.tr("GPU 加速已开启 · 空闲", backend.languageRevision))
                     : backend.tr("使用 CPU 搜索 · 空闲", backend.languageRevision))
            color: Theme.muted
            font.family: Theme.fontFamily
            font.pixelSize: panel.compact ? 8 : 9
        }

        Item {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: panel.compact ? 4 : 8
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
                color: panel.selectedGpu ? (panel.unavailable ? Theme.amber : Theme.brand700)
                                          : (panel.cpuRunning ? Theme.brand700 : Theme.brand800)
                border.width: 1
                border.color: panel.selectedGpu ? (panel.unavailable ? Theme.amber : Theme.brand600)
                                                 : (panel.cpuRunning ? Theme.brand500 : Theme.brand500)
                Behavior on color { ColorAnimation { duration: 260 } }
                Rectangle {
                    width: 15; height: 15; radius: 8
                    y: 2
                    x: panel.selectedGpu ? 24 : 2
                    color: panel.selectedGpu ? "#FFFFFF" : (panel.cpuRunning ? "#F1F8F2" : Theme.brand500)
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
            text: panel.running ? backend.tr("搜索中 · 模式已锁定", backend.languageRevision) : backend.tr("点击开关切换模式", backend.languageRevision)
            color: Theme.faint
            font.family: Theme.fontFamily
            font.pixelSize: 8
        }
    }

    readonly property bool backendGpu: running ? backend.searchUsesGpu : selectedGpu
}
