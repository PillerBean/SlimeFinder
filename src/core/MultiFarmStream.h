#pragma once

// v3.15.2（brute-stream 研究原型）：多人农场精确档「全图流式」搜索架构。
//
// 目标：保留 Exhaustive 档的穷举语义与最优性（不换比较器、不抽样、不做启发式丢弃），
// 只把「全图一次性物化」换成「二维位置瓦片 + 有界内存流式」，并把每位置的候选全枚举
// 换成「瓦片局部全局排名扫描 + 范围过滤」（比较器与位置无关 ⇒ 结果集合逐位相同）。
//
// 本文件是**研究原型**：默认不接入 GUI/生产路径，仅：
//   - src/core/MultiFarmStream.cpp 实现；
//   - tests/integration/multi_farm_stream_test.cpp 与生产 Exhaustive 档做最优分/同分方案对拍；
//   - tools/bench/multi_farm_stream_bench.cpp 真实数据计时与全图投影。
//
// 架构（数学与证明见 docs/research/3.15.2/brute_streaming.md）：
//  1) 位置空间按 8 格点阵切 2D 瓦片（tileLattice² 个位置）；每个瓦片只物化
//     「小方形 ±128」覆盖的 chunk 数据、窗口得分表、全局排名、微格前缀、chunk 权重前缀；
//     内存 = O((8·T+1280)² chunks + (T+129)² 窗口) ⇒ 有界、与全图大小无关。
//  2) 候选保留：对位置 p，其候选窗口中心集合 = 瓦片窗口点阵上的矩形（大小与位置无关）。
//     planner 的 betterSingle 是「与位置无关的全序」⇒ 小方形内前 poolN 个 = 沿瓦片全序
//     扫描 + 范围过滤（collectTopWindows），集合与顺序与逐点枚举完全相同。
//  3) 局部交换：与生产路径同一算法/同一顺序；K≤8 时用瓦片微格前缀 + 容斥精确求并集得分
//     （与掩码 OR 逐位同值）。候选池、选择顺序、试换顺序全部保持。
//  4) 剪枝：满覆盖上界 U2（O(1) chunk 前缀查询）+ top-pick 单窗口和上界 U1，取 min；
//     仅当 U < 当前已接受最优分（严格）时跳过。证明同 brute_pruning.md §5.2：
//     同分方案不可能被丢，最优分不变。
//  5) 归并：瓦片内按固定位置序保留 local best + 同分 picks（≤20），瓦片行带（band）并行
//     计算后按固定瓦片序归并 ⇒ 与线程调度无关的确定性结果（同分方案集合确定；顺序与
//     生产海螺序不同，全图无历史基准，文档中明确此差异）。
//
// 与生产路径的差异（全部只在原型侧，生产路径零改动）：
//   - 归并顺序：流式按瓦片/行主序，生产按方形海螺序；对「同分方案集合」在 ≤20 时一致，
//     超过 20 个同分方案时保留的前 20 个可能不同（两者都是合法的确定性截断）。
//   - 初始解 / 挂机点后处理 / GUI 回调不在原型范围内（bench 只比较窗口并集原始得分）。
//   - scatterHalf 需满足候选数 ≤ 20000（全图目标 scatterHalf=512 满足：129²=16641）；
//     更大 scatterHalf 走生产路径的「按距离预筛」分支，原型不模拟（返回错误）。

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace slime {
namespace multifarm {

// 只读 chunk 数据源（与 MultiFarmOptions 的两个回调同义；原型不依赖 planner 类型）。
struct StreamChunkSource {
    std::function<bool(int chunkX, int chunkZ)> isSlime;
    std::function<double(int chunkX, int chunkZ)> chunkWeight;
    // v3.15.2（brute-stream）：可选「瓦片批量权重回填」。若设置，materialize 阶段优先调用它
    // 一次取回 w×h 个 chunk 权重（double，与逐点 chunkWeight 逐格等价），避免逐 chunk 回调的
    // 固定开销（真实 BiomeMap::biomeAtY 每 chunk 一次 allocCache/genBiomes ≈ 3–4 µs）。
    // 实现方必须保证 out[(z-minCZ)*w + (x-minCX)] == chunkWeight(x,z) 逐格相等。
    std::function<bool(int minCX, int minCZ, int w, int h, std::vector<double>& out)> weightGrid;
};

struct StreamOptions {
    int centerX = 0;
    int centerZ = 0;
    int searchHalf = 512;   // 大方形 1/2 边长（block）
    int scatterHalf = 128;  // 小方形 1/2 边长（block）
    int portalCount = 4;    // K（原型支持 1..8：局部交换走容斥路径）
    int tileLattice = 256;  // 每个瓦片边的位置数（8 block 点阵单位）
    int threads = 1;        // 工作线程数（1 = 串行，确定性亦成立）
    bool prune = true;      // 可证明满覆盖上界剪枝（证明保最优性）
    int64_t memoryBudgetBytes = 512LL * 1024 * 1024; // 每线程瓦片缓冲硬上限
};

struct StreamPortal {
    int netherX = 0;
    int netherZ = 0;
    int overX = 0;  // = 8*netherX
    int overZ = 0;
};

// 与 MultiFarmPlan 的窗口并集口径对应（不含挂机点后处理）。
struct StreamPlan {
    int64_t scoreScaled = 0;
    int smallMinX = 0;
    int smallMinZ = 0;
    int smallMaxX = 0;
    int smallMaxZ = 0;
    std::vector<StreamPortal> portals;
};

// 研究用统计（不影响结果）。CPU 时间按各阶段累计（多线程求和）。
struct StreamStats {
    int64_t positions = 0;      // 位置总数（大方形内 8 格点阵）
    int64_t evaluated = 0;      // 实际评估的位置数
    int64_t pruned = 0;         // 被可证明上界剪枝的位置数
    int64_t invalid = 0;        // 候选数不足 K 而被旧路径同样跳过的位置数
    int64_t prunedAfterCandidates = 0; // 候选池建好后被 U1/U2 剪掉的位置数（研究统计）
    int64_t scanned = 0;        // 候选保留阶段扫描的排名条目总数（研究统计）
    int64_t maxScanned = 0;     // 单位置候选扫描最大条目数（研究统计）
    int64_t tiles = 0;
    int64_t bands = 0;
    int64_t threads = 1;
    int64_t tileBytes = 0;      // 单线程瓦片缓冲峰值（估算）
    int64_t totalTileBytes = 0; // 所有线程瓦片缓冲峰值（估算）
    // CPU 微秒（全部线程求和；per-position 用 /positions）
    int64_t materializeUs = 0; // chunk 数据回调物化
    int64_t frameUs = 0;       // 窗口得分表
    int64_t rankUs = 0;        // 全局排名 + 静态前缀
    int64_t microUs = 0;       // 微格前缀
    int64_t candidateUs = 0;   // 排名扫描候选保留
    int64_t exchangeUs = 0;    // 局部交换（容斥评分）
    int64_t mergeUs = 0;       // 同分方案构造/归并（主线程）
};

struct StreamResult {
    bool ok = false;
    std::string error;
    std::vector<StreamPlan> best; // [0] = 最优分；其余为同分方案（≤20，确定性顺序）
    bool complete = false;
    int64_t elapsedMs = 0;
    StreamStats stats;
};

// 流式精确档原型。失败时返回 ok=false + error（不会抛异常给调用方）。
StreamResult planMultiFarmStream(const StreamOptions& opts, const StreamChunkSource& source);

} // namespace multifarm
} // namespace slime
