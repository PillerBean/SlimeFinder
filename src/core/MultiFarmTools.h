#pragma once

// v3.15.5：多人农场挂机点（工具人/假人）最小玩家数覆盖优化器 —— Java 1.18+ 锁定几何。
//
// 锁定规格（用户已确认）：
// - 仅 Java 1.18+：世界最低层 Y=-64，农场平台 = 最低层+1 → Y0=-63；更低 Java 版本在搜索入口
//   直接拒绝（不启动后台线程、不消耗时间预算）；基岩版仍不支持。
// - 假人只放在平台上方，全部同一固定高度：Y = Y0 + 25 = -38（平台上方 25 格）。
//   不做逐假人任意 Y 搜索、不使用地形高度。
//   Δ = 25 > 24 ⇒ 24 格禁刷球够不到平台层（平台层没有禁刷区/内孔）；
//   128 格球与平台层（2D）的交是半径 R = sqrt(128²-25²) ≈ 125.536 的实心圆盘。
// - 每名玩家在平台层的可刷怪区域 = 激活圆盘 ∖ 禁刷圆盘；目标格必须同时：
//     (a) 被至少一个激活圆盘覆盖；(b) 不在任何玩家 24 格禁刷球与平台层的交内。
//   Δ<24 时禁刷圆盘半径 r_in = sqrt(24²-Δ²) > 0，激活区域退化为内半径 r_in 的圆环；
//   环内目标格永久不可刷（评估函数会如实计入 suppressedBlocks；本优化器按规格固定 Δ=25）。
// - 目标集合 = K 个窗口并集内全部有效史莱姆 1×1 格（窗口并集 ∩ 史莱姆区块 ∩ 权重>0），
//   不是窗口面积本身；硬约束 = 完整覆盖（未覆盖目标格 = 0 且禁刷违规 = 0）；
//   主目标 = 最少玩家数；次目标 = 减少圆盘内非目标格/圆盘重叠（局部改进，非全局最优）。
// - 窗口得分 scoreScaled 仍是旧口径（搜索/同分/剪枝语义不变），本模块只做后处理。
//
// 算法（2D 等半径圆盘集合覆盖）：
//   * 目标按 16×16 区块位掩码存储；候选圆盘中心 = 目标区块附近 16 格网格 + 区块中心，
//     规模超限时自适应加粗（候选数/条目数有界，略超软上限时保留全部）；
//   * 多策略确定性贪心（整块优先 / 最左未覆盖优先 / 离质心最远未覆盖优先）→ 未覆盖修复
//     → 冗余删除 → 2→1 合并（候选池优先，最小包围圆兜底）→ 策略间取玩家数最少者
//     → 次目标微调；平局保留整块优先策略 ⇒ 与旧实现同解时输出不变；
//   * 全程可取消、规模有界、同输入同输出；coverage.exact=false 标记目标规模超限时的近似；
//   * multiFarmToolPlayerCountLowerBound 给出独立集下界（研究/测试报告最优性差距用）。
//
// 本模块 Qt 无关：精确档、快速全图档、单元测试与独立审计共用。

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace slime {

// ---- Java 1.18+ 多人农场固定几何常量（锁定规格） ----
inline constexpr int kMultiFarmJava118WorldBottom = -64;
inline constexpr int kMultiFarmJava118PlatformY = kMultiFarmJava118WorldBottom + 1; // -63
inline constexpr int kMultiFarmToolAbovePlatform = 25; // Δ=25：>24 消除禁刷内孔，留 1 格边界裕量
inline constexpr int kMultiFarmActivationRadius = 128; // 玩家加载/刷怪球半径
inline constexpr int kMultiFarmSuppressionRadius = 24; // 玩家 24 格禁刷球半径
inline constexpr int kMultiFarmFixedToolY =
    kMultiFarmJava118PlatformY + kMultiFarmToolAbovePlatform; // -38

// 平台层上激活圆盘半径平方：Δ = spawnPlaneY - toolY；|Δ| > 激活球半径时返回 -1（够不到平台层）。
int64_t multiFarmActivationRadiusSquared(int deltaY);
// 平台层上禁刷圆盘半径平方：|Δ| > 24 时返回 -1（禁刷球够不到平台层，平台层无禁刷区）。
int64_t multiFarmSuppressionRadiusSquared(int deltaY);
// 激活圆盘半径 = sqrt(激活半径平方)；够不到平台层时返回 0。
double multiFarmDiskRadius(int deltaY);

struct MultiFarmToolGeometry {
    int platformY = kMultiFarmJava118PlatformY; // 目标格 / 农场平台层 Y
    int toolY = kMultiFarmFixedToolY;           // 全部假人固定 Y
    int64_t activationRadiusSquared() const
    {
        return multiFarmActivationRadiusSquared(platformY - toolY);
    }
    int64_t suppressionRadiusSquared() const
    {
        return multiFarmSuppressionRadiusSquared(platformY - toolY);
    }
    double diskRadius() const { return multiFarmDiskRadius(platformY - toolY); }
    bool suppressionOnPlatform() const { return suppressionRadiusSquared() >= 0; }
};

// 默认（锁定规格）几何：平台 Y=-63，全部假人 Y=-38，圆盘半径 ≈125.536。
MultiFarmToolGeometry multiFarmDefaultToolGeometry() noexcept;

struct MultiFarmTool {
    int x = 0;
    int y = 0;
    int z = 0;
};

// 单个 16×16 区块内的目标区域：窗口并集 ∩ 史莱姆区块 ∩ 权重>0 的 1×1 格。
// blocks 为位掩码：bit(lz*16+lx) 表示区块内 (lx, lz) 格是目标格；word 下标 lz>>2。
struct MultiFarmToolChunk {
    int cx = 0;
    int cz = 0;
    int64_t weightScaled = 0; // 每 1×1 目标格权重（权重 ×1e9 定点）
    std::array<uint64_t, 4> blocks{ 0, 0, 0, 0 };
};

struct MultiFarmToolOptions {
    MultiFarmToolGeometry geometry{};
    // 规模保护（超出后输出近似结果并置 coverage.exact=false / 明确报告未完整覆盖）。
    int maxTools = 4096;
    size_t maxCandidates = 3000;
    size_t maxEntries = 400000;
    size_t maxTargetChunks = 20000;
    std::atomic<bool>* cancel = nullptr;
};

struct MultiFarmToolCoverage {
    bool exact = true;    // false = 目标规模超限（抽样放置/统计近似），见 exact 说明
    bool complete = false; // 硬约束：uncoveredBlocks == 0（等价于完整覆盖，且无禁刷违规）
    int platformY = kMultiFarmJava118PlatformY;
    int toolY = kMultiFarmFixedToolY;
    double diskRadius = 0.0;
    int toolCount = 0;

    // 目标格（1×1）计数：
    int64_t rawBlocks = 0;        // 全部目标格
    int64_t coveredBlocks = 0;    // 被 ≥1 个激活圆盘覆盖
    int64_t effectiveBlocks = 0;  // covered ∧ ¬suppressed（可刷怪目标格）
    int64_t suppressedBlocks = 0; // 落在任一玩家 24 禁刷圆盘内（禁刷违规，固定几何应为 0）
    int64_t uncoveredBlocks = 0;  // 未有效覆盖 = raw - effective（未覆盖目标格，规格输出字段）

    // 与 blocks 同口径的加权得分（1e9 定点）：
    int64_t rawScoreScaled = 0;
    int64_t coveredScoreScaled = 0;
    int64_t effectiveScoreScaled = 0;
    int64_t suppressedScoreScaled = 0;
    int64_t uncoveredScoreScaled = 0;

    // 次目标参考指标（加载面积按圆盘格数计，不是原版区块加载半径）：
    int64_t diskAreaBlocks = 0;      // 全部玩家激活圆盘总面积（含重叠、含非目标格）
    int64_t nonTargetDiskBlocks = 0; // 圆盘内的非目标格（总面积 - 逐盘目标覆盖计数，含重叠）
    int64_t overlapBlocks = 0;       // 目标格被 >1 个圆盘覆盖的重复计数

    // 恒等式：effective + uncovered == raw；covered = effective + (covered ∧ suppressed)。
    bool consistent() const;
    double coverageFraction() const;
};

struct MultiFarmToolBuildResult {
    std::vector<MultiFarmTool> tools;
    MultiFarmToolCoverage coverage;
    // 完整覆盖是否被证明可达/已达成：false = 当前规模/几何/上限下已明确无法完整覆盖
    // （例如激活球够不到平台层、或禁刷几何导致未覆盖格无法在不违规的前提下覆盖）。
    bool feasible = false;
    bool cancelled = false;
};

// 评估给定假人集合的有效覆盖：块级精确（含 3D 球体在平台层的圆盘几何），确定性。
// 注意：本模型按锁定规格只用「3D 球 ∩ 平台平面」的 2D 圆盘；原版「目标区块中心水平
// ≤128」规则不在此重复建模（见 research 文档局限说明）。
MultiFarmToolCoverage evaluateMultiFarmToolCoverage(const std::vector<MultiFarmToolChunk>& chunks,
                                                    const std::vector<MultiFarmTool>& tools,
                                                    const MultiFarmToolOptions& opts);

// 独立覆盖审计：逐 1×1 格直接按几何公式重算（不复用评估/优化器的区块掩码路径）。
// 用于测试/小规模验证评估器与优化器输出是否一致；复杂度 O(目标格数 × 假人数)。
MultiFarmToolCoverage auditMultiFarmToolCoverage(const std::vector<MultiFarmToolChunk>& chunks,
                                                 const std::vector<MultiFarmTool>& tools,
                                                 const MultiFarmToolGeometry& geometry);

// 最少玩家数下界（独立集论证）：若目标格集合中存在两两水平距离 > 2R 的子集 W，则任一激活圆盘
// 至多覆盖 W 中的一个格 ⇒ 至少需要 |W| 个假人。实现取多种确定性顺序的贪心独立集 + 最近点
// 最远采样，返回找到的最大 |W|。用途：研究/测试里报告启发式解与最优值的差距（当
// lowerBound == 实际玩家数时即证明该解最优）；确定性、规模有界（超限按固定步长抽样，子集的
// 独立集仍是全集的合法下界），不参与生产放置。
int multiFarmToolPlayerCountLowerBound(const std::vector<MultiFarmToolChunk>& chunks,
                                       const MultiFarmToolGeometry& geometry);

// 最小玩家数后处理优化器：为窗口并集目标放置（近似最少）的假人，硬约束 = 完整覆盖。
// - 全部假人 Y = geometry.toolY（锁定几何下 = -38），同一固定高度；
// - 候选/贪心/修复/删除/交换/微调顺序全部固定 ⇒ 同输入同输出；
// - 规模有界（maxTools/maxCandidates/maxEntries/maxTargetChunks）且可取消；
// - coverage.complete 为 true 才表示达到硬约束；无法完整覆盖时 feasible=false 并如实
//   返回未覆盖目标格/禁刷违规，不静默降级。
MultiFarmToolBuildResult buildMultiFarmTools(const std::vector<MultiFarmToolChunk>& chunks,
                                             const MultiFarmToolOptions& opts);

} // namespace slime
