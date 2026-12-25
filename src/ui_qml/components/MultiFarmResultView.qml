import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SlimeFinder

// v3.18.5：多人传送门农场结果区（正式化）。
// 结构：固定摘要头部 + 可滚动并列方案卡片（ListView）+ 可展开完整报告（ScrollView）。
// 只读展示 bridge 模型；复制/地图联动均调用后端现有安全接口，不改搜索结果。
Item {
    id: root

    property var plans: []
    property var meta: ({})
    property string state: "idle"
    property bool running: false
    property string rawReport: ""
    property bool rawVisible: false
    property int selectedPlan: 0
    property string copiedKey: ""

    readonly property int planCount: plans ? plans.length : 0
    readonly property bool hasPlans: planCount > 0
    readonly property bool showRaw: rawVisible || !hasPlans
    readonly property bool hasRaw: rawReport.length > 0
    readonly property string bestScoreText: (meta && meta.bestScoreText) ? meta.bestScoreText : ""
    readonly property bool stale: !!(meta && meta.stale === true)
    readonly property string conditionLine: {
        if (!meta || !meta.conditionsText) return ""
        const id = root.trf("种子 %1 · Java %2 · %3", meta.seedText || "",
                            meta.versionText || "", meta.worldGenText || "")
        return id.length > 0 && meta.seedText ? (id + " · " + meta.conditionsText)
                                             : meta.conditionsText
    }

    function trf(source, arg1, arg2, arg3) {
        let s = backend.tr(source, backend.languageRevision)
        s = s.split("%1").join(String(arg1))
        s = s.split("%2").join(String(arg2))
        s = s.split("%3").join(String(arg3))
        return s
    }

    function statusText() {
        if (state === "running") {
            if (hasPlans)
                return trf("搜索中 · 当前最优 %1 分", bestScoreText)
            return backend.tr("搜索中…", backend.languageRevision)
        }
        if (state === "failed")
            return backend.tr("搜索失败", backend.languageRevision)
        if (state === "cancelled") {
            if (hasPlans)
                return trf("%1 个方案 · 最优 %2 分 · 已取消", planCount, bestScoreText)
            return backend.tr("已取消", backend.languageRevision)
        }
        if (state === "budget") {
            if (hasPlans)
                return trf("%1 个方案 · 最优 %2 分 · 预算到期", planCount, bestScoreText)
            return backend.tr("预算到期", backend.languageRevision)
        }
        if (state === "complete") {
            if (hasPlans)
                return trf("%1 个方案 · 最优 %2 分", planCount, bestScoreText)
            return backend.tr("未找到方案", backend.languageRevision)
        }
        return backend.tr("还没有结果", backend.languageRevision)
    }

    function statusColor() {
        if (state === "failed") return Theme.danger
        if (state === "cancelled" || state === "budget" || state === "running") return Theme.amber
        if (state === "complete") return Theme.brand700
        return Theme.muted
    }

    function copyAll() {
        if (!hasRaw) return
        backend.copyText(rawReport)
        markCopied("all")
    }

    function markCopied(key) {
        copiedKey = key
        copyTimer.restart()
    }

    function focusPlan(index) {
        if (running || index < 0 || index >= planCount) return
        selectedPlan = index
        backend.focusMultiPlan(index)
    }

    // QA hooks（SLIME_QML_MULTI_QA）：只用于本地截图验收，不参与用户操作路径。
    function qaScrollToEnd() {
        planList.positionViewAtEnd()
        Qt.callLater(function() { planList.positionViewAtEnd() })
    }
    function qaSelectPlan(index) {
        focusPlan(index)
        Qt.callLater(function() { planList.positionViewAtIndex(index, ListView.Beginning) })
    }
    function qaShowRaw() { rawVisible = true }
    function qaCopyAll() { copyAll() }
    function qaCopyFirstTool() {
        if (!hasPlans || !root.plans[0].tools || root.plans[0].tools.length === 0) return
        backend.copyText(root.plans[0].tools[0].command)
        markCopied("p0_t0")
    }

    onRunningChanged: {
        if (running) {
            console.log("QML_MULTI running")
            rawVisible = false
            selectedPlan = 0
            copiedKey = ""
        }
    }
    onStateChanged: {
        // 新搜索开始/结束：地图由后端切回方案 #1；结果卡同步选中态。
        console.log("QML_MULTI", state, planCount)
        if (state !== "running" && state !== "idle") selectedPlan = 0
    }
    onPlansChanged: {
        if (selectedPlan >= planCount) selectedPlan = 0
    }

    Timer {
        id: copyTimer
        interval: 1400
        onTriggered: root.copiedKey = ""
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // ---- Header ----------------------------------------------------
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 11
            Layout.rightMargin: 11
            Layout.topMargin: 10
            Layout.bottomMargin: 5
            spacing: 8

            Text {
                text: backend.tr("结果", backend.languageRevision)
                color: Theme.ink
                font.family: Theme.fontFamily
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
            Text {
                text: root.statusText()
                color: root.statusColor()
                font.family: Theme.fontFamily
                font.pixelSize: 10
                font.weight: Font.DemiBold
                Layout.fillWidth: true
                elide: Text.ElideRight
            }
            AppButton {
                text: root.copiedKey === "all"
                      ? backend.tr("已复制", backend.languageRevision)
                      : backend.tr("复制全部", backend.languageRevision)
                small: true
                ghost: true
                enabled: root.hasRaw
                onClicked: root.copyAll()
            }
            AppButton {
                visible: root.hasPlans
                text: root.rawVisible ? backend.tr("方案卡片", backend.languageRevision)
                                      : backend.tr("完整报告", backend.languageRevision)
                small: true
                ghost: true
                onClicked: root.rawVisible = !root.rawVisible
            }
        }

        Text {
            Layout.fillWidth: true
            Layout.leftMargin: 11
            Layout.rightMargin: 11
            Layout.bottomMargin: 7
            visible: text.length > 0
            text: root.conditionLine
            color: Theme.faint
            wrapMode: Text.WordWrap
            font.family: Theme.fontFamily
            font.pixelSize: 9
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 11
            Layout.rightMargin: 11
            Layout.bottomMargin: 7
            visible: root.stale
            height: staleText.implicitHeight + 10
            radius: 7
            color: Theme.amberSoft
            border.width: 1
            border.color: Theme.amber
            Text {
                id: staleText
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                text: backend.tr("参数已修改；下方仍是上次搜索的结果。", backend.languageRevision)
                color: Theme.amber
                wrapMode: Text.WordWrap
                font.family: Theme.fontFamily
                font.pixelSize: 9
                font.weight: Font.DemiBold
            }
        }

        Rectangle { Layout.fillWidth: true; height: 1; color: Theme.line }

        // ---- Body ------------------------------------------------------
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            ListView {
                id: planList
                anchors.fill: parent
                visible: root.hasPlans && !root.rawVisible
                clip: true
                spacing: 8
                topMargin: 8
                bottomMargin: 10
                model: root.plans
                reuseItems: false

                delegate: MultiFarmPlanCard {
                    width: planList.width - 24
                    x: 12
                    plan: modelData
                    planIndex: index
                    planTotal: root.planCount
                    selected: root.selectedPlan === index
                    running: root.running
                    copiedKey: root.copiedKey
                    onFocusRequested: root.focusPlan(index)
                    onCopyRequested: function(key, text) {
                        backend.copyText(text)
                        root.markCopied(key)
                    }
                }

                ScrollBar.vertical: ScrollBar {
                    id: planScrollBar
                    policy: ScrollBar.AsNeeded
                    width: 8
                    contentItem: Rectangle {
                        implicitWidth: 5
                        radius: 3
                        color: Theme.lineStrong
                    }
                }
            }

            ScrollView {
                id: rawScroll
                anchors.fill: parent
                visible: root.showRaw && root.hasRaw
                clip: true
                ScrollBar.vertical.policy: ScrollBar.AsNeeded

                TextArea {
                    width: rawScroll.availableWidth
                    text: root.rawReport
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextArea.Wrap
                    color: Theme.muted
                    selectionColor: Theme.brand100
                    font.family: "Consolas"
                    font.pixelSize: 10
                    padding: 11
                    background: null
                }
            }

            Text {
                anchors.centerIn: parent
                visible: root.showRaw && !root.hasRaw
                width: parent.width - 36
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: root.running ? backend.tr("多人农场搜索中…", backend.languageRevision)
                                   : backend.tr("多人农场方案会显示在这里。", backend.languageRevision)
                color: Theme.muted
                font.family: Theme.fontFamily
                font.pixelSize: 11
            }
        }
    }
}
