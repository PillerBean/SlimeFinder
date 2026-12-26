#pragma once

// v3.15.0：多人农场（极限模式）核心规划器。
// 输入为 Overworld 搜索参数与两个回调（史莱姆区块判定 + 区块群系权重），
// 输出 K 个 Nether 单方块传送门、对应 Overworld 窗口、加权有效面积和近似最少挂机点。
// 该模块不依赖 Qt/GUI，便于单元测试与后续 GPU 扩展。
//
// v3.15.5（AFK 最小玩家数覆盖）：仅 Java 1.18+（世界最低层 -64）。窗口得分口径不变
// （仍是窗口并集 ∩ 史莱姆区块 ∩ 权重>0 的 2D 加权面积，搜索/同分/剪枝语义不变）；
// 方案后处理改为「平台层 Y0=-63、全部假人固定 Y=-38」的 2D 等半径圆盘最小玩家数覆盖：
// 硬约束 = 全部目标格被覆盖且无 24 禁刷违规，主目标 = 最少假人数，次目标 = 圆盘内非目标
// 格/重叠；统计与完整覆盖标记记录在 MultiFarmPlan::coverage。

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/MultiFarmTools.h"
#include "core/SlimeEngine.h"

namespace slime {

struct MultiFarmPortal {
    int netherX = 0;   // 地狱单方块传送门 X
    int netherZ = 0;   // 地狱单方块传送门 Z
    int overX = 0;     // 映射后的主世界窗口中心 X（=8*netherX）
    int overZ = 0;     // 映射后的主世界窗口中心 Z（=8*netherZ）
};

struct MultiFarmWindow {
    int minX = 0;
    int maxX = 0;      // inclusive
    int minZ = 0;
    int maxZ = 0;      // inclusive
};

struct MultiFarmPlan {
    std::vector<MultiFarmPortal> portals;
    std::vector<MultiFarmWindow> windows;
    std::vector<MultiFarmTool> tools;
    int64_t scoreScaled = 0;   // 1×1 面积 × 权重，权重按 1e9 定点（窗口并集原始口径，未变）
    double score = 0.0;
    int smallMinX = 0;
    int smallMinZ = 0;
    int smallMaxX = 0;
    int smallMaxZ = 0;

    // v3.15.5：假人覆盖后处理结果（Java 1.18+ 锁定几何：平台 Y=-63，假人 Y=-38）。
    // 关键字段：complete（完整覆盖硬约束是否达成）、uncoveredBlocks（未覆盖目标格）、
    // suppressedBlocks（24 禁刷违规，固定几何应为 0）、exact（放置阶段是否近似）、
    // toolY / platformY / diskRadius / toolCount、圆盘面积与重叠等次目标指标。
    MultiFarmToolCoverage coverage;
};

// v3.15.0：多人农场全图耗时估计（不含 GPU 首次初始化）。
struct MultiFarmEstimate {
    bool ok = false;
    int64_t smallSquareCount = 0;
    double seconds = 0.0;
    double lowSeconds = 0.0;
    double highSeconds = 0.0;
};

// v3.15.x：多人农场搜索算法档位。
enum class MultiFarmSearchMode {
    Exhaustive = 0,  // 8 格点阵全量海螺；结果质量最高，大范围无法完成
    FastFullMap = 1, // 粗→细自适应采样；可在超大/全图范围完成，明确不保证全局最优
};

MultiFarmEstimate estimateMultiFarmTime(int searchHalf, int scatterHalf, int portalCount);
// v3.15.x：按算法档位估计（FastFullMap 使用粗采样+细化的样本数模型）。
MultiFarmEstimate estimateMultiFarmTime(int searchHalf, int scatterHalf, int portalCount,
                                        MultiFarmSearchMode mode);

// v3.15.2：GUI 显示用估计：精确档按实际线程数折算并行收益（保守常数模型），
// 快速档按当前小时预算选择工作规划；3/4 参数旧接口保持不变，供回归基线使用。
MultiFarmEstimate estimateMultiFarmTime(int searchHalf, int scatterHalf, int portalCount,
                                        MultiFarmSearchMode mode, int threads,
                                        int64_t timeBudgetMs);

// v3.15.2（sim-upper）：逐「已评估小方形位置最优分」的流式统计（Welford）。
// 只保存 count / mean / M2，不保存无界样本向量，内存 O(1)。
// 分值与 MultiFarmPlan::scoreScaled 同单位（1e9 定点加权面积）。
// 精确档：只统计真正评估成功的位置；被可证明上界剪枝的位置不产生得分，因此不计入
// （剪枝位置必然 < 当时最优分，计入会系统性拉低均值；研究文档已注明该口径）。
// 快速档：每个有效采样结果在进入最优/同分集合判定之前统计（含未被接受的样本）。
struct MultiFarmScoreStats {
    int64_t sampleCount = 0;
    double mean = 0.0;   // 算术均值（定点单位）
    double m2 = 0.0;     // 平方偏差和（sum (x-mean)^2），用于样本方差
    void add(double x);
    double variance() const;  // 样本方差（n>1 时为 m2/(n-1)，否则 0）
    double stddev() const;    // sqrt(variance())
};

struct MultiFarmProgress {
    double fraction = 0.0;
    int64_t bestScore = 0;
    int64_t elapsedMs = 0;
    int64_t sinceBestMs = 0;
    // v3.15.2（sim-upper）：本次搜索已评估位置得分的流式统计（与 bestScore 同单位）。
    // 仅给「模拟上界」研究/展示使用，不参与规划决策。
    int64_t sampleCount = 0;
    double sampleMean = 0.0;
    double sampleStddev = 0.0;
};

struct MultiFarmOptions {
    Version version = Version::Java;
    int64_t seed = 0;
    int centerX = 0;          // Overworld 搜索中心
    int centerZ = 0;
    int searchHalf = 1024;    // 大方形 1/2 边长（block）
    int scatterHalf = 512;    // 小方形 1/2 边长（block），程序自动放置
    int portalCount = 1;      // K
    MultiFarmSearchMode mode = MultiFarmSearchMode::Exhaustive;  // v3.15.x：算法档位
    int threads = 0;          // v3.15.x：位置评估线程数；0=自动（逻辑核心数），1=串行
    int64_t timeBudgetMs = 60000; // 0 = infinite
    // v3.15.5：地图 Java 版本 id（BiomeMap::javaVersionOptions() 的 id）。GUI 必须传入当前
    // 「地图版本」选择；核心再做一次兜底校验：低于 1.18（世界最低层 -64）直接拒绝，不启动
    // 任何工作/不消耗预算。**-1 = 未指定**（旧测试/探针向后兼容，按锁定 1.18+ 几何处理；
    // GUI 入口不会走这个分支）。
    int javaVersionId = -1;
    // v3.19.x（strict-biome）：GPU 群系权重参数，严格模式（gpuRequired）下整网格由
    // GpuScan::chunkWeights 在 GPU 生成，不再调用 chunkWeight 回调。
    //   worldGenType: 0=DefaultOrAmplified, 1=LargeBiomes, 2=SingleBiome
    //   singleBiomeId: 仅 worldGenType==2 使用（与 WorldGenOptions 同义）
    //   weightY: 权重采样方块 Y（multi-farm 锁定 -63）
    int worldGenType = 0;
    int singleBiomeId = 1;
    int weightY = -63;
    const GpuScan* gpu = nullptr;
    // v3.19.0（strict-backend）：GPU 模式下自检已通过；任何 GPU 阶段失败/不可执行都必须
    // 报错终止，不得改走 CPU（历史 gpu 非空但允许回退的测试/探针保持默认 false）。
    // 严格模式语义（planMultiFarm 精确档）：
    //  - 必须提供 opts.gpu 且 available()；否则启动前报错（error 含 "strict GPU mode"）。
    //  - GPU 位图 / GPU 群系权重网格（v3.19.x strict-biome）/ GPU 窗口得分表 / GPU 候选池
    //    top-K / GPU 局域交换（v3.19.y strict-mf-local）五个阶段必须全部成功并覆盖全部位置；
    //    VRAM 不足时由规划器分块（tiling）调用现有 GPU 接口，而非退回 CPU；位置数 / 池条目
    //    数不再设上限（按批调用 multiFarmTopK）；SLIME_MULTI_NO_GPU_TOPK / SLIME_MULTI_PRUNE
    //    等研究开关在严格模式下被忽略；任一阶段失败 → ok=false 且 error 指明 stage/reason。
    //  - 严格模式不构造 CPU frame/RMQ 与 CPU 微格前缀（候选池/局域交换/并集评分全部来自
    //    GPU）；仍留在 CPU 的阶段（尚无 GPU 内核）：fullCoverPrefix 构建与上界剪枝判定、
    //    初始固定解、史莱姆位图展开、最终 buildScoreMap 与挂机点覆盖后处理；这些不是失败
    //    回退，详见 MultiFarmPlanner.cpp 顶部 strict 注释。
    //  - 用户取消 / 时间预算仍按既有语义提前结束：complete=false 的 best-so-far 结果可以
    //    返回（cancelled/timeout 已由字段标明），这不属于 GPU→CPU 回退；完整完成时必有
    //    三个 GPU 阶段全覆盖（见 MultiFarmResult::gpuStrict 注释）。
    bool gpuRequired = false;
    std::function<bool(int chunkX, int chunkZ)> isSlimeChunk;
    std::function<double(int chunkX, int chunkZ)> chunkWeight;
    std::atomic<bool>* cancel = nullptr;
    std::function<void(const MultiFarmProgress&)> progress;
    // 新的全局最优方案（已按同分规则聚合）。GUI 用于实时刷新结果列表。
    std::function<void(const MultiFarmPlan&, int64_t elapsedMs)> onBest;
};

struct MultiFarmResult {
    bool ok = false;
    std::string error;
    std::vector<MultiFarmPlan> best; // 1..20 exact ties
    bool cancelled = false;
    bool complete = false;
    // v3.15.3：GPU 使用诊断 —— GUI 结果文本 / 无界面探针 / 日志据此说明「是否用、为何没用」。
    // 只做展示，不参与规划决策；gpuRequested = 调用方传入了 opts.gpu（GPU 已启用且检测可用）。
    bool gpuRequested = false;
    // v3.19.0（strict-backend）：本次运行是否为严格单后端模式（opts.gpuRequired=true）。
    // 严格模式 ok=true 且 complete=true ⇒ 全部 GPU 阶段成功且无 skip 状态（gpuUsed/gpuScoreUsed/
    // gpuTopKUsed/gpuLocalSearchUsed 均为 true、各 skipReason 为空、gpuTopKPositions ==
    // gpuTopKTotalPositions == gpuLocalSearchPositions）；
    // 失败时 ok=false 且 error 形如 "strict GPU mode: <stage> failed: <reason>"，不会出现部分
    // 回退的 ok 结果（用户取消/时间预算的 best-so-far 为 complete=false 的既有取消语义）。
    bool gpuStrict = false;
    bool gpuUsed = false;        // GPU 位图预取成功（slime words）
    bool gpuScoreUsed = false;   // GPU 窗口加权评分成功
    int64_t gpuBitmapCells = 0;      // 本轮计划预取的区块格数（cw*ch）
    int64_t gpuScoreCandidates = 0;  // 本轮计划计算的窗口得分候选数
    // v3.18.5：精确档 GPU 候选池 top-K 预筛（把逐位置候选扫描从 CPU 移到 GPU）。
    bool gpuTopKUsed = false;
    int64_t gpuTopKPositions = 0;    // 实际由 GPU 产出候选池的位置数
    int64_t gpuTopKTotalPositions = 0; // 本轮精确档的小方形位置总数
    int64_t gpuTopKPoolEntries = 0;  // 位置数 × poolN
    int64_t gpuTopKUs = 0;           // GPU top-K 调用累计墙钟（微秒）
    std::string gpuTopKSkipReason;   // 未走 GPU 候选池的原因（空 = 全部由 GPU 产出）
    // v3.19.y（strict-mf-local）：GPU 局域交换 + 精确并集评分（multi_farm_local_search）。
    // 严格模式下局域交换（初始固定解/候选扫描/并集评分）全部由 GPU 完成：
    // gpuLocalSearchUsed=true 且 gpuLocalSearchPositions == gpuTopKTotalPositions。
    // gpuLocalSearchUs = 调用累计墙钟（GPU 微格前缀构建 + 局域交换 + 回读）。
    bool gpuLocalSearchUsed = false;
    int64_t gpuLocalSearchPositions = 0;
    int64_t gpuLocalSearchUs = 0;
    std::string gpuLocalSearchSkipReason; // 空 = 全部位置由 GPU 完成局域交换
    std::string gpuBitmapSkipReason; // 空 = 已用位图或未请求 GPU；否则为跳过原因（英文，供日志/诊断）
    std::string gpuScoreSkipReason;  // 空 = 已用 GPU 评分或未请求 GPU；否则为跳过原因
    // v3.19.x（strict-biome）：群系权重网格由 GPU 生成；gpuWeightCells = 本次 GPU
    // 生成的权重格数（精确档为整张 chunk 网格，快速档为全局栅格 + 局部瓦片总数）。
    bool gpuWeightUsed = false;
    int64_t gpuWeightCells = 0;
    std::string gpuWeightSkipReason; // 空 = 已用 GPU 权重；非空 = 原因（非严格/失败诊断）
    // v3.19.x（strict-fast-eval）：快速全图档逐位置 GPU 评估（候选池 + 2 轮局域交换 + 并集评分）。
    // 严格快速档（K<=8、poolN<=32）成功时 gpuFastEvalPositions > 0；K>8 等超限位置沿用既有
    // CPU evaluateFastPosition（gpuFastEvalSkipReason 记为超限原因），不是 GPU 阶段回退。
    bool gpuFastEvalUsed = false;
    int64_t gpuFastEvalPositions = 0;  // 由 GPU 评估的位置数
    int64_t gpuFastEvalUs = 0;         // 调用累计墙钟（微秒，含上传/回读）
    std::string gpuFastEvalSkipReason;
    int64_t elapsedMs = 0;
    // v3.15.2（brute）：被可证明上界剪枝的位置数（只做统计/研究，不参与任何判定）。
    int64_t prunedPositions = 0;
    // v3.15.2（sim-upper）：最终逐位置得分统计（与 scoreScaled 同单位），供「模拟上界」模型使用。
    MultiFarmScoreStats scoreStats;
};

MultiFarmResult planMultiFarm(const MultiFarmOptions& opts);

} // namespace slime
