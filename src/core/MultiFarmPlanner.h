#pragma once

// v3.15.0：多人农场（极限模式）核心规划器。
// 输入为 Overworld 搜索参数与两个回调（史莱姆区块判定 + 区块群系权重），
// 输出 K 个 Nether 单方块传送门、对应 Overworld 窗口、加权有效面积和近似最少挂机点。
// 该模块不依赖 Qt/GUI，便于单元测试与后续 GPU 扩展。
//
// v3.15.2：挂机点（工具人）建模迁移到 core/MultiFarmTools：多个挂机点同时存在且不移动，
// 每个挂机点独立的 24 格球形禁刷区全局并集扣除，128 格球形激活范围按玩家独立计算；
// 挂机点 Y 自动取 Java 史莱姆刷怪带内安全高度（默认 39，允许空中平台）。
// MultiFarmPlan::scoreScaled 仍是「窗口并集 ∩ 史莱姆 ∩ 权重>0」的原始口径（便于与旧版本对拍），
// 挂机点后处理后的有效覆盖记录在 effectiveScoreScaled 等新字段。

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
    int64_t scoreScaled = 0;   // 1×1 面积 × 权重，权重按 1e9 定点（窗口并集原始口径）
    double score = 0.0;
    int smallMinX = 0;
    int smallMinZ = 0;
    int smallMaxX = 0;
    int smallMaxZ = 0;

    // v3.15.2：挂机点后处理后的有效覆盖（24 格禁刷球按全局并集扣除）。
    int64_t effectiveScoreScaled = 0;   // 被 ≥1 个挂机点 128 球激活且不在任何 24 球内
    double effectiveScore = 0.0;
    int64_t suppressedScoreScaled = 0;  // 已激活但被 24 球禁刷（真实损失）
    int64_t unactivatedScoreScaled = 0; // 窗口内但没有任何挂机点 128 球激活
    int toolY = 39;                     // 自动/配置的挂机点 Y
    int spawnPlaneY = 39;               // 有效覆盖评估的刷怪平台层 Y
    bool coverageExact = true;          // false = 目标规模过大，挂机点放置为抽样近似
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
    // v3.15.2：挂机点 Y。autoToolY=true（默认）时按 Java 史莱姆刷怪带自动选择安全高度
    // （刷怪带上沿 39，允许空中平台）；false 时使用 toolY（保留手动配置能力）。
    bool autoToolY = true;
    int toolY = 39;
    // v3.15.2：刷怪平台层 Y（有效覆盖评估平面）。默认跟随自动挂机 Y（同层农场）；
    // 分层农场可设置 autoSpawnPlaneY=false 并单独给 spawnPlaneY（按 3D 球体重算）。
    bool autoSpawnPlaneY = true;
    int spawnPlaneY = 39;
    const GpuScan* gpu = nullptr;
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
    bool gpuUsed = false;        // GPU 位图预取成功（slime words）
    bool gpuScoreUsed = false;   // GPU 窗口加权评分成功
    int64_t gpuBitmapCells = 0;      // 本轮计划预取的区块格数（cw*ch）
    int64_t gpuScoreCandidates = 0;  // 本轮计划计算的窗口得分候选数
    std::string gpuBitmapSkipReason; // 空 = 已用位图或未请求 GPU；否则为跳过原因（英文，供日志/诊断）
    std::string gpuScoreSkipReason;  // 空 = 已用 GPU 评分或未请求 GPU；否则为跳过原因
    int64_t elapsedMs = 0;
    // v3.15.2（brute）：被可证明上界剪枝的位置数（只做统计/研究，不参与任何判定）。
    int64_t prunedPositions = 0;
    // v3.15.2（sim-upper）：最终逐位置得分统计（与 scoreScaled 同单位），供「模拟上界」模型使用。
    MultiFarmScoreStats scoreStats;
};

MultiFarmResult planMultiFarm(const MultiFarmOptions& opts);

} // namespace slime
