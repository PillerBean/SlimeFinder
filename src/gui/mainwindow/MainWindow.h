// MainWindow.h - 主窗口（史莱姆区块查找器 GUI）
//
// 交互流程：游戏版本 → 种子 → 范围(快速预设/边界截断) → 模式（严格图案 / 密度）→
// 搜索算法（精确 / 分层 / 快速估算 / 保守）→ 查询起点 → 开始搜索；
// 搜索在后台线程运行（OpenMP 并行），进度通过队列回调更新 UI，用户可随时取消。
// v3.1.0 新增：预设范围、世界边界自动截断、逐结果“复制为 Minecraft 命令”、
// 联系我们对话框、缓存容量限制（config.json）、logs/performance.log。
// v3.3.0 新增：算法模式选择（含参数与精度提示）、结果区模式标注与警告条。
// v3.3.3 新增：帮助/使用教程、GPU 加速临界值提示、进度分阶段文字、缓存状态标签刷新。
// v3.3.4 结构性重构（任务书 1/2）：QMainWindow 原生的菜单栏/工具栏/状态栏 +
// 中部垂直 QSplitter[水平 QSplitter(左 QScrollArea+6 分组 / 右 信息栏+结果 QTextEdit)]
// + 底部 QTabWidget（进度 / 反馈 / 日志 / 命令终端）；种子默认空、目标数量默认 1；
// 新增更新提醒（build_date.txt）与命令终端宿主（CommandHost）。
// 注意：按任务书要求**不做折叠、不搬移布局条目**。
#pragma once

#include <QMainWindow>

#include "core/AfkPlanner.h"
#include "core/FarmProjection.h"
#include "core/BiomeMap.h"   // v3.5.5：环形覆盖候选（成员用 slime::AfkCandidate）
#include <QString>
#include <QStringList>

class QTableWidget;    // v3.12.3：缓存包列表
class QIcon;           // v3.4.0：左导航 / 停靠图标（QPainter 绘制）
class QStackedWidget;  // v3.4.0：页面栈
class QListWidget;     // v3.4.0：更新历史版本索引
class QTreeWidget;     // v3.4.0：更新历史可展开列表
class QPushButton;     // v3.4.0：标签页 / 导航 / 停靠按钮
class QVBoxLayout;     // v3.4.3：搜索页参数列
class QToolButton;     // v3.4.1：左导航（上图案下文字）
#include <QList>       // v3.4.0：QList<QPushButton*>

#include <atomic>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "core/CacheManager.h"
#include "core/MemoryBudget.h"
#include "cache/CacheStore.h"
#include "core/MultiFarmPlanner.h"
#include "core/MultiFarmPredictor.h"   // v3.15.2（sim-upper）：模拟上界 V1 纯计算模型
#include "platform/windows/SystemMetrics.h" // v3.15.5.1：顶栏 CPU/GPU/RAM 采样
#include "core/SearchTask.h"
#include "core/SlimeEngine.h"
#include "core/TimingModel.h"   // v3.15.x：本机耗时函数拟合
#include "gui/panels/CommandTerminal.h" // v3.3.4：命令宿主接口（CommandHost）
#include "gui/dialogs/SettingsDialog.h"  // v3.3.5：程序设置（AppSettings + 五标签页对话框）

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGroupBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QMenu;
class QPoint;
class QProgressBar;
class QPushButton;
class QRadioButton;
class QResizeEvent;
class QScrollArea;
class QSpinBox;
class QSplitter;
class QStackedWidget;
class QTextEdit;
class QTimer;
class QToolBar;
class QToolButton;

class FeedbackPanel;
class PrescanCachePanel; // v3.3.4：底部「反馈」分类（v3.3.6 改版：时间顺序 + 过滤成功）
class LogPanel;      // v3.3.4：底部「日志」分类
class ProgressStreamPanel; // v3.3.6：底部「进度」分类（累积式纯文字流水）
class MapPreviewWidget;   // v3.5.4：搜索页内嵌地图（全局类，勿在 namespace slime 内重复声明）
class CacheCoverageMap;   // v3.12.3：缓存覆盖地图

namespace slime {

namespace gui {
class TelemetryClient;
}

class QmlUiBridge;

class MainWindow : public QMainWindow, public CommandHost {
    Q_OBJECT
public:
    // v3.5.20：按设置显示主窗口（无边框全屏 / 窗口最大化）—— main() 在构造后调用
    QString successProbabilityText(int64_t areaX, int64_t areaZ) const;  // v3.6.6：成功率预测
    void updateSimDistanceNote();                 // v3.6.18：模拟距离提示
    void clearResultsForNewSearch();               // v3.6.19：新搜索前清场
    void updateStartEnabled();                    // v3.6.5：条件不足时灰掉开始按钮
    void restartApplication();                    // v3.6.6：自动重启
    void startLanguageWatch();                  // v3.6.4：英文模式下周期重翻译
    void checkGpuCrashLoopOnStartup();          // v3.6.2：GPU 驱动崩溃后自动降级
    void saveMapVersionToConfig();               // v3.5.26：群系版本写入 config.json
    void showWithMode();
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    // 无界面自检（预设/边界/命令/结果/配置/整图估算/算法模式/界面结构），供 CI 与发布前冒烟使用
    int runSelfTest();

    // v3.15.x（质量验证）：无界面“全图环形搜索”探针（env 驱动，输出最终候选表，供质量对照）。
    int runRingProbe();
    int runMultiFarmProbe();
    int runSelfTest315();

    // v3.3.4（任务书 2.4）：命令终端宿主 —— 命令执行与搜索线程独立，立即生效（可插队）
    QString runCommand(const QString& cmd, const QStringList& args) override;
    QStringList commandNames() const override;
    QString commandHelp(const QString& cmd) const override;
    QString commandFormatHint(const QString& line) const override;
    CommandHost::Completion completeCommand(const QString& line, int cursor) const override;

protected:
    void closeEvent(QCloseEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override; // v3.3.0：窗口尺寸变化后重算换行标签高度

private slots:
    friend class QmlUiBridge;
    void onVersionChanged();
    void onModeChanged();
    void editPattern();
    void importCache();
    void clearCache();
    void startSearch();
    void cancelSearch();
    // QML 窗口关闭：取消并等待后台搜索/构建结束；返回 false 表示 5s 内仍有任务未停。
    bool shutdownForExit(int timeoutMs = 5000);
    void copyResults();
    void updateCacheStatusUi();
    void updateMemoryBudgetUi();   // v3.15.x：搜索页 C 组 RAM 预算摘要（只读）
    void syncRingRadiusFromSettings();    // v3.15.x：m_settings 环形内外半径 → 搜索页控件
    void showContact();
    void showCredits();   // v3.7.5：鸣谢名单
    void showTelemetryDialog();   // v3.10.12.12：匿名统计说明/开关
    void updateTelemetryNotice(); // v3.10.12.12：刷新状态栏公告
    void applyPreset(int halfSpan);
    void applyFullscreenMode();                 // v3.5.20：立即套用全屏方式
    void toggleFullscreenMode();                // v3.5.20：F11 切换
    void applyLanguage();                       // v3.5.27：按翻译表递归改写界面文案
    void retranslateModeUi();                  // v3.5.19：语言切换后刷新已迁移文案
    void setSearchRadius(int radiusChunks);   // v3.5.16：半径 ⇒ 正方形范围 [-r, r-1]
    void syncRadiusFromRange();               // v3.5.16：范围被改动时反推半径显示
    void clampRangeToBound();
    // v3.3.4：菜单/工具栏动作
    void showEnableLogDialog(); // 工具 → 启用日志…（隐蔽入口，两级选项）
    void exportResultsToFile(); // 文件 → 导出结果 Ctrl+S
    void copyAllCommands();     // 编辑 → 复制全部命令
    void clearResults();        // 编辑 → 清空结果 Ctrl+L
    void resetLayout();         // 查看 → 恢复默认布局 Ctrl+0
    void showAboutDialog();     // 帮助 → 关于
    void openReleasePage();     // 帮助 → 检查更新（GitHub/镜像/网盘对话框）
    void openPanPage();         // 帮助 → 网盘下载页（国内备用，手动）
    void highlightSeedField();  // v3.3.4（任务书 4.2）：种子输入框高亮闪烁
    void captureUiScreenshots(const QString& prefix); // v3.3.4（任务书 7）：UI 截图验证
    // ---- v3.3.5：Bug 2/4/5/6 与优化 4/5 ----
    void showGpuStatus();        // 工具 → GPU 状态（设备/显存/CU/实测吞吐 + 「不一定更快」提醒）
    void showAfkDialog();        // v3.5.2（任务 1）：工具 → 挂机点（环形覆盖，1/16 区块精度）
    void showMapDialog();        // v3.5.2（任务 2）：工具 → 地图预览（史莱姆区块/结果/挂机点）
    void toggleLogging();        // 工具 → 启用日志… / 关闭日志（动态切换）
    void updateLogMenuText();    // 按当前日志模式刷新菜单项文字
    void showProgramSettings();  // 工具 → 程序设置…（五标签页模态对话框）
    void applyAppSettings(const struct AppSettings& s); // 应用设置（立即生效 + 写 config.json）
    void loadAppSettings();      // 从 config.json 读取设置到 m_settings
    void startGpuBenchmark();    // Bug 6：后台真实基准（CPU/GPU 各两档）→ 实测吞吐率
    void updateGpuBenchmarkUi(); // 基准完成后刷新实测吞吐文案
    void applyThemeFromSettings(); // v3.3.6（任务书 4.7）：按设置切换浅色/深色/跟随系统
    void installWheelFilter();   // 优化 4：给全部 QSpinBox/QDoubleSpinBox 装滚轮过滤器
    bool eventFilter(QObject* watched, QEvent* ev) override; // 优化 4：滚轮开关
    bool forwardWheelToScrollArea(QWidget* from, QWheelEvent* we); // v3.5.1：把滚轮转交外层滚动区
    void keyPressEvent(QKeyEvent* ev) override;                 // v3.5.1：Esc = 取消进行中的任务

    void updateElapsedUi();     // v3.3.4：进度行/状态栏（已用时 / 预计剩余）
    void updateResourceMonitor(); // v3.15.5.1：顶栏 CPU/GPU/RAM 占用率
    // ---- v3.3.6（任务书）----
    void appendProgressStreamLine(); // 调整 3：每 0.5 秒向「进度」分类追加一条流水
    void selectBottomCategory(int index); // 调整 2：底部左侧竖排导航切换
    void updateNavBadges();          // 调整 2：仅「反馈」显示 ⚠️/❌ 计数

private:
    struct Widgets;
    // v3.15.x：命令终端 setting 分支（键名统一 lower_snake_case）。
    QString runSettingCommand(const QStringList& args);
    QStringList settingKeys() const;
    QString settingAllowed(const QString& key) const;
    QString settingCurrent(const QString& key) const;
    QString applySetting(const QString& key, const QString& value, bool* ok);
    struct RunInfo {
        Version version = Version::Java;
        SearchOptions options;                   // v3.3.0：完整选项（性能日志做精确模式对照）
        Rect region;
        int64_t targetCount = 1;                 // v3.3.4：默认 1（任务书 4.3）
        int64_t startX = 0;
        int64_t startZ = 0;
        bool mergeCacheAfter = false; // Bedrock + 使用缓存 + 未全覆盖 → 完成后合并缓存
        bool cacheWasUsed = false;
    };

    // v3.15.x：本机耗时函数拟合 —— 预测上下文/样本记录
    slime::TimingContext makeWindowTimingContext(const slime::SearchOptions& opt, const RunInfo& info) const;
    QString timingPredictionText(const slime::SearchOptions& opt) const;
    void recordWindowTimingSample(const slime::SearchReport& report, const RunInfo& info);

    // ---- 界面构建（v3.3.4 分层构建，层级 ≤ 8）----
    void buildUi();
    // v3.3.8.1（任务书 1.3）：把「选文件」与「后台线程读取 + 进度条 + 合并」拆开，
    //   便于 GUI 自检在不弹文件对话框的前提下驱动**同一条生产路径**（导入大缓存不冻结）。
    void importCacheFromPath(const QString& path, bool showProgressDialog, bool showResultDialogs);
    void buildMenus();    // QMainWindow 原生菜单栏（文件/编辑/查看/工具/帮助）
    void buildToolBar();  // QMainWindow 原生工具栏（开始/取消/导入/清除/帮助 + 更新徽章）
    void showResultContextMenu(const QPoint& pos); // 结果视图右键菜单（复制选中/该条命令/全部命令）

    void applyVersionDefaults();
    void applyVersionUi();
    void setInputsEnabled(bool on);
    void setRunningUi(bool running);
    void setStatus(const QString& text);
    void logSearchParams(const SearchOptions& opt);
    void onSearchFinished(const SearchOutcome& out, const RunInfo& info, int runId); // v3.3.7：带运行编号（陈旧事件丢弃）
    void onSearchFinishedReport(const SearchReport& report, const RunInfo& info, int runId);
    bool confirmHighHitEstimate(const slime::HitEstimate& estimate, bool forceModal = false);
    QString describeResultsText(const SearchOutcome& out, const RunInfo& info) const;
    // v3.9.10（过程可视化）：把搜索过程（阶段耗时 / GPU 使用与回退原因 / 停止语义）汇成多行文本
    QString processSummaryText(const SearchOutcome& out) const;
    // v3.9.11：结果要求方案（预设）—— 只控制会改变结果的开关；GPU 等加速开关不参与
    void applyResultConflicts();
    void updateAdvancedVisibility();
    // v3.3.4：结果以文本形式显示在右侧 QTextEdit（可选中、可右键复制命令）
    void populateResultText(const SearchOutcome& out, const RunInfo& info);
    void runRingSearch();   // v3.5.5：环形覆盖搜索分支
    // v3.14.5（flow-ring-async）：环形规划交给后台 SearchJob；worker 结果放在 shared_ptr 里，
    //   完成回调经 QMetaObject::invokeMethod 排队回到 GUI 线程，再由 finishRingSearch 落地。
    struct RingSearchResult;
    using RingSearchResultPtr = std::shared_ptr<RingSearchResult>;
    // v3.15.x（flow-ring-cancel2）：worker → GUI 完成事件的投递门。
    //   worker 只在持有 mu 且 window 非空时投递；析构先持锁把 window 置空，
    //   因此「安全丢弃（detach）后台线程」之后也不会再向正在销毁的 this 投递事件。
    struct RingUiGate {
        std::mutex mu;
        MainWindow* window = nullptr;
    };
    void finishRingSearch(const RingSearchResultPtr& result);
    // 关闭窗口 / GUI 自检共用：两阶段取消 + 有界等待；返回是否已到 Finished。
    bool stopRingSearchForShutdown(int timeoutMs);
    bool waitForRingSearchIdle(int timeoutMs);   // GUI 自检：泵事件直到环形任务结束
    bool ringSearchUsesGpuNow() const;           // QML 硬件面板：本次环形运行中 GPU 是否真正参与
    bool ringPrescanCacheHitNow() const;         // QML 动效：本次运行是否命中预筛种子/位图缓存
    void showRingInterimResults();                // v3.15.x：消费渐进式中间候选并刷新结果列表
    void updateSearchShapeEnabled(); // v3.5.6：环形模式下置灰无关选项
    // v3.16.x：搜索大类 / 农场子模式
    bool isPatternSearch() const;
    bool isFarmSearch() const;
    bool isSingleFarmMode() const;
    bool isMultiFarmMode() const;
    void runMultiFarmSearch();
    void updateMultiFarmEstimate();
    void onMultiFarmFinished(const MultiFarmResult& result);
    // v3.18.5：多人结果卡片的地图联动（只切换已得方案的地图 overlay，不重新搜索）。
    void focusMultiPlan(int index);
    void applyMultiFarmPlanMapView(const MultiFarmPlan& plan);
    void stopMultiFarmForShutdown();
    // v3.15.2（UI 需求 3）：多人农场 → 底部「过程 · 进度」流水（GUI 线程调用；按墙钟限速）。
    // force=true 用于开始/结束/取消等关键节点（不受 500ms 节流限制）。
    void appendMultiFarmStreamLine(const QString& line, int64_t elapsedMs, bool force = false);
    // v3.15.2（sim-upper）：多人农场「模拟上界」（统计模拟参考，明确未标定）。
    // 语义：搜完全区域时只有 q 概率存在达到该模拟上界的优质结果；不是严格数学上界。
    // q 在搜索开始时快照并随其它输入一起锁定；搜索中样本数≥64 且 stddev>0 时冻结 U，
    // 之后只更新当前最优/模拟上界比值；空闲时参数/q 变化会清空面板（避免展示过期模拟）。
    void invalidateMultiFarmSimulation();                 // 清空状态 + 面板显示「—」
    void resetMultiFarmSimulationForSearch(int64_t candidateCount, double probability);
    void updateMultiFarmSimulationLabels();               // 按 m_multiSim 刷新面板
    void observeMultiFarmBestForSim(int64_t bestScoreScaled);
    void freezeMultiFarmSimulation(const MultiFarmProgress& progress);
    void finishMultiFarmSimulation(const MultiFarmResult& result, int64_t finalBestScaled);
    void appendMultiFarmSimStreamLine(const QString& line, int64_t elapsedMs, bool force = false);
    void toggleResultPane();
    void adjustMapSquare();
    void fillResultTable();
    void activateResultRow(int row);          // v3.14.1：点击结果行统一跳转+常绿标记
    void applyResultRowHighlight();           // 重绘当前/最近跳转行
    int64_t m_resultTextTotal = 0; // 当前结果文本中的结果条数（供复制全部命令使用）
    // v3.3.3：结果排序（只改显示顺序，不改变结果集合与复制内容）
    void applyResultSort();
    QString cacheCommandFor(const MatchResult& r) const;
    std::filesystem::path appDirPath() const;
    int startBlockX() const;
    int startBlockZ() const;
    int startChunkX() const;
    int startChunkZ() const;
    int versionBound() const noexcept;
    int64_t cacheMaxBytes() const;
    void writePerformanceLog(const SearchOutcome& out, const RunInfo& info) const;
    // v3.3.0：算法模式（精确/分层/快速估算；v3.14 撤除保守对照）
    void saveUiStateToConfig();        // 写回 config.json（保留其它配置块）
    QString algorithmDisplayName() const;
    void writeConfigFile(bool gpuEnabled, const QStringList& terminalHistory); // 整体写回
    // v3.3.0：界面截图（SLIME_SHOT=<前缀> 时自检过程中输出，便于核对文字是否被遮挡）
    void saveWindowShot(const QString& prefix, const QString& tag);
    void reserveWrappedHeight(QLabel* label); // 依据文本与可用宽度预留换行高度（防裁剪）
    // v3.2.1：GPU 加速（默认关闭，完全由用户勾选控制；不可用自动回退 CPU）
    bool gpuEnabledFromConfig() const;          // 读取 config.json 的 gpu.enabled（缺省 false）
    void saveGpuEnabledToConfig(bool enabled);  // 写回 config.json
    void ensureGpuScanOnce(bool forceRetry = false); // 勾选时初始化并检测一次；forceRetry 允许失败后重试
    // v3.17.2: startup OpenCL probing runs on a worker thread; the window and
    // event loop stay responsive while the driver initializes.
    void startGpuProbeAsync();
    void pollGpuProbeAsync();
    void finishGpuProbeAsync();
    bool waitForGpuProbe(int timeoutMs = -1);
    void onGpuCheckChanged(Qt::CheckState state);
    // v3.15.4（GPU 开关审计）：主开关的**运行时**实时判定 —— 所有注入点必须走这里，
    //   不能因为「曾经检测成功」(m_gpuScan/m_gpuAvailable) 就在取消勾选后继续使用 GPU。
    bool gpuAccelerationEnabled() const;
    // v3.15.4：新建搜索/规划任务前取 GPU 会话 —— 主开关关闭或不可用时一律返回 nullptr；
    //   已启用但尚未探测（或上次失败）时先完成一次探测。所有执行路径（图案/环形/多人）统一走这里。
    slime::GpuScan* gpuScanForNewRun();
    // v3.15.4：把次级 GPU 选项（图案流式 / 占用率上限）同步到引擎环境变量。
    //   主开关关闭时强制 pattern=0、limit=100，避免旧环境变量让引擎侧仍有 GPU 行为。
    void applyGpuRuntimeTuningEnv() const;
    // v3.15.4：主开关关闭时禁用「图案 GPU 流式 / GPU 占用率」次级控件（搜索运行期由
    //   setInputsEnabled 统一锁定时不调用本函数）。
    void updateGpuSecondaryEnabled();
    // v3.15.4：启动时按 settings.autoLoadCache 决定是否加载缓存索引（此前该开关不生效）。
    void loadCacheStoreAtStartup();
    // v3.15.3：启动时从 config 恢复 GPU 选项（gpu.enabled + 设置里的 defaultGpu），
    // 不在这里触发 OpenCL 探测 —— 探测统一由启动定时器/用户勾选调用 ensureGpuScanOnce()。
    void restoreGpuOptionAtStartup();
    // v3.15.3：启动时 GPU 检测 —— 只要 GPU 已启用（恢复或勾选）就自动检测一次；
    // 已禁用则明确显示「未启用」。不再依赖已删除的 autoCheckGpuAtStartup 开关。
    void maybeAutoCheckGpuAtStartup();
    void updateGpuStatusUi();                   // 状态文本（未启用/检测中/可用/不可用）
    // v3.3.6（任务书 Bug 2）：彻底移除临界值；GPU 相关只剩「设备信息 + 实测吞吐 + 提醒文案」
    QString gpuReminderText() const;  // 「GPU 加速不一定比纯 CPU 强…」提醒（tooltip 与状态对话框共用）
    QString gpuStatusText() const;    // GPU 状态对话框正文（自检直接断言，不弹窗）
    bool darkTheme() const;           // v3.3.6：当前是否深色（少数内联状态色据此切换）
    void applyInlineThemeColors();    // v3.3.6：主题切换后刷新这些内联状态色
    std::shared_ptr<slime::GpuScan> m_gpuScan;  // 检测成功后的提供者（可为空）
    std::future<std::pair<std::shared_ptr<slime::GpuScan>, std::string>> m_gpuProbeFuture;
    QTimer* m_gpuProbePoll = nullptr;
    bool m_loadingConfig = false;               // 载入 config 时抑制复选框写回
    bool m_gpuProbeDone = false;                // 是否已检测（成功/失败均为最终状态）
    bool m_gpuAvailable = false;                // 最近一次检测结果
    std::string m_gpuProbeReason;               // 不可用原因（日志/状态展示）
    // v3.1.1：整图（世界边界）搜索确认——基于本机实测速率的动态耗时估算
    bool confirmWholeMapSearch(bool applyRange, int halfSpan);
    SearchOptions wholeMapOptions(int halfSpan) const;
    bool m_wholeMapConfirmed = false;

    // ---- v3.3.4（任务书 2.2/2.3）：反馈与日志辅助 ----
    void addFeedback(int level, const QString& message); // level: 0 错误 / 1 警告 / 2 信息 / 3 成功
    void addError(const QString& message);               // 错误 + 自动切到反馈标签页
    // ---- v3.3.4（任务书 2.4）：命令终端历史持久化 ----
    void saveTerminalHistoryToConfig(const QStringList& history);
    QStringList loadTerminalHistoryFromConfig();
    // v3.3.4（任务书 3）：更新提醒（本地、不联网）
    void initUpdateReminder();      // 读取 build_date.txt，必要时显示徽章
    QString releasePageUrl() const; // 网盘/发布页地址

    // v3.4.0（ui_prototype/SlimeFinder-UI.html）：左导航 + 标签页 + 页面栈 + 底部停靠面板
    void showPage(int page);            // 切换页面（标签页与左导航同源）
    void showDock(int index);           // 展开底部停靠面板并切到第 index 类
    void hideDock();                    // 收起停靠面板（高度归 0）
    QWidget* buildCachePageV2();        // v3.12.3：缓存页紧凑重构
    void reloadV3CacheAfterImport();     // v3.12.3：导入后重新扫描缓存
    void buildV340Pages();              // 构建范围 / 设置 / 更新历史 / 控件状态 四页
    void showBuildEstimate();           // 构建预估（构建范围页「预估」按钮）
    QColor themedIconColor() const;                  // v3.4.8：自绘图案的当前主题取色（切主题立即重绘）
    void refreshThemedIcons();                       // v3.4.8：按当前主题重建导航/停靠图案
    void resetAllSettings();                         // v3.4.8：恢复所有设置（出厂默认值）
    void setBuildModeActive(bool on);                // v3.4.9：构建模式状态（搜索页开关已移除）
    void scheduleConfigWrite();                      // v3.4.11：配置写盘合并（空闲 500ms 落盘）
    void flushPendingConfigWrite();                  // v3.4.11：立即落盘（滑块释放/退出前）
    void syncSettingsPageFromState();                // v3.4.11：真实状态 → 设置页（单向收敛）
    void pushSearchRangeToBuild();                   // v3.4.9：搜索页范围 → 构建页（同一份数据）
    void updateBuildEstimateLive();                  // v3.4.12：构建预估实时刷新（读控件）
    QIcon v340NavIcon(int kind, double scale = 1.0); // v3.4.6：scale 供选中动画        // 左导航线性图标（QPainter 绘制，20×20）
    QPushButton* m_dockCollapse = nullptr;            // v3.4.8：停靠面板收起按钮（主题切换需重绘图案）
    QIcon v340DockIcon(int kind);       // 停靠图标条（0..3 分类 + 4 收起）
    int currentPage() const { return m_currentPage; }

    QStackedWidget* m_pageStack = nullptr;
    QWidget* m_navColumn = nullptr;
    // v3.9.15：顶部全局设置栏（平台 / 游戏版本 / 世界种子）
    QWidget* m_topBar = nullptr;
    QHBoxLayout* m_topBarLay = nullptr;
    QLabel* m_tabHint = nullptr;
    QList<QPushButton*> m_tabButtons;     // v3.4.1：标签页已移除（保留空列表，showPage 兼容）
    QList<QToolButton*> m_navButtons;     // v3.4.1：左导航改 QToolButton（上图案下文字）
    QList<QPushButton*> m_dockIcons;
    int m_currentPage = 0;
    int m_dockHeight = 240;             // v3.10.1：过程面板（右列下半）收起前高度
    QLabel* m_dockTitle = nullptr;      // v3.10.1：过程面板标题（"过程 · 进度"）
    std::vector<QToolButton*> m_dockHeadTabs;   // v3.10.1：过程面板标题栏页签（进度/反馈/日志/命令）
    QToolButton* m_dockToggleBtn = nullptr;     // v3.10.2：过程面板 收起/展开 按钮
    bool m_dockCollapsed = false;               // v3.10.2：过程面板是否只保留标题行
    QVBoxLayout* m_paramLay = nullptr;        // v3.4.3：搜索页参数列（挂构建「额外选项」）
    QWidget* m_buildExtra = nullptr;          // v3.4.3：缓存构建额外选项（勾选构建模式才显示）
    SettingsDialog* m_settingsPage = nullptr; // 设置页（嵌入 SettingsDialog 内容）
    QTimer* m_settingsApplyTimer = nullptr;   // v3.4.2：设置立即生效（250ms 去抖）
    // v3.4.10：排序按钮已移除（任务书要求严格按版本号排序）

    // ---- v3.3.9（任务书 1.1）：缓存构建模式（唯一可写缓存的模式；分段构建 + 落盘 + 中断续传）----
    bool buildModeActive() const;
    // v3.10.8：把本次搜索的**全部有效参数**写成一行指纹（排查「预设快/自定义慢」）
    QString searchOptionsFingerprint(const SearchOptions& opt) const;
    // v3.10.8：把本次搜索的**全部有效参数**写成一行指纹（排查「预设快/自定义慢」）
    bool prepareBuildRun(SearchOptions& opt, RunInfo& info); // 预估/上限确认/分段；false = 用户放弃
    void launchBuildBand();                                   // 启动当前分段（续跑时反复调用）
    void handleBuildBandFinished(const SearchOutcome& out, int runId);
    void updateBuildProgressUi(bool scanning);                // 四项进度 + 「缓存扫描/新区域扫描」
    int64_t buildTotalChunks() const;                         // 本次构建范围的总区块数（去重口径）
    void updateBuildHintUi();                                 // 勾选状态 → 提示文字 + 控件可用性

    int m_lastEffectiveThreads = 0; // v3.3.9（任务书 2.2）：最近一次生效线程数（CPU 上限接线自检用）
    bool m_buildActive = false;
    bool m_buildModeActive = false;
    // v3.10.7：进入缓存构建会临时强制「基岩版」；退出时必须恢复用户原本的平台
    bool m_preBuildWasBedrock = false;
    bool m_buildSavedVersion = false;  // v3.4.9：是否处于缓存构建模式（取代原搜索页开关）
    bool m_rangeSyncGuard = false;   // v3.4.9：搜索页/构建页范围同步的递归保护
    bool m_settingsSyncGuard = false; // v3.4.11：设置页 ←→ m_settings 程序化同步的抑制标记
    bool m_configWritePending = false; // v3.4.11：是否有待落盘的配置改动
    int m_configWriteCount = 0;        // v3.4.11：config.json 实际写入次数（自检断言合并写）
    QTimer* m_configWriteTimer = nullptr; // v3.4.11：合并写定时器（单次触发，500ms）
    bool m_buildStopRequested = false; // v3.3.9.1：越界/异常时的强制收尾标记      // 当前正在跑缓存构建（分段续跑由它驱动）
    SearchOptions m_buildBaseOpt;    // 构建基础选项（每段只改 minZ/maxZ）
    RunInfo m_buildRunInfo;
    std::vector<Rect> m_buildBands;
    size_t m_buildBandIndex = 0;
    int64_t m_buildDoneChunks = 0;   // 已完成分段累计（引擎口径，含块间重叠）
    int64_t m_buildSkippedTotal = 0; // 已完成分段里「因缓存已覆盖而跳过」的区块数
    int64_t m_buildSavedEntries = 0; // 增量建缓存已写入磁盘的去重条目累计
    qint64 m_buildStartMs = 0;

    Widgets* m_w = nullptr;
    std::unique_ptr<CacheManager> m_cache;
    std::shared_ptr<CacheManager> m_activeSearchCache; // v3.15.x：小范围直读缓存
    std::unique_ptr<gui::TelemetryClient> m_telemetry; // v3.10.12.12：默认关闭，用户主动开启才发送
    QLabel* m_telemetryNotice = nullptr;               // v3.10.12.12：状态栏里的开启公告
    std::filesystem::path m_cacheFile;
    std::filesystem::path m_cacheDir; // v3.12.3：新目录缓存
    bool saveV3Cache();
    std::unique_ptr<slime::cache::CacheStore> m_cacheStore;
    QTableWidget* m_cacheDownloadTable = nullptr;
    CacheCoverageMap* m_cacheCoverageMap = nullptr;
    QLabel* m_cacheLocalEmpty = nullptr;
    QLabel* m_cacheDownloadEmpty = nullptr;
    QPushButton* m_cacheBuildBtn = nullptr;
    QTableWidget* m_cacheLocalTable = nullptr;
    QTabWidget* m_cacheTabs = nullptr;
    QLabel* m_cacheDownloadSummary = nullptr;
    QLabel* m_cacheLocalSummary = nullptr;
    QLabel* m_cacheLegacyNotice = nullptr;
    void refreshCacheUi();
    Pattern m_pattern;      // 当前绘制图案（strict 模式）
    bool m_patternSet = false;
    bool m_running = false;
    // v3.18.x: precise engine progress for QML two-decimal display (not the 0.1%-step widget bar).
    double m_exactProgress = 0.0;
    bool m_exactProgressValid = false;
    bool m_uiQuiet = false; // 自检时抑制模态对话框
    int64_t m_searchStartMs = 0; // 本次搜索开始时刻（epoch ms，性能日志用）
    bool m_pendingEstimateValid = false;
    double m_pendingEstimateSec = 0.0;
    QString m_pendingEstimateFingerprint;
    SearchTask m_task;
    SearchJob m_ringJob;
    QString m_lastResultText; // 最近一次完整结果文本（供“复制结果”）
    // v3.3.3：保留最近一次搜索结果，用于结果区排序（只改显示顺序）
    SearchOutcome m_lastOutcome;
    SearchReport m_lastReport;
    RunInfo m_lastInfo;
    bool m_hasLastOutcome = false;
    bool m_bedrockRiverNoticeShown = false;
    bool m_stageWasMatching = false; // v3.3.3：进度阶段文字（扫描→匹配 切换提示只显示一次）

    // ---- v3.3.4：中央分区 / 底部面板（v3.3.6：改为左竖排导航 + 右内容区）----
    QHBoxLayout* m_progressRow = nullptr; // v3.3.6：工具栏下方进度行（横跨整窗，约 28px）
    QWidget* m_progressRowWidget = nullptr; // 进度行容器（自检断言位置/高度用）
    QSplitter* m_vSplit = nullptr;
    int m_mapJavaVersionId = 0;        // v3.5.4：地图群系版本
    slime::WorldGenOptions m_worldGen; // Java 世界生成类型（默认/巨大化同类、群系巨大化、单一群系）
    QWidget* m_mapPanel = nullptr;     // v3.5.4：搜索页右侧地图面板
    std::vector<slime::AfkCandidate> m_lastAfk;
    std::unique_ptr<slime::BiomeMap> m_ringBiome;   // v3.5.7：环形加权复用
    int m_ringBiomeVersion = -1;
    int64_t m_ringBiomeSeed = 0;   // v3.5.5：环形覆盖的候选点
    slime::WorldGenOptions m_ringBiomeWorldGen; // Java world type of cached ring BiomeMap
    QWidget* m_mapPlaceholder = nullptr;
    MapPreviewWidget* m_map = nullptr;
    QWidget* m_resultPane = nullptr;   // v3.5.5：结果面板（可折叠）
    QToolButton* m_resultToggle = nullptr;
    QLabel* m_resultCountLabel = nullptr;
    QToolButton* m_mapToggle = nullptr;
    QSplitter* m_rightSplit = nullptr;
    QTimer* m_mapSyncTimer = nullptr;
    QPoint m_resultClickPos;
    int m_mapFollowChunkX = 0;
    int m_mapFollowChunkZ = 0;
    int m_activeResultOriginal = -1;   // v3.14.1：最近跳转的原始结果序号（常绿行）
    bool m_mapViewInitialised = false;
    bool m_pendingShowMode = false;   // v3.5.20：窗口尚未显示时的待办全屏
    QAction* m_toolBarSpacerAction = nullptr;
    QTimer* m_langTimer = nullptr;
    bool m_rightSplitUserMoved = false;
    int m_mapPaneHeight = 0;
    // v3.10.0：三纵列布局 —— 中间地图列
    QWidget* m_mapColumn = nullptr;
    QVBoxLayout* m_mapColLay = nullptr;
    int m_mapPaneWidth = 660;
    QWidget* m_mapSpacer = nullptr;      // v3.6.9.1：折叠时才显示，吸收剩余空间
    QWidget* m_resultSpacer = nullptr;   // v3.6.9.1：同上（结果面板）             // v3.6.8：折叠前的地图面板高度，展开时恢复  // v3.6.6：用户拖过分隔条后不再自动改尺寸
    bool m_restartPending = false;
    int m_lastRingOuter = 0;      // v3.6.18：本次环形搜索的有效外沿（模拟距离可能收窄）
    double m_minCoverageBeforeRing = 0.3;  // v3.10.12.10：切回正方形时恢复环形前的阈值
    double m_minCoverageCommitted = 0.3;   // v3.10.12.11：焦点离开后才判断“最小密度被改”
    // v3.15.x（flow-ring-cancel2）：取消标志用 shared_ptr 持有 —— 工作线程按值捕获它，
    //   即使窗口析构后线程被安全丢弃，也不会解引用 MainWindow 成员。
    std::shared_ptr<std::atomic<bool>> m_ringCancel = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<RingUiGate> m_ringUiGate = std::make_shared<RingUiGate>();
    // v3.15.x（UX-4）：正在运行的环形任务（GUI 线程只读 phase，用于顶部进度行/底部进度流水）。
    RingSearchResultPtr m_ringUiState;
    bool m_ringSearching = false;             // v3.10.12.11：环形搜索（含预筛）进行中
    // v3.15.4（GPU 开关审计）：最近一次搜索是否真的把 GPU 注入执行路径（自检/探针诊断用）。
    //   只反映「本次运行实际注入」，不是「检测过 GPU」；取消勾选后必须为 false。
    bool m_activeSearchUsesGpu = false; // 当前运行中的搜索/构建实际选择的后端（面板用）
    bool m_lastSearchGpuInjected = false;     // 图案/窗口搜索（startSearch）
    bool m_lastRingGpuInjected = false;       // 环形/单人农场搜索（runRingSearch）
    // v3.15.0：多人农场后台搜索状态
    bool m_multiFarmSearching = false;
    std::atomic<bool> m_multiFarmCancel{ false };
    std::thread m_multiThread;
    std::thread m_gpuBenchThread;
    std::vector<MultiFarmPlan> m_multiPlans;
    // v3.18.5：多人农场结果的「搜索时快照」与结果状态（供结构化结果卡/地图联动/摘要使用）；
    //   结果卡上的中心/半径/模式等必须来自发起搜索时的值，不能在完成时读取当前表单。
    QString m_multiResultState = QStringLiteral("idle"); // idle/running/complete/cancelled/budget/failed
    int m_multiResultCenterX = 0;      // 主世界方块（搜索时快照）
    int m_multiResultCenterZ = 0;
    int m_multiResultSearchHalf = 0;   // 主世界方块
    int m_multiResultScatterHalf = 0;  // 主世界方块
    int m_multiResultPortalCount = 0;
    int m_multiResultSearchMode = 0;   // 0=全量精确 1=快速全图
    int m_multiResultWorldGenType = 0;
    int m_multiResultSingleBiomeId = 0;
    qint64 m_multiResultElapsedMs = 0;
    // v3.15.3：最近一次多人农场计算的 GPU 使用诊断（GUI 自检/探针/日志用；镜像 result 字段）。
    bool m_lastMultiGpuRequested = false;
    bool m_lastMultiGpuUsed = false;
    bool m_lastMultiGpuScoreUsed = false;
    bool m_lastMultiGpuTopKUsed = false;        // v3.18.5：精确档候选池 top-K 由 GPU 产出
    int64_t m_lastMultiGpuTopKPositions = 0;
    int64_t m_lastMultiGpuTopKPoolEntries = 0;
    bool m_lastMultiGpuWeightUsed = false;      // v3.19.x：群系权重网格由 GPU 生成
    int64_t m_lastMultiGpuWeightCells = 0;
    bool m_lastMultiGpuLocalUsed = false;       // v3.19.y：精确档局域交换+并集评分由 GPU 完成
    int64_t m_lastMultiGpuLocalPositions = 0;
    bool m_lastMultiGpuFastEvalUsed = false;    // v3.19.x：快速档候选评估由 GPU 完成
    int64_t m_lastMultiGpuFastEvalPositions = 0;
    bool m_lastMultiGpuTierFast = false;
    int64_t m_lastMultiGpuBitmapCells = 0;
    int64_t m_lastMultiGpuScoreCandidates = 0;
    QString m_lastMultiGpuSkipReason;   // 位图/评分的首个跳过原因（拼接后展示/记录）
    // v3.15.2（UI 需求 3）：「过程 · 进度」流水的节流时间戳（最近一次追加行的任务已用时 ms）。
    // 只在 GUI 线程读写；worker 只通过 QMetaObject 队列回到 GUI 线程后再写面板。
    int64_t m_multiStreamLastMs = 0;
    // v3.15.2（sim-upper）：本次搜索的「模拟上界」状态。只在 GUI 线程读写。
    // 全部文案都写「模拟上界」；模型参考但未标定，不代表真实概率或保证。
    struct MultiFarmSimState {
        bool has = false;          // 已求得可用模拟上界
        bool frozen = false;       // 本次搜索已冻结 U（不再随样本变化）
        bool warning = false;      // ratio > 100%（模拟口径超出，需标定）
        double q = 0.05;           // 本次搜索快照的 q（0..1）
        int64_t candidateCount = 0;
        double upperScore = 0.0;   // 模拟上界 U（score 单位，非 scaled）
        double mean = 0.0;         // 统计均值（score 单位）
        double stddev = 0.0;       // 统计标准差（score 单位）
        int64_t sampleCount = 0;
        int64_t currentBestScaled = 0;   // 当前最优分（1e9 定点，与 plan.scoreScaled 同口径）
        int64_t previousBestScaled = 0;  // 上一次已知最优（用于「较上次最优」）
        bool hasBest = false;
        QString improvement;       // 最近一次「较上次最优」文本（首次 / +x.xx%（+x.xx 分）/ 同分）
        int64_t lastStreamMs = 0;  // 模拟上界流水行独立 500ms 节流
    } m_multiSim;
    int m_lastSearchUiMode = -1;   // 0=图案 1=单人 2=多人；切换时清空旧结果
    bool m_ringFinishDiscard = false;         // v3.14.5：关闭窗口时丢弃排队中的完成回调（不触碰销毁中的控件）
    QLabel* m_resultsNotice = nullptr;   // v3.6.5：结果区上方提醒   // v3.6.4：语言巡检定时器
    QPushButton* m_mapIconBtn = nullptr;   // v3.6.1：左栏图标条里的地图开关
    void updateMapFromForm(bool suppressStatus = false);
    void toggleMapPanel();
    void focusMapOnChunk(int chunkX, int chunkZ);
    void focusAfkCandidate(int index);   // v3.5.10：选中环形候选（只显示该环）
    void computeAfkForMap();
    QSplitter* m_hSplit = nullptr;
    QListWidget* m_nav = nullptr;         // v3.3.6：底部左侧竖排导航（进度/反馈/日志/命令）
    QStackedWidget* m_stack = nullptr;    // v3.3.6：底部右侧内容区
    FeedbackPanel* m_feedback = nullptr;
    PrescanCachePanel* m_prescanCachePanel = nullptr;
    LogPanel* m_logPanel = nullptr;
    ProgressStreamPanel* m_progressStream = nullptr;
    CommandTerminal* m_terminal = nullptr;
    QTimer* m_elapsedTimer = nullptr; // 进度行/状态栏的已用时刷新（200ms）
    QTimer* m_resourceTimer = nullptr; // v3.15.5.1：顶栏资源占用率刷新（1s）
    std::unique_ptr<SystemMetrics> m_systemMetrics;
    QTimer* m_streamTimer = nullptr;  // v3.3.6：进度流水追加定时器（500ms，仅搜索中）
    QLabel* m_statusSep = nullptr;    // v3.3.7.2（1.3）：状态栏临时消息与永久控件之间的分隔符
    double m_etaSec = 0.0;            // 最近一次进度回调给出的预计剩余秒数
    bool m_progressCallbackSeen = false; // 本次搜索是否收到过引擎进度回调
    double m_etaSmoothed = 0.0;       // 近期速度推算的平滑 ETA
    int64_t m_etaLastDone = 0;
    double m_etaLastWall = 0.0;
    int64_t m_streamScanned = 0;      // v3.3.6：流水行显示的「扫描 N 区块」（v3.3.7：改用引擎真实计数）
    int m_streamTick = 0;             // v3.3.7：流水节拍计数（每 ~5 秒写一次关键信息日志）
    int m_runId = 0;                  // v3.3.7（P0-2）：本次运行编号（丢弃陈旧的结果/进度事件）
    int64_t m_runTotalChunks = 0;     // v3.3.6：本次搜索范围区块总数（流水推算用）
    // v3.3.7.2（任务书 1.2）：界面显示用的总扫描量 —— 与引擎 liveScanned 同源（引擎未公开时退回区域区块数）
    int64_t displayTotalChunks() const;
    bool m_gpuReminderShown = false;  // v3.3.6：启用 GPU 时是否已推送「不一定更快」提醒（自检用）
    bool m_largeRangeWarned = false;  // v3.3.6：大范围阈值分支是否被走到（自检用）
    bool m_settingsDialogOpened = false; // v3.3.6：工具栏 [⚙ 设置] 点击是否进入设置入口（自检用）
    // 更新提醒
    QLabel* m_updateBadge = nullptr;
    QToolBar* m_toolBar = nullptr;
    int m_daysSinceRelease = 0;
    bool m_updateBadgeVisible = false;
    // ---- v3.3.5：程序设置 / 日志开关 / GPU 基准 ----
    AppSettings m_settings;              // 来自 config.json 的程序设置（默认值来源）
    QAction* m_actLogToggle = nullptr;   // 「启用日志…/关闭日志」动态菜单项
    double m_gpuBenchCpuRate = 0.0;      // 实测 CPU 吞吐（区块/秒，当前版本）
    double m_gpuBenchGpuRate = 0.0;      // 实测 GPU 吞吐（区块/秒，含回读）
    QString m_gpuBenchText;              // 实测吞吐结论文本（状态对话框用；v3.3.6 不再给交叉点）
    std::shared_ptr<std::atomic<bool>> m_gpuBenchAbort =
        std::make_shared<std::atomic<bool>>(false); // v3.15.4：取消勾选 GPU 时中止基准的后续 GPU 测量
    bool m_updateBrowserOpened = false;  // v3.3.5 Bug 4：仅当用户点「打开浏览器」时置位

    // 菜单动作（自检断言用）
    QMenu* m_menuFile = nullptr;
    QMenu* m_menuEdit = nullptr;
    QMenu* m_menuView = nullptr;
    QMenu* m_menuTools = nullptr;
    QMenu* m_menuHelp = nullptr;
};

} // namespace slime
