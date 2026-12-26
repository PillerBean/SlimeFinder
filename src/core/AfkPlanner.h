// v3.5.2（任务 1）：环形覆盖挂机点规划（精度 1 格 = 1/16 区块）
//
// 为什么需要：史莱姆农场要「站对位置」—— 玩家附近 R 格（默认 128）内的史莱姆区块面积越大，
// 可刷怪的格数越多、效率越高。史莱姆区块是 16x16，所以最优站位常常落在**区块角点**上
// （同时覆盖 4 个区块）；只按「区块中心」给建议会漏掉这些更优的点。
//
// 算法（环形 = 以候选点为圆心、半径 R 的圆）：
//   1) 在候选窗口内按 1 格精度铺出史莱姆区块的占用图；
//   2) 做二维前缀和（积分图）；
//   3) 圆内求和：对每一行 dz∈[-R,R]，用圆方程算出该行的半宽 w=floor(√(R²-dz²))，
//      一次 rowSum(x-w .. x+w) 即可 —— 每个候选点 O(R)；
//   4) 先按 4 格步长粗扫，再对前若干名在 ±3 格内按 1 格精修 ⇒ 既保证 1/16 区块精度，又不慢。
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/SlimeEngine.h" // Rect / Version
#include "core/SpawnWeights.h" // Platform（v3.14.1：双平台群系权重）
#include "core/BiomeMap.h"     // WorldGenOptions（Java 世界生成类型）

namespace slime {

// 一个挂机点候选（坐标为方块坐标 = 格）
struct AfkCandidate {
    int x = 0;                    // 挂机点方块坐标 X
    int z = 0;                    // 挂机点方块坐标 Z
    int64_t coveredBlocks = 0;    // 圆内史莱姆区块格数（每区块按 16x16 = 256 格计）
    int coveredChunks = 0;        // 圆内触及的史莱姆区块数
    double coveragePercent = 0.0; // coveredBlocks / (πR²) × 100
    bool onChunkCorner = false;   // 是否正落在区块角点（x、z 都是 16 的倍数）
    int chunkX = 0;               // 所在区块坐标（便于对照地图）
    int chunkZ = 0;
    double coveredWeight = 0.0;   // v3.5.2（任务 3）：加权覆盖（= Σ 每格权重），未启用加权时等于 coveredBlocks
    double avgWeight = 0.0;       // 覆盖格的平均权重（>1 表示沼泽类加成）
    double centroidX = 0.0;       // 覆盖到的史莱姆区块的几何重心（方块坐标，便于地图预览）
    double centroidZ = 0.0;
    double centerDist = 0.0;      // 该点到重心的距离（打平覆盖面积时的取点依据）

    // v3.15.x：高度感知最终评分（基岩底层固定，H=0..24）。
    bool hasHeight = false;
    int bestHeight = 0;
    int heightBandLo = 0;
    int heightBandHi = 0;
    double effectiveArea = 0.0;   // 块级群系加权有效面积
    int64_t heightBlocks = 0;     // 有效方块数
    int afkBaseY = -63;
    // v3.16.x: Bedrock layered farm model (fixed footprint + 26/10 layer average)
    bool bedrockLayered = false;
    int farmCenterX = 0;
    int farmCenterZ = 0;
    int farmLayers = 0;
    int farmValidLayers = 0;
    int farmActiveLayers = 0;
    int farmSulfurLayers = 0;
    double farmAverageEfficiency = 0.0;           // 平台顶面绝对 Y（旧版本为 1）
    // v3.18.2.x: build-accurate usable spawn area (24 attempt-point + 2.08^3
    // collision-free space), measured by exporting the candidate with the
    // candidate architecture. Primary ring result sort / displayed percent.
    bool hasUsableArea = false;
    int64_t usableBlocks = 0;
    double usablePercent = 0.0;
    std::string bestArchitecture; // regular_stacked / cut / checker
};

class CacheManager;

// v3.19.0（strict-backend）：环形/挂机规划“实际发生的 GPU 阶段”观测。
//   只记录真正完成的 GPU 调用（annulusCoverage / sampleRingScores），不是“是否请求过 GPU”。
//   busyDepth > 0 表示此刻 GPUScan 会话正在执行 GPU 内核；GUI 硬件面板据此显示 GPU/CPU 动画，
//   避免旧实现“预筛完成后整个 CPU 后处理期间仍显示 GPU”。
struct AfkGpuActivity {
    std::atomic<int> busyDepth{ 0 };
    std::atomic<bool> prescanUsed{ false };   // 调用方（GUI）GPU prescanSeeds 成功
    std::atomic<bool> coverageUsed{ false };   // annulusCoverage 至少成功一次
    std::atomic<bool> sampleUsed{ false };     // sampleRingScores 至少成功一次
    std::atomic<int> coverageCalls{ 0 };       // 成功的 annulusCoverage 调用次数
    std::atomic<int> sampleCalls{ 0 };         // 成功的 sampleRingScores 调用次数
    // v3.19.x（strict-ring-gpu）：严格阶段 GPU 实际调用计数（非请求标记）。
    std::atomic<int> statsCalls{ 0 };          // 成功的 ring_strict_stats 调用次数
    std::atomic<int> heightCalls{ 0 };         // 成功的 ring_height_* 高度精修调用次数
    std::atomic<int> weightGridCalls{ 0 };     // 成功的环形粗粒度权重网格 chunkWeights 调用次数
    std::atomic<int> failures{ 0 };            // GPU 调用失败次数（严格模式下即中止原因）

    void enterBusy() noexcept
    {
        if (busyDepth.fetch_add(1, std::memory_order_acq_rel) == 0) {
            // 读者只需看到 busyDepth > 0；无需额外标志。
        }
    }
    void leaveBusy() noexcept { busyDepth.fetch_sub(1, std::memory_order_acq_rel); }
    bool busy() const noexcept { return busyDepth.load(std::memory_order_acquire) > 0; }
    void recordCoverageOk() noexcept
    {
        coverageUsed.store(true, std::memory_order_relaxed);
        coverageCalls.fetch_add(1, std::memory_order_relaxed);
    }
    void recordPrescanOk() noexcept { prescanUsed.store(true, std::memory_order_relaxed); }
    void recordSampleOk() noexcept
    {
        sampleUsed.store(true, std::memory_order_relaxed);
        sampleCalls.fetch_add(1, std::memory_order_relaxed);
    }
    void recordStatsOk() noexcept { statsCalls.fetch_add(1, std::memory_order_relaxed); }
    void recordHeightOk() noexcept { heightCalls.fetch_add(1, std::memory_order_relaxed); }
    void recordWeightGridOk() noexcept { weightGridCalls.fetch_add(1, std::memory_order_relaxed); }
};

// v3.19.0（strict-ring-weighted）：可选的结构化群系权重网格（GUI 的 rankingGridScale 网格）。
//   weightAt 的等价映射：grid[floorDiv(bx, stepBlocks)-x0][floorDiv(bz, stepBlocks)-z0]，
//   越界 1.0。提供后 GPU 加权采样直接携带该（很小、与范围无关的）网格，不必为全图铺逐区块表。
struct AfkWeightGrid {
    int stepBlocks = 0;   // 方块步长（GUI gs: 64/128/256/...）
    int x0 = 0, z0 = 0;   // 网格原点（网格坐标）
    int w = 0, h = 0;
    const float* values = nullptr;   // row-major [h][w]；生命周期由调用方（weightAt 闭包）保证
    bool valid() const noexcept { return stepBlocks > 0 && w > 0 && h > 0 && values != nullptr; }
};

struct AfkPlanOptions {
    Rect area;                  // 候选挂机点范围（区块坐标，含边界）
    int radius = 128;           // 外半径（方块）：生物刷新的最大距离（默认 128）
    int innerRadius = 0;        // v3.5.8 内半径：过近不刷（环形模式由 UI 传 24；0 = 整圆）
    Platform platform = Platform::Java; // v3.14.1：群系权重表平台（Java/Bedrock 差异）
    Version version = Version::Java;  // v3.16.x: predicate platform for direct GPU sampling
    int64_t worldSeed = 0;            // v3.16.x: Java seed for direct GPU sampling; Bedrock ignored
    int biomeSampleY = 39;      // v3.16.x: fixed farm-layer Y for 3D biome weighting
    WorldGenOptions worldGen;   // Java world type (default/large/single-biome)
    double minCoverage = 0.0;    // v3.5.8 最小覆盖率（环带内覆盖率 0~1），低于此值的候选被过滤
    int topN = 5;               // 返回前 N 个
    int minSeparation = 24;     // 候选点之间的最小间距（方块），避免给出几乎重合的点
    int coarseStep = 4;         // 粗扫步长（方块）；最终结果仍是 1 格精度
    int maxWindowBlocks = 2048; // 计算窗口上限（防止超大范围爆内存）
    // v3.5.13：强制走「区块级粗扫」路径（单元测试用来对照精确路径的质量；默认 false）
    bool forceCoarse = false;
    // v3.5.17：环形扫描模式 —— 0 = 自动（大范围按需放大粗扫步长，快速）；
    //   1 = 强制逐区块（精确，超大范围会很慢）；>1 = 显式指定粗扫步长（诊断用）
    int scanStride = 0;
    // v3.15.x（UX：撒点抽取随机化）：>0 时启用「随机撒点」——在范围内随机撒
    //   scatterSamples 个区块中心参与粗评（每次可用不同 scatterSeed），替代等距网格粗扫。
    //   仅环形「撒点抽取」档使用；其它档位保持确定性，scatterSeed 仅用于复现/日志。
    int scatterSamples = 0;
    uint64_t scatterSeed = 0;
    // v3.5.18：严格统计的行带数（并行度/开销权衡；高级调试参数）
    int statBands = 4;
    // v3.15.x：可选缓存句柄；仅当调用方确认覆盖时由 predicate 使用。
    const CacheManager* cache = nullptr;
    // v3.16.x：可选 GPU 覆盖计算（为空 / 不可用 / 失败 ⇒ 走 CPU；不再因区域小自动跳过）
    // v3.19.0：非加权与加权粗扫/精修均可走 GPU annulusCoverage（加权用千分比前缀和），
    //   采样/撒点走 GPU sampleRingScores；gpuRequired=true 时失败不再回退 CPU。
    const class GpuScan* gpuScan = nullptr;
    // v3.19.0（strict-backend）：GPU 模式下自检已通过；任何 GPU 路径失败必须报错，不得回退 CPU。
    // 旧测试/探针不设置时保持 false（历史行为）。
    bool gpuRequired = false;
    // v3.19.0（strict-backend）：严格 GPU 失败时写入明确原因（调用方据此报错/中止，绝不回退 CPU）。
    // 非严格模式继续写 stderr 并走 old CPU 回退（gpuError 不写，避免调用方误判失败）。
    std::string* gpuError = nullptr;
    // v3.19.0：可选的 GPU 阶段观测/忙标志（GUI 用；调用方保证生命周期覆盖整个 plan 调用）。
    AfkGpuActivity* gpuActivity = nullptr;
    // v3.10.12.11：正方形窗口预筛得到的种子（区块坐标）。非空时跳过粗扫/抽样，直接精修这些种子。
    std::vector<std::pair<int, int>> seedCandidates;
    // H2 research: when true, do not cap seed candidates at 4000; refine every entry
    // (the H2 β_max certificate requires evaluating all candidates that can beat C_best).
    bool refineAllSeedCandidates = false;

    // v3.5.2（任务 3）：群系权重回调（方块坐标 → 权重，0 = 该群系不刷史莱姆）。
    // 为空 = 纯面积模式；非空 = 按加权覆盖排序，且计算窗口收窄到 1024 方块。
    std::function<double(int blockX, int blockZ)> weightAt;
    // v3.19.0：与 weightAt 等价的粗网格（若提供，GPU 加权采样直接使用；不提供则按 weightAt 铺
    //   逐区块权重表，受限于范围大小）。
    AfkWeightGrid weightGrid;
    // v3.5.15：可选的「整行批量判定」回调（cz, cx0, n, out）—— 提供时占用图按行走它，
    //   比逐点 isSlime 快数倍（Java 版直接用 SlimeEngine::fillSlimeRowJava）。须线程安全。
    std::function<void(int cz, int cx0, int n, uint8_t* out)> rowSlime;
    // v3.15.5（单人农场 CPU 精确性能研究）：整行 64 位打包判定的可选回调
    //   （cz, cx0, n, outWords；outWords[ceil(n/64)]，bit i = (cx0+i, cz) 是史莱姆区块）。
    //   提供时占用图/精修窗口按字遍历（只访问命中位），省去逐格字节扫描与展开。
    //   与 rowSlime 同时提供时优先用本回调；须线程安全。
    std::function<void(int cz, int cx0, int n, uint64_t* outWords)> rowSlimeWords;
};

// 判定函数：该区块是否史莱姆区块（可来自引擎，也可来自缓存）
using SlimeChunkPredicate = std::function<bool(int chunkX, int chunkZ)>;

class AfkPlanner {
public:
    // 规划挂机点（按覆盖面积降序，最多 topN 个；area 非法/超出窗口上限时返回空）
    // v3.15.x（flow-ring-cancel2）：cancel 非空时所有长循环都会周期性检查；一旦取消，
    //   返回空结果（绝不返回半截候选表）。
    static std::vector<AfkCandidate> plan(const AfkPlanOptions& opt, const SlimeChunkPredicate& isSlime,
                                         const std::atomic<bool>* cancel = nullptr);

    // 便捷入口：按游戏版本 + 世界种子判定
    static std::vector<AfkCandidate> planForSeed(const AfkPlanOptions& opt, Version version, int64_t worldSeed);

    // 统计区块矩形内史莱姆区块的格数（1 格精度，供 UI/测试展示）
    static int64_t slimeBlocksInArea(const Rect& chunkArea, const SlimeChunkPredicate& isSlime);

    // v3.5.9：严格 1 格统计 —— 逐格遍历环带 [inner, outer]，面积与总权重都是精确值
    //   weightAt 为空时按 1.0 计（总权重 = 有效格数）
    struct ExactMetrics {
        int64_t coveredBlocks = 0;   // 环带内史莱姆格数
        double coveredWeight = 0.0;  // 这些格的权重之和（0 权重群系不计入）
        int coveredChunks = 0;       // 环带触及的史莱姆区块数
        double coveragePercent = 0.0; // coveredBlocks / 环带面积 × 100
    };
    static ExactMetrics measureExact(int blockX, int blockZ, const AfkPlanOptions& opt,
                                     const SlimeChunkPredicate& isSlime);

    // v3.5.14：只统计 dz ∈ [dzFrom, dzTo] 的行带（多线程分行带并行累加；各带相加 == 整体结果）。
    //   countChunks 只有一带设为 true（区块计数与行带无关，重复算会多计）。
    //   cancel 非空时取消会立即逐行退出；取消后返回全 0 指标（不返回半截行带）。
    static ExactMetrics measureExactRows(int blockX, int blockZ, const AfkPlanOptions& opt,
                                         const SlimeChunkPredicate& isSlime, int dzFrom, int dzTo,
                                         bool countChunks, const std::atomic<bool>* cancel = nullptr);

    // v3.5.14：对候选列表做「严格 1 格」重算（候选 × 行带 摊成任务并行走；每线程自带一个 BiomeMap）。
    //   useBiome = false（基岩版/无群系）时按 1.0 权重统计。结果写回 cands 的统计字段。
    //   cancel 非空时：取消路径**不写回** cands（避免半截统计覆盖原值）。
    struct StrictStatsInfo {
        size_t samples = 0;   // 实际采样的 1:4 格子数
        size_t cells = 0;     // 窗口总格子数
        bool gpuUsed = false; // v3.19.x：本次严格统计由 GPU ring_strict_stats 完成（无 CPU 回退）
    };
    static StrictStatsInfo measureStrictForCandidates(std::vector<AfkCandidate>& cands, const AfkPlanOptions& opt,
                                                      const SlimeChunkPredicate& isSlime, int javaVersionId,
                                                      int64_t seed, bool useBiome,
                                                      const std::atomic<bool>* cancel = nullptr);

    // v3.15.x（k=3 环带上界）：对种子做 36 个 offset 的环带覆盖上界筛选。
    //   U(v)=max_{o∈{0,3,6,9,12,15}²} C(v,o)+err；
    //   返回 U(v)≥lowerBound 的种子。err 由环带几何的 Lipschitz 界给出，
    //   默认调用按 opt.radius/innerRadius 计算。
    static std::vector<std::pair<int, int>> k3UpperBoundSeeds(
        const AfkPlanOptions& opt, const std::vector<std::pair<int, int>>& seeds,
        const SlimeChunkPredicate& isSlime, int lowerBound, int errOverride = -1);

    // 某点的圆内覆盖（格 / 区块数），供地图预览与自检复用
    static AfkCandidate evaluate(int blockX, int blockZ, int radius, const SlimeChunkPredicate& isSlime);

    // v3.15.x（社区口径 Q2）：chunk 级固定高度 2D 环带加权近似面积 —— 每个史莱姆区块按 256 格、
    //   区块中心落在 [inner, outer] 环内时计入，权重取区块中心群系权重。
    //   用于大规模预筛种子的快速排序（误差 ~1%，社区对比口径为固定高度 2D 加权）。
    static double approximateAnnulusWeight(int chunkX, int chunkZ, int innerRadius, int outerRadius,
                                           const SlimeChunkPredicate& isSlime,
                                           const std::function<double(int, int)>& weightAt);

    // v3.15.x（质量优化）：固定高度 2D 逐方块加权覆盖的 ±searchRadius 邻域最优中心。
    //   全图预筛找到区块后，在 chunk 内做 16x16 偏移精修，让最终候选落在社区级最优中心。
    struct FixedHeightBest {
        double area = 0.0;
        int x = 0;
        int z = 0;
        bool valid = false;
    };
    static FixedHeightBest refineFixedHeightWeighted(int blockX, int blockZ, int searchRadius,
                                                     int innerRadius, int outerRadius,
                                                     const SlimeChunkPredicate& isSlime,
                                                     const std::function<double(int, int)>& weightAt,
                                                     int fixedHeight = 0);

    // 暴力参考实现：逐候选点、逐格求和（仅用于单元测试对照，慢）
    static std::vector<AfkCandidate> planBruteForce(const AfkPlanOptions& opt, const SlimeChunkPredicate& isSlime);

    // v3.5.6：大范围（远距离找点）专用 —— 区块级粗扫 + 局部 1 格精修。
    // 半径 R 始终是「生物刷新半径」（固定），area 只是允许放置挂机点的搜索范围。
    // cancel 非空时粗扫/散射/精修/抛光都会检查取消；取消后返回空结果。
    static std::vector<AfkCandidate> planChunkCoarse(const AfkPlanOptions& opt, const SlimeChunkPredicate& isSlime,
                                                      const std::atomic<bool>* cancel = nullptr);

    // 粗扫阶段建议的步长（区块）：超大范围时自动 >1，最终点仍是 1 格精度
    static int coarseChunkStride(int spanChunks);

    // v3.5.14：规划器使用的线程池大小（= 逻辑核心数，与 OpenMP 的 ICV 无关）
    static int threadPoolSize() noexcept;

    // v3.5.14：排序用权重网格的取样比例（1:64 / 1:128 / 1:256）。
    //   只影响「候选排序」的粗糙度（最终统计仍是 1:4 逐格精确），大范围时自动放宽以控住采样量。
    static int rankingGridScale(int spanChunks) noexcept;

private:
    // v3.5.13：块级精确路径（方块分辨率前缀和 + 粗扫 + ±step 精修）。
    // 由 plan() 在「无加权的小范围」时调用；planChunkCoarse 的抛光步骤也直接调它（不再经过路由，
    // 因此不会出现 plan ⇄ planChunkCoarse 的相互递归）。
    static std::vector<AfkCandidate> planExactBlockLevel(const AfkPlanOptions& opt,
                                                         const SlimeChunkPredicate& isSlime,
                                                         const std::atomic<bool>* cancel = nullptr);
};

} // namespace slime
