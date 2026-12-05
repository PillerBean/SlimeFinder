#pragma once

// v3.15.0：多人农场（极限模式）核心规划器。
// 输入为 Overworld 搜索参数与两个回调（史莱姆区块判定 + 区块群系权重），
// 输出 K 个 Nether 单方块传送门、对应 Overworld 窗口、加权有效面积和近似最少挂机点。
// 该模块不依赖 Qt/GUI，便于单元测试与后续 GPU 扩展。

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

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

struct MultiFarmTool {
    int x = 0;
    int y = 0;
    int z = 0;
};

struct MultiFarmPlan {
    std::vector<MultiFarmPortal> portals;
    std::vector<MultiFarmWindow> windows;
    std::vector<MultiFarmTool> tools;
    int64_t scoreScaled = 0;   // 1×1 面积 × 权重，权重按 1e9 定点
    double score = 0.0;
    int smallMinX = 0;
    int smallMinZ = 0;
    int smallMaxX = 0;
    int smallMaxZ = 0;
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

struct MultiFarmProgress {
    double fraction = 0.0;
    int64_t bestScore = 0;
    int64_t elapsedMs = 0;
    int64_t sinceBestMs = 0;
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
    int toolY = 64;           // 挂机点输出 Y（无硬限制；由调用方决定）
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
    bool gpuUsed = false;
    bool gpuScoreUsed = false;
    int64_t elapsedMs = 0;
    // v3.15.2（brute）：被可证明上界剪枝的位置数（只做统计/研究，不参与任何判定）。
    int64_t prunedPositions = 0;
};

MultiFarmResult planMultiFarm(const MultiFarmOptions& opts);

} // namespace slime
