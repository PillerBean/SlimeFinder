import QtQuick
import QtQuick.Layouts
import QtQuick.Controls
import SlimeFinder

Item {
    id: page

    MouseArea {
        anchors.fill: parent
        z: -1
        onClicked: page.forceActiveFocus()
        onWheel: wheel.accepted = false
    }

    property int section: 0

    onSectionChanged: {
        settingsScroll.opacity = 0
        sectionFade.restart()
    }
    NumberAnimation {
        id: sectionFade
        target: settingsScroll
        property: "opacity"
        to: 1
        duration: 180
        easing.type: Easing.OutCubic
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
                    text: "设置"
                    color: Theme.ink
                    font.family: Theme.fontFamily
                    font.pixelSize: 21
                    font.weight: Font.DemiBold
                }
                Text {
                    text: "常用设置优先展示；修改后自动生效，无需点“应用”。"
                    color: Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                }
            }
            Item { Layout.fillWidth: true }
            Text {
                text: "已自动保存"
                color: Theme.brand600
                font.family: Theme.fontFamily
                font.pixelSize: 10
            }
            AppButton { text: "恢复所有设置"; onClicked: backend.resetSettings() }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 10

            AppCard {
                Layout.preferredWidth: 210
                Layout.minimumWidth: 210
                Layout.maximumWidth: 210
                Layout.fillHeight: true
                title: "设置分类"

                Repeater {
                    model: ["通用", "搜索", "缓存", "日志", "高级"]
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        radius: 7
                        color: index === page.section ? Theme.brand50 : "transparent"
                        Text {
                            anchors.left: parent.left
                            anchors.leftMargin: 9
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData
                            color: index === page.section ? Theme.brand700 : Theme.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: 12
                            font.weight: index === page.section ? Font.DemiBold : Font.Normal
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: page.section = index
                        }
                    }
                }
                Item { Layout.fillHeight: true }
            }

            Flickable {
                id: settingsScroll
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                contentHeight: settingsColumn.height
                flickableDirection: Flickable.VerticalFlick

                Behavior on contentY { SmoothedAnimation { velocity: 1400 } }

                WheelHandler {
                    onWheel: (event) => {
                        const maxY = Math.max(0, settingsScroll.contentHeight - settingsScroll.height)
                        settingsScroll.contentY = Math.max(0, Math.min(maxY,
                            settingsScroll.contentY - event.angleDelta.y * 0.55))
                        event.accepted = true
                    }
                }

                ColumnLayout {
                    id: settingsColumn
                    width: parent.width
                    spacing: 10

                    AppCard {
                        visible: page.section === 0
                        Layout.fillWidth: true
                        title: "界面行为"
                        hint: "影响日常操作手感"

                        SettingsRow {
                            title: "滚轮调整数值"
                            hint: "开启后滚轮会修改输入框数值"
                            AppSwitch {
                                checked: backend.settings.wheelAdjust
                                onToggled: backend.setSetting("wheelAdjust", checked)
                            }
                        }
                        SettingsRow {
                            title: "界面语言"
                            hint: "多语言将在后续版本开放"
                            AppComboBox {
                                width: 150
                                enabled: false
                                model: ["简体中文", "English（暂未开放）"]
                                currentIndex: 0
                            }
                        }
                        SettingsRow {
                            title: "全屏方式"
                            hint: "F11 切换全屏时使用的显示方式"
                            AppComboBox {
                                width: 150
                                model: ["无边框全屏", "窗口最大化"]
                                currentIndex: backend.settings.fullscreenMode === "fullscreen" ? 0 : 1
                                onActivated: {
                                    backend.setSetting("fullscreenMode", index === 0 ? "fullscreen" : "windowed")
                                    backend.applyFullscreen(index === 0)
                                }
                            }
                        }
                        SettingsRow {
                            title: "记住窗口大小"
                            hint: "下次启动恢复当前窗口尺寸"
                            AppSwitch {
                                checked: backend.settings.rememberWindow
                                onToggled: backend.setSetting("rememberWindow", checked)
                            }
                        }
                        SettingsRow {
                            title: "需要重启的设置自动重启"
                            hint: "修改日志目录等重启项时自动重启程序"
                            AppSwitch {
                                checked: backend.settings.autoRestart
                                onToggled: backend.setSetting("autoRestart", checked)
                            }
                        }
                    }

                    AppCard {
                        visible: page.section === 0
                        Layout.fillWidth: true
                        title: "外观"
                        hint: "浅色 / 深色 / 跟随系统"

                        SettingsRow {
                            title: "主题"
                            hint: "浅色 / 深色 / 跟随系统"
                            AppComboBox {
                                width: 150
                                model: ["跟随系统", "浅色", "深色"]
                                currentIndex: backend.settings.theme === "system" ? 0 : (backend.settings.theme === "light" ? 1 : 2)
                                onActivated: {
                                    backend.setSetting("theme", index === 0 ? "system" : (index === 1 ? "light" : "dark"))
                                    if (index === 1) Theme.dark = false
                                    if (index === 2) Theme.dark = true
                                }
                            }
                        }
                        SettingsRow {
                            title: "完成后提示音"
                            hint: "开关与音量在同一行设置"
                            RowLayout {
                                spacing: 7
                                AppSwitch {
                                    checked: backend.settings.soundOnComplete
                                    onToggled: backend.setSetting("soundOnComplete", checked)
                                }
                                Field {
                                    width: 68
                                    text: String(backend.settings.soundVolume)
                                    enabled: backend.settings.soundOnComplete
                                    onEditingFinished: backend.setSetting("soundVolume", parseInt(text) || 70)
                                }
                                Text {
                                    text: "%"; color: Theme.faint
                                    font.family: Theme.fontFamily; font.pixelSize: 9
                                }
                            }
                        }
                    }

                    AppCard {
                        visible: page.section === 1
                        Layout.fillWidth: true
                        title: "搜索默认值"
                        hint: "新搜索开始时套用"

                        SettingsRow {
                            title: "默认线程数"
                            hint: "0 = 自动（全部逻辑核心）"
                            Field {
                                width: 100
                                text: String(backend.settings.defaultThreads)
                                onEditingFinished: backend.setSetting("defaultThreads", parseInt(text) || 0)
                            }
                        }
                        SettingsRow {
                            title: "默认目标数量"
                            hint: "一次搜索最多记录几个结果"
                            Field {
                                width: 100
                                text: String(backend.settings.defaultTargetCount)
                                onEditingFinished: backend.setSetting("defaultTargetCount", parseInt(text) || 1)
                            }
                        }
                        SettingsRow {
                            title: "默认范围预设"
                            hint: "新搜索开始时套用"
                            AppComboBox {
                                width: 140
                                model: ["不预设", "附近", "局部", "全局", "世界"]
                                currentIndex: backend.settings.defaultPreset === "near" ? 1
                                             : backend.settings.defaultPreset === "local" ? 2
                                             : backend.settings.defaultPreset === "global" ? 3
                                             : backend.settings.defaultPreset === "world" ? 4 : 0
                                onActivated: backend.setSetting("defaultPreset",
                                    index === 1 ? "near" : index === 2 ? "local" : index === 3 ? "global" : index === 4 ? "world" : "none")
                            }
                        }
                        SettingsRow {
                            title: "默认即时反馈"
                            hint: "达到目标数量后尽早停止"
                            AppSwitch {
                                checked: backend.settings.defaultStopAtTarget
                                onToggled: backend.setSetting("defaultStopAtTarget", checked)
                            }
                        }
                        SettingsRow {
                            title: "默认启用 GPU 加速"
                            hint: "首次启用会探测设备；不一定更快"
                            AppSwitch {
                                checked: backend.settings.defaultGpu
                                onToggled: backend.setSetting("defaultGpu", checked)
                            }
                        }
                        SettingsRow {
                            title: "图案 GPU 流式匹配"
                            hint: "适合稀疏图案；密集图案自动回退"
                            AppSwitch {
                                checked: backend.settings.gpuPatternStream
                                onToggled: backend.setSetting("gpuPatternStream", checked)
                            }
                        }
                    }

                    AppCard {
                        visible: page.section === 1
                        Layout.fillWidth: true
                        title: "提醒"
                        hint: "不干扰搜索的前提下提示"

                        SettingsRow {
                            title: "显示 GPU 提醒"
                            hint: "GPU 不一定比 CPU 快"
                            AppSwitch {
                                checked: backend.settings.showGpuReminder
                                onToggled: backend.setSetting("showGpuReminder", checked)
                            }
                        }
                        SettingsRow {
                            title: "大范围搜索提醒阈值"
                            hint: "超过该区块数时提示预计耗时"
                            Field {
                                width: 170
                                unit: "区块"
                                text: String(backend.settings.largeRangeWarnChunks)
                                onEditingFinished: backend.setSetting("largeRangeWarnChunks", parseInt(text) || 100000000)
                            }
                        }
                    }

                    AppCard {
                        visible: page.section === 2
                        Layout.fillWidth: true
                        title: "缓存"
                        hint: "缓存只做加速，不改变搜索结果"

                        SettingsRow {
                            title: "启动时自动加载缓存"
                            hint: "只读取索引，不会主动展开全部数据"
                            AppSwitch {
                                checked: backend.settings.autoLoadCache
                                onToggled: backend.setSetting("autoLoadCache", checked)
                            }
                        }
                        SettingsRow {
                            title: "缓存目录"
                            hint: "留空 = 程序目录"
                            Field {
                                width: 260
                                text: backend.settings.cacheDir
                                placeholder: "程序目录"
                                onEditingFinished: backend.setSetting("cacheDir", text)
                            }
                        }
                        SettingsRow {
                            title: "缓存容量上限"
                            hint: "与缓存中心的构建上限同步"
                            Field {
                                width: 100
                                text: String(backend.settings.cacheMaxMB)
                                onEditingFinished: backend.setSetting("cacheMaxMB", parseInt(text) || 5120)
                            }
                        }
                        SettingsRow {
                            title: "预扫描缓存上限"
                            hint: "环形预扫描种子缓存"
                            Field {
                                width: 100
                                text: String(backend.settings.prescanCacheMaxMB)
                                onEditingFinished: backend.setSetting("prescanCacheMaxMB", parseInt(text) || 512)
                            }
                        }
                    }

                    AppCard {
                        visible: page.section === 3
                        Layout.fillWidth: true
                        title: "日志"
                        hint: "默认关闭，需要排查时启用"

                        SettingsRow {
                            title: "启动时启用日志"
                            hint: "写入 logs 子目录"
                            AppSwitch {
                                checked: backend.settings.logAtStartup
                                onToggled: backend.setSetting("logAtStartup", checked)
                            }
                        }
                        SettingsRow {
                            title: "日志级别"
                            hint: "影响写入量"
                            AppComboBox {
                                width: 112
                                model: ["简要", "详细"]
                                currentIndex: backend.settings.logLevel
                                onActivated: backend.setSetting("logLevel", index)
                            }
                        }
                        SettingsRow {
                            title: "日志子目录"
                            hint: "相对程序目录"
                            Field {
                                width: 220
                                text: backend.settings.logSubDir
                                onEditingFinished: backend.setSetting("logSubDir", text)
                            }
                        }
                        SettingsRow {
                            title: "日志自动滚动"
                            hint: "新增日志时跟随到底部"
                            AppSwitch {
                                checked: backend.settings.logAutoScroll
                                onToggled: backend.setSetting("logAutoScroll", checked)
                            }
                        }
                        SettingsRow {
                            title: "保留天数"
                            hint: "自动清理旧日志"
                            Field {
                                width: 90
                                text: String(backend.settings.logKeepDays)
                                onEditingFinished: backend.setSetting("logKeepDays", parseInt(text) || 7)
                            }
                        }
                        SettingsRow {
                            title: "界面最大行数"
                            hint: "仅影响显示，不影响文件"
                            Field {
                                width: 110
                                text: String(backend.settings.logMaxLines)
                                onEditingFinished: backend.setSetting("logMaxLines", parseInt(text) || 10000)
                            }
                        }
                    }

                    AppCard {
                        visible: page.section === 4
                        Layout.fillWidth: true
                        title: "资源与高级参数"
                        hint: "通常不需要修改"

                        SettingsRow {
                            title: "GPU 加速状态"
                            hint: backend.gpuStatusText
                            RowLayout {
                                spacing: 7
                                Rectangle {
                                    width: 8; height: 8; radius: 4
                                    color: backend.gpuAvailable ? Theme.brand500
                                           : (backend.gpuEnabled ? Theme.amber : Theme.faint)
                                }
                                AppSwitch {
                                    checked: backend.gpuEnabled
                                    onToggled: backend.gpuEnabled = checked
                                }
                                AppButton {
                                    text: backend.gpuProbing ? "检测中…" : "检测"
                                    small: true
                                    busy: backend.gpuProbing
                                    onClicked: backend.probeGpu()
                                }
                            }
                        }
                        SettingsRow {
                            title: "CPU 占用率上限"
                            hint: "10–100%；100 = 不额外限制"
                            Field {
                                width: 100
                                text: String(backend.settings.cpuLimitPercent)
                                onEditingFinished: backend.setSetting("cpuLimitPercent", parseInt(text) || 100)
                            }
                        }
                        SettingsRow {
                            title: "GPU 占用率上限"
                            hint: "10–100%；只影响 GPU 路径"
                            Field {
                                width: 100
                                text: String(backend.settings.gpuLimitPercent)
                                onEditingFinished: backend.setSetting("gpuLimitPercent", parseInt(text) || 100)
                            }
                        }
                        SettingsRow {
                            title: "内存上限"
                            hint: "0 = 自动计算"
                            Field {
                                width: 100
                                text: String(backend.settings.memLimitMB)
                                onEditingFinished: backend.setSetting("memLimitMB", parseInt(text) || 0)
                            }
                        }
                        SettingsRow {
                            title: "允许相似位置"
                            hint: "允许同密度、不同距离的结果"
                            AppSwitch {
                                checked: backend.settings.allowHomogeneousResults
                                onToggled: backend.setSetting("allowHomogeneousResults", checked)
                            }
                        }
                        SettingsRow {
                            title: "调试模式"
                            hint: "输出更多诊断信息"
                            AppSwitch {
                                checked: backend.settings.debugMode
                                onToggled: backend.setSetting("debugMode", checked)
                            }
                        }
                        SettingsRow {
                            title: "环形粗扫步长"
                            hint: "越大越快，精度越低"
                            Field {
                                width: 90
                                text: String(backend.settings.ringCoarseStep)
                                onEditingFinished: backend.setSetting("ringCoarseStep", parseInt(text) || 4)
                            }
                        }
                        SettingsRow {
                            title: "统计行带数"
                            hint: "环形统计窗口条带数"
                            Field {
                                width: 90
                                text: String(backend.settings.ringStatBands)
                                onEditingFinished: backend.setSetting("ringStatBands", parseInt(text) || 4)
                            }
                        }
                        SettingsRow {
                            title: "速度单位"
                            hint: "自动 / 万 / 亿 / K/M/B"
                            AppComboBox {
                                width: 120
                                model: ["自动", "万/秒", "亿/秒", "K/M/B/秒"]
                                currentIndex: backend.settings.rateUnit
                                onActivated: backend.setSetting("rateUnit", index)
                            }
                        }
                        SettingsRow {
                            title: "更新提醒天数"
                            hint: "发布超过该天数显示更新徽章"
                            Field {
                                width: 100
                                text: String(backend.settings.updateReminderDays)
                                onEditingFinished: backend.setSetting("updateReminderDays", parseInt(text) || 30)
                            }
                        }
                        SettingsRow {
                            title: "崩溃转储"
                            hint: "异常时尝试保存崩溃日志"
                            AppSwitch {
                                checked: backend.settings.crashDump
                                onToggled: backend.setSetting("crashDump", checked)
                            }
                        }
                        SettingsRow {
                            title: "自动耗时拟合"
                            hint: "使用本机样本改进步伐估算"
                            AppSwitch {
                                checked: backend.settings.timingFitEnabled
                                onToggled: backend.setSetting("timingFitEnabled", checked)
                            }
                        }
                        SettingsRow {
                            title: "基岩模拟距离"
                            hint: "4–12 区块；影响环形外沿"
                            Field {
                                width: 90
                                text: String(backend.settings.bedrockSimulationDistance)
                                onEditingFinished: backend.setSetting("bedrockSimulationDistance", parseInt(text) || 8)
                            }
                        }
                    }

                    Item { Layout.fillHeight: true }
                }
            }
        }
    }
}
