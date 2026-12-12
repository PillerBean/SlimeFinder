#pragma once

// Extracted definition of MainWindow's widget aggregate so the QML migration
// bridge (a friend of MainWindow) can access the existing Widgets controller
// surface without duplicating the 150-field structure.

#include "gui/mainwindow/MainWindow.h"

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QRadioButton;
class QScrollArea;
class QSpinBox;
class QTableWidget;
class QTextEdit;
class QWidget;

namespace slime { class PatternEditorPanel; }

namespace slime {

struct MainWindow::Widgets {
    QRadioButton* javaRadio = nullptr;
    QRadioButton* bedrockRadio = nullptr;
    QComboBox* mapVersionCombo = nullptr;   // v3.5.26：群系/世界算法版本（影响地图上色）
    QComboBox* bedrockVersionCombo = nullptr; // Bedrock 群系生成版本（独立于 Java）
    QLineEdit* seedEdit = nullptr;
        QLabel* seedLabel = nullptr;   // v3.6.12：基岩版切换文案用

    QSpinBox* minX = nullptr;
    QSpinBox* rangeRadius = nullptr;   // v3.5.16：范围只填半径（正方形边长 = 2×半径）
    QSpinBox* bRadius = nullptr;       // v3.5.16：构建页半径（与搜索页双向同步）
    QLabel* rangeHint = nullptr;       // v3.5.16：范围提示（边长）
    QSpinBox* maxX = nullptr;
    QSpinBox* minZ = nullptr;
    QSpinBox* maxZ = nullptr;
    QPushButton* presetNear = nullptr;
    QPushButton* presetLocal = nullptr;
    QPushButton* presetGlobal = nullptr;
    QPushButton* presetWorld = nullptr;
    QPushButton* presetBedrock = nullptr;

    QRadioButton* strictRadio = nullptr;
    QRadioButton* farmRadio = nullptr;
    QWidget* strictPanel = nullptr;
    QCheckBox* lockDir = nullptr;
    QPushButton* drawPattern = nullptr;   // 旧弹窗入口（保留成员避免牵连其它代码）
    slime::PatternEditorPanel* inlinePattern = nullptr;   // v3.5.18：内嵌图案编辑器
    QWidget* ringOpts = nullptr;          // v3.5.18：环形专属选项容器
    QLabel* patternInfo = nullptr;
    QDoubleSpinBox* minCoverage = nullptr;
    QCheckBox* minCoverageEnabled = nullptr;   // 农场搜索：环带覆盖率下限
    QComboBox* rateUnitCombo = nullptr;     // v3.10.2：速率单位（自动/万/亿）
    QGroupBox* resultGroup = nullptr;       // v3.15.x：B 内的「结果要求」子分组（始终可见）
    QWidget* gpuAdvPanel = nullptr;         // v3.10.9：GPU 相关设置面板
    QCheckBox* gpuStreamCheck = nullptr;    // v3.10.9：图案 GPU 流式
    QSpinBox* gpuLimitSpin = nullptr;       // v3.10.9：GPU 占用率上限

    QRadioButton* algRingRadio = nullptr; // v3.5.5：环形覆盖（与其它算法并列）
    QRadioButton* shapeSquareRadio = nullptr; // v3.5.6：区域形状=正方形
    QRadioButton* shapeRingRadio = nullptr;   // v3.5.6：区域形状=环形覆盖
    QComboBox* ringScanCombo = nullptr;       // v3.5.17：环形扫描模式（快速粗扫 / 精确逐区块）
    QSpinBox* simDistance = nullptr;          // 基岩模拟距离（区块），决定环带外沿
    QLabel* simDistanceNote = nullptr;        // 生效范围提示
    QWidget* simDistanceRow = nullptr;        // 整行（仅基岩版可见）
    // v3.16.x 多人农场（极限模式）
    // v3.15.2：输入单位改为「主世界区块 / 地狱格 / 小时」，内部逻辑仍用主世界方块与毫秒。
    QWidget* multiFarmPanel = nullptr;
    QSpinBox* multiCenterX = nullptr;        // 搜索中心 X（主世界区块，内部 ×16 → 方块）
    QSpinBox* multiCenterZ = nullptr;        // 搜索中心 Z（主世界区块）
    QSpinBox* multiSearchHalf = nullptr;     // 搜索范围：大方形 1/2 边长（主世界区块，×16 → 方块）
    QSpinBox* multiScatterHalf = nullptr;    // 收集范围：小方形 1/2 边长（地狱格，×8 → 主世界方块）
    QSpinBox* multiPortalCount = nullptr;    // 收集所用地狱门数 K
    QComboBox* multiMode = nullptr;           // v3.15.x：算法档位（全量精确 / 快速全图）
    QWidget* multiModeRow = nullptr;
    QDoubleSpinBox* multiTimeHours = nullptr; // v3.15.2：时间预算（小时，支持小数）
    QCheckBox* multiInfiniteTime = nullptr;   // 无限时间
    QLabel* multiHint = nullptr;
    QLabel* multiEstimate = nullptr;   // v3.15.0：多人农场全图预计耗时
    // v3.15.5（sim-upper）：多人农场「模拟上界」分组（非严格数学上界，明确未标定）。
    QGroupBox* multiSimGroup = nullptr;      // 「模拟上界（模拟 · 未标定）」分组
    QDoubleSpinBox* multiSimQ = nullptr;     // 模拟上界存在概率 q（%，默认 5.00）
    QLabel* multiSimUpper = nullptr;         // 模拟上界：<score or —>
    QLabel* multiSimRatio = nullptr;         // 当前最优/模拟上界：<xx.xx%>
    QProgressBar* multiSimRatioBar = nullptr; // 当前最优/模拟上界 进度条
    QLabel* multiSimPrevious = nullptr;      // 较上次最优：首次 / +x.xx%（+x.xx 分）/ 同分
    QLabel* multiSimGap = nullptr;           // 剩余差距：<x.xx%（约 x.xx 分）>
    QLabel* multiSimWarning = nullptr;       // 模拟口径超出，需标定（ratio > 100% 时显示）
    QLabel* multiSimModel = nullptr;         // 模拟 · 未标定 徽标 + 模型说明（tooltip）
    QButtonGroup* shapeButtonGroup = nullptr;   // v3.5.8
    QButtonGroup* modeButtonGroup = nullptr;    // v3.5.8
    QTableWidget* resultTable = nullptr;  // v3.5.5：结果列表（表头排序 + 每行跳转）
    QLabel* modeHeader = nullptr;  // 结果区：“当前使用模式：…”
    QLabel* modeWarn = nullptr;    // 结果区：非精确模式警告条

    QPushButton* importCache = nullptr;
    QPushButton* clearCache = nullptr;
    QLabel* cacheStatus = nullptr;
    QCheckBox* useCache = nullptr;

    QCheckBox* stopAtTarget = nullptr;
    // v3.9.11（设置重构阶段 B）：结果要求方案（预设）
    QPushButton* advancedToggle = nullptr;
    QLabel* advancedHint = nullptr;
    QGroupBox* advancedGroup = nullptr;
    QWidget* advancedPanel = nullptr;
    QGroupBox* cacheGroup = nullptr;
    QCheckBox* recordPrescanCache = nullptr;
    QSpinBox* targetCount = nullptr;
    // v3.15.x（P1）：结果同质化开关从设置页前移到搜索页 ③ 结果要求（方案预设同步勾选）。
    QCheckBox* allowHomogeneous = nullptr;
    QCheckBox* smartRange = nullptr;

    QWidget* startPointRow = nullptr;
    QSpinBox* startX = nullptr;
    QSpinBox* startZ = nullptr;

    QSpinBox* threads = nullptr;
    QLabel* threadsHint = nullptr; // v3.3.9（任务书 3.1）：线程数过大时常驻提示
    // v3.4.0：构建范围页控件（范围与搜索页同一份，预算 = cache.maxSizeMB）
    QSpinBox* bMinX = nullptr;
    QSpinBox* bMaxX = nullptr;
    QSpinBox* bMinZ = nullptr;
    QSpinBox* bMaxZ = nullptr;
    QSpinBox* bBudget = nullptr;
    QPushButton* bEstimate = nullptr;
    QPushButton* bStart = nullptr;
    QPushButton* bAbort = nullptr;
    QProgressBar* bBar = nullptr;
    QLabel* bText = nullptr;
    QLabel* bSummary = nullptr;
    QLabel* bSummaryLive = nullptr; // v3.4.12：构建预估实时显示（读控件值，不读 config 文件）
    QLabel* bPath = nullptr;
    // v3.3.9（任务书 1.1）：缓存构建模式（唯一可写缓存的模式）+ 说明行
    QCheckBox* buildMode = nullptr;
    QLabel* buildHint = nullptr;
    QCheckBox* gpuCheck = nullptr; // v3.2.1：启用 GPU 加速（实验性），默认关闭
    QLabel* gpuStatus = nullptr;   // GPU 状态文本
    QPushButton* start = nullptr;
    QPushButton* cancel = nullptr;
    QPushButton* settings = nullptr;    // v3.3.6（Bug 3）：工具栏 [⚙ 设置]（开始搜索左侧）
    QProgressBar* progress = nullptr;   // v3.3.6：工具栏下方进度行
    QWidget* searchStatus = nullptr;    // v3.5.28：工具栏搜索状态面板
    QLabel* searchStage = nullptr;      //  阶段（搜索中/匹配中/排序中）
    QLabel* progressInfo = nullptr;     // 进度补充说明（状态栏）
    QLabel* progressStage = nullptr;    // v3.3.4：阶段文字（扫描/匹配/排序）
    QLabel* progressElapsed = nullptr;  // v3.3.4：已用时（状态栏）
    QLabel* progressEta = nullptr;      // v3.3.4：预计剩余（状态栏）
    QLabel* progressPercent = nullptr;  // v3.3.5 Bug 7：进度百分比
    QLabel* resourceMonitor = nullptr; // v3.15.5.1：顶栏实时 CPU/GPU/RAM 占用率

    QPushButton* copyBtn = nullptr;
    QPushButton* afkBtn = nullptr;   // v3.5.2（任务 1）：结果头「挂机点」入口
    QPushButton* mapBtn = nullptr;   // v3.5.2（任务 2）：结果头「地图」入口
    QPushButton* contactBtn = nullptr;
    QPushButton* helpBtn = nullptr;   // v3.3.3：帮助 / 使用教程
    QComboBox* sortCombo = nullptr;   // v3.3.3：结果排序（距离 / 密度）
    // v3.3.4：右侧「信息栏 + QTextEdit」
    QTextEdit* resultView = nullptr;
    QLabel* infoStats = nullptr;

    // v3.3.0：设置区滚动容器（自检截图/滚动定位用）
    QScrollArea* mainScroll = nullptr;

    // v3.16.x（搜索页四组重排）：① 搜索内容 / ② 搜索方式 / ③ 结果要求 / ④ 执行设置
    QGroupBox* searchContentGroup = nullptr;  // ① 搜索内容（图案/农场搜索 + 方案预设 + 图案编辑器 / 区域形状）
    QGroupBox* searchMethodGroup = nullptr;   // ② 搜索方式（环形扫描方式 / 匹配算法）
    QGroupBox* requirementGroup = nullptr;    // ③ 结果要求（范围/覆盖率下限/环形选项/停止与数量）
    QGroupBox* executionGroup = nullptr;      // ④ 执行设置（线程/GPU/内存/缓存）
    QWidget* shapeRow = nullptr;              // ①：区域形状行（仅农场模式可见）
    QWidget* coverageThresholdRow = nullptr;   // ③：最低覆盖率行（仅农场模式可见）
    QWidget* ringScanRow = nullptr;           // ②：环形扫描方式行（仅环形形状可见）
    QLabel* memoryBudgetLabel = nullptr;      // ④：RAM 预算摘要（只读）
};

} // namespace slime
