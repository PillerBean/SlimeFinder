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
                    text: backend.tr("设置")
                    color: Theme.ink
                    font.family: Theme.fontFamily
                    font.pixelSize: 21
                    font.weight: Font.DemiBold
                }
                Text {
                    text: backend.tr("常用设置优先展示；修改后自动生效，无需点“应用”。")
                    color: Theme.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                }
            }
            Item { Layout.fillWidth: true }
            Text {
                text: backend.tr("已自动保存")
                color: Theme.brand600
                font.family: Theme.fontFamily
                font.pixelSize: 10
            }
            AppButton { text: backend.tr("恢复所有设置"); onClicked: backend.resetSettings() }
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
                title: backend.tr("设置分类")

                Repeater {
                    model: [backend.tr("通用"), backend.tr("搜索"), backend.tr("缓存"), backend.tr("日志"), backend.tr("高级")]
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
                        title: backend.tr("界面行为")
                        hint: backend.tr("影响日常操作手感")

                        SettingsRow {
                            title: backend.tr("滚轮调整数值")
                            hint: backend.tr("开启后滚轮会修改输入框数值")
                            AppSwitch {
                                checked: backend.settings.wheelAdjust
                                onToggled: backend.setSetting("wheelAdjust", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("全屏方式")
                            hint: backend.tr("F11 切换全屏时使用的显示方式")
                            AppComboBox {
                                width: 150
                                model: [backend.tr("无边框全屏"), backend.tr("窗口最大化")]
                                currentIndex: backend.settings.fullscreenMode === "fullscreen" ? 0 : 1
                                onActivated: {
                                    backend.setSetting("fullscreenMode", index === 0 ? "fullscreen" : "windowed")
                                    backend.applyFullscreen(index === 0)
                                }
                            }
                        }
                        SettingsRow {
                            title: backend.tr("记住窗口大小")
                            hint: backend.tr("下次启动恢复当前窗口尺寸")
                            AppSwitch {
                                checked: backend.settings.rememberWindow
                                onToggled: backend.setSetting("rememberWindow", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("需要重启的设置自动重启")
                            hint: backend.tr("修改日志目录等重启项时自动重启程序")
                            AppSwitch {
                                checked: backend.settings.autoRestart
                                onToggled: backend.setSetting("autoRestart", nextChecked)
                            }
                        }
                    }

                    AppCard {
                        visible: page.section === 0
                        Layout.fillWidth: true
                        title: backend.tr("外观")
                        hint: backend.tr("浅色 / 深色 / 跟随系统")

                        SettingsRow {
                            title: backend.tr("主题")
                            hint: backend.tr("浅色 / 深色 / 跟随系统")
                            AppComboBox {
                                width: 150
                                model: [backend.tr("跟随系统"), backend.tr("浅色"), backend.tr("深色")]
                                currentIndex: backend.settings.theme === "system" ? 0 : (backend.settings.theme === "light" ? 1 : 2)
                                onActivated: {
                                    backend.setSetting("theme", index === 0 ? "system" : (index === 1 ? "light" : "dark"))
                                    if (index === 1) Theme.dark = false
                                    if (index === 2) Theme.dark = true
                                }
                            }
                        }
                                                SettingsRow {
                            title: backend.tr("界面语言")
                            hint: backend.tr("选择后自动重启")
                            AppComboBox {
                                property var languageCodes: ["zh-CN", "zh-TW", "en-US"]
                                width: 150
                                model: [backend.tr("简体中文"), backend.tr("繁體中文"), "English"]
                                currentIndex: backend.settings.language === "zh-TW" ? 1
                                              : (backend.settings.language === "en-US" || backend.settings.language === "en" ? 2 : 0)
                                onActivated: {
                                    backend.setSetting("language", languageCodes[index])
                                    languageRestartTimer.restart()
                                }
                            }
                        }
SettingsRow {
                            title: backend.tr("完成后提示音")
                            hint: backend.tr("完成时播放短提示音")
                            RowLayout {
                                spacing: 7
                                AppSwitch {
                                    checked: backend.settings.soundOnComplete
                                    onToggled: backend.setSetting("soundOnComplete", nextChecked)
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
                        title: backend.tr("搜索默认值")
                        hint: backend.tr("新搜索开始时套用")

                        SettingsRow {
                            title: backend.tr("默认线程数")
                            hint: backend.tr("0 = 自动（全部逻辑核心）")
                            Field {
                                width: 100
                                text: String(backend.settings.defaultThreads)
                                onEditingFinished: backend.setSetting("defaultThreads", parseInt(text) || 0)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("默认目标数量")
                            hint: backend.tr("一次搜索最多记录几个结果")
                            Field {
                                width: 100
                                text: String(backend.settings.defaultTargetCount)
                                onEditingFinished: backend.setSetting("defaultTargetCount", parseInt(text) || 1)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("默认范围预设")
                            hint: backend.tr("新搜索开始时套用")
                            AppComboBox {
                                width: 140
                                model: [backend.tr("不预设"), backend.tr("附近"), backend.tr("局部"), backend.tr("全局"), backend.tr("世界")]
                                currentIndex: backend.settings.defaultPreset === "near" ? 1
                                             : backend.settings.defaultPreset === "local" ? 2
                                             : backend.settings.defaultPreset === "global" ? 3
                                             : backend.settings.defaultPreset === "world" ? 4 : 0
                                onActivated: backend.setSetting("defaultPreset",
                                    index === 1 ? "near" : index === 2 ? "local" : index === 3 ? "global" : index === 4 ? "world" : "none")
                            }
                        }
                        SettingsRow {
                            title: backend.tr("默认即时反馈")
                            hint: backend.tr("达到目标数量后尽早停止")
                            AppSwitch {
                                checked: backend.settings.defaultStopAtTarget
                                onToggled: backend.setSetting("defaultStopAtTarget", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("允许相似密度")
                            hint: backend.tr("允许密度相同、位置不同的结果")
                            AppSwitch {
                                checked: backend.settings.allowHomogeneousResults
                                onToggled: backend.setSetting("allowHomogeneousResults", nextChecked)
                            }
                        }
                        }

                    AppCard {
                        visible: page.section === 1
                        Layout.fillWidth: true
                        title: backend.tr("提醒")
                        hint: backend.tr("不干扰搜索的前提下提示")

                        SettingsRow {
                            title: backend.tr("显示 GPU 提醒")
                            hint: backend.tr("GPU 不一定比 CPU 快")
                            AppSwitch {
                                checked: backend.settings.showGpuReminder
                                onToggled: backend.setSetting("showGpuReminder", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("大范围搜索提醒阈值")
                            hint: backend.tr("超过该区块数时提示预计耗时")
                            Field {
                                width: 170
                                unit: backend.tr("区块")
                                text: String(backend.settings.largeRangeWarnChunks)
                                onEditingFinished: backend.setSetting("largeRangeWarnChunks", parseInt(text) || 100000000)
                            }
                        }
                    }

                    AppCard {
                        visible: page.section === 2
                        Layout.fillWidth: true
                        title: backend.tr("缓存")
                        hint: backend.tr("缓存只做加速，不改变搜索结果")

                        SettingsRow {
                            title: backend.tr("启动时自动加载缓存")
                            hint: backend.tr("只读取索引，不会主动展开全部数据")
                            AppSwitch {
                                checked: backend.settings.autoLoadCache
                                onToggled: backend.setSetting("autoLoadCache", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("缓存目录")
                            hint: backend.tr("留空 = 程序目录")
                            Field {
                                width: 260
                                text: backend.settings.cacheDir
                                placeholder: backend.tr("程序目录")
                                onEditingFinished: backend.setSetting("cacheDir", text)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("缓存容量上限")
                            hint: backend.tr("与缓存中心的构建上限同步")
                            Field {
                                width: 100
                                text: String(backend.settings.cacheMaxMB)
                                onEditingFinished: backend.setSetting("cacheMaxMB", parseInt(text) || 5120)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("预扫描缓存上限")
                            hint: backend.tr("环形预扫描种子缓存")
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
                        title: backend.tr("日志")
                        hint: backend.tr("默认关闭，需要排查时启用")

                        SettingsRow {
                            title: backend.tr("启动时启用日志")
                            hint: backend.tr("写入 logs 子目录")
                            AppSwitch {
                                checked: backend.settings.logAtStartup
                                onToggled: backend.setSetting("logAtStartup", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("日志级别")
                            hint: backend.tr("影响写入量")
                            AppComboBox {
                                width: 112
                                model: [backend.tr("简要"), backend.tr("详细")]
                                currentIndex: backend.settings.logLevel
                                onActivated: function(index) { backend.setSetting("logLevel", index) }
                            }
                        }
                        SettingsRow {
                            title: backend.tr("日志子目录")
                            hint: backend.tr("相对程序目录")
                            Field {
                                width: 220
                                text: backend.settings.logSubDir
                                onEditingFinished: backend.setSetting("logSubDir", text)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("日志自动滚动")
                            hint: backend.tr("新增日志时跟随到底部")
                            AppSwitch {
                                checked: backend.settings.logAutoScroll
                                onToggled: backend.setSetting("logAutoScroll", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("保留天数")
                            hint: backend.tr("自动清理旧日志")
                            Field {
                                width: 90
                                text: String(backend.settings.logKeepDays)
                                onEditingFinished: backend.setSetting("logKeepDays", parseInt(text) || 7)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("界面最大行数")
                            hint: backend.tr("仅影响显示，不影响文件")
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
                        title: backend.tr("资源与高级参数")
                        hint: backend.tr("通常不需要修改")

                        SettingsRow {
                            title: backend.tr("GPU 加速状态")
                            hint: backend.gpuStatusText
                            RowLayout {
                                spacing: 7
                                Rectangle {
                                    width: 8; height: 8; radius: 4
                                    color: backend.gpuAvailable ? Theme.brand500
                                           : (backend.gpuEnabled ? Theme.amber : Theme.faint)
                                }
                                AppButton {
                                    text: backend.gpuProbing ? backend.tr("检测中…") : backend.tr("检测")
                                    small: true
                                    enabled: !backend.running
                                    busy: backend.gpuProbing
                                    onClicked: backend.probeGpu()
                                }
                            }
                        }
                        SettingsRow {
                            title: backend.tr("GPU 图案流式匹配")
                            hint: backend.tr("关闭可降低显存占用；仅 GPU 图案搜索生效")
                            AppSwitch {
                                checked: backend.settings.gpuPatternStream
                                enabled: backend.gpuEnabled
                                onToggled: backend.setSetting("gpuPatternStream", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("CPU 占用率上限")
                            hint: backend.tr("10–100%；100 = 不额外限制")
                            Field {
                                width: 100
                                text: String(backend.settings.cpuLimitPercent)
                                onEditingFinished: backend.setSetting("cpuLimitPercent", parseInt(text) || 100)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("GPU 占用率上限")
                            hint: backend.tr("10–100%；只影响 GPU 路径")
                            Field {
                                width: 100
                                text: String(backend.settings.gpuLimitPercent)
                                onEditingFinished: backend.setSetting("gpuLimitPercent", parseInt(text) || 100)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("内存上限")
                            hint: backend.tr("0 = 自动计算")
                            Field {
                                width: 100
                                text: String(backend.settings.memLimitMB)
                                onEditingFinished: backend.setSetting("memLimitMB", parseInt(text) || 0)
                            }
                        }
                        
                        SettingsRow {
                            title: backend.tr("调试模式")
                            hint: backend.tr("输出更多诊断信息")
                            AppSwitch {
                                checked: backend.settings.debugMode
                                onToggled: backend.setSetting("debugMode", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("环形粗扫步长")
                            hint: backend.tr("越大越快，精度越低")
                            Field {
                                width: 90
                                text: String(backend.settings.ringCoarseStep)
                                onEditingFinished: backend.setSetting("ringCoarseStep", parseInt(text) || 4)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("统计行带数")
                            hint: backend.tr("环形统计窗口条带数")
                            Field {
                                width: 90
                                text: String(backend.settings.ringStatBands)
                                onEditingFinished: backend.setSetting("ringStatBands", parseInt(text) || 4)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("速度单位")
                            hint: backend.tr("自动 / 万 / 亿 / K/M/B")
                            AppComboBox {
                                width: 120
                                model: [backend.tr("自动"), backend.tr("万/秒"), backend.tr("亿/秒"), backend.tr("K/M/B/秒")]
                                currentIndex: backend.settings.rateUnit
                                onActivated: function(index) { backend.setSetting("rateUnit", index) }
                            }
                        }
                        SettingsRow {
                            title: backend.tr("更新提醒天数")
                            hint: backend.tr("发布超过该天数显示更新徽章")
                            Field {
                                width: 100
                                text: String(backend.settings.updateReminderDays)
                                onEditingFinished: backend.setSetting("updateReminderDays", parseInt(text) || 30)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("崩溃转储")
                            hint: backend.tr("异常时尝试保存崩溃日志")
                            AppSwitch {
                                checked: backend.settings.crashDump
                                onToggled: backend.setSetting("crashDump", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("自动耗时拟合")
                            hint: backend.tr("使用本机样本改进步伐估算")
                            AppSwitch {
                                checked: backend.settings.timingFitEnabled
                                onToggled: backend.setSetting("timingFitEnabled", nextChecked)
                            }
                        }
                        SettingsRow {
                            title: backend.tr("基岩模拟距离")
                            hint: backend.tr("4–12 区块；影响环形外沿")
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
    Timer {
        id: languageRestartTimer
        interval: 900
        repeat: false
        onTriggered: backend.restartApplication()
    }

}
