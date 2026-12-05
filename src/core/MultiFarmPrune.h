#pragma once

// v3.15.2（brute 研究）：多人农场精确档的「保最优性」加速 + 可证明上界剪枝基础件。
//
// 本模块只做纯计算，不依赖 MultiFarmPlanner 的内部类型，便于独立单元测试：
//  1) WindowScoreFrame：8 格点阵上的 256×256 窗口加权得分**精确表**。用二维可分离
//     前缀和（chunk 行方向先做半格矩形线性组合，再做行前缀）一次算好；每个窗口得分
//     与 MultiFarmPlanner 的 CPU 逐窗口实现、GPU windowScores 逐位一致（整数运算）。
//     —— 搜索期每个候选单窗口得分从 O(窗口 chunk 数) 降到 O(1)，结果零变化。
//  2) WindowRank：按 (score desc, nz asc, nx asc) 的全局严格全序（与 planner 的
//     betterSingle 比较器一致），用于把「小方形内 top-poolN 窗口」的枚举从 O(|小方形|)
//     降为「沿全局排名扫描、命中即收」，且在相同比较器下**等价**。
//  3) unionUpperBoundTopK：区域 R 内任意 K 个窗口的并集得分上界 = R 内单窗口得分最大的
//     K 个之和（并集 ≤ 逐窗口和；任意 K 子集 ≤ 全局最大的 K 个）。剪枝只用严格不等式
//     UB < best，故不会丢掉同分方案（见 docs/research/3.15.2/brute_pruning.md 的证明）。
//
// 所有量都是 1e9 定点整数（与 planner 的 kWeightScale 一致），整数加法无溢出风险：
// 单窗口 ≤ 65536×1e9 ≈ 6.6e13，K ≤ 20000 时 K 倍仍 < 2^63。

#include <cstdint>
#include <vector>

namespace slime {
namespace multifarm {

// ---------------------------------------------------------------------------
// 只读栅格视图（与 MultiFarmPlanner 启动阶段物化的数组同构）。
//   slime：w×h 字节，1 = 史莱姆区块；行主序（z 外层、x 内层）。
//   weight：w×h int64，权重 1e9 定点；仅当 slime=1 且 weight>0 时参与窗口得分。
// 栅格必须完整覆盖请求窗口（调用方负责；覆盖不足时 build 返回 false）。
// ---------------------------------------------------------------------------
struct GridView {
    int minCX = 0;
    int minCZ = 0;
    int w = 0;
    int h = 0;
    const uint8_t* slime = nullptr;
    const int64_t* weight = nullptr;
};

// 8 格点阵窗口得分表。scores 行主序（nz 外层、nx 内层）。
struct WindowScoreFrame {
    int minNx = 0;
    int maxNx = -1;
    int minNz = 0;
    int maxNz = -1;
    int nxCount = 0;
    int nzCount = 0;
    std::vector<int64_t> scores;

    bool valid() const noexcept { return nxCount > 0 && nzCount > 0; }
    void clear() noexcept
    {
        minNx = 0;
        maxNx = -1;
        minNz = 0;
        maxNz = -1;
        nxCount = 0;
        nzCount = 0;
        scores.clear();
    }
    bool contains(int nx, int nz) const noexcept
    {
        return nx >= minNx && nx <= maxNx && nz >= minNz && nz <= maxNz;
    }
    int64_t at(int nx, int nz) const noexcept
    {
        if (!contains(nx, nz)) return 0;
        return scores[static_cast<size_t>(nz - minNz) * static_cast<size_t>(nxCount) +
                      static_cast<size_t>(nx - minNx)];
    }
};

// 精确构造窗口得分表（窗口半边长固定 128 block、chunk 边长固定 16 block，与 planner 一致）。
//   nxMin..nxMax / nzMin..nzMax：需要覆盖的 8 格点阵窗口中心范围（含端点）。
//   budgetBytes > 0 时按预计峰值内存做硬限制；超限返回 false（out 被清空）。
// 返回 false 时调用方必须回退到逐窗口 CPU 计算（保持旧行为）。
bool buildWindowScoreFrame(const GridView& grid, int nxMin, int nxMax, int nzMin, int nzMax,
                           int64_t budgetBytes, WindowScoreFrame& out);

// ---------------------------------------------------------------------------
// 全局排名：order 为 frame 内索引（iz*nxCount+ix）按 (score desc, nz asc, nx asc) 排序。
// 注意：该全序与 planner 的 betterSingle 完全一致，因此「小方形内 top-poolN」可由
// 沿 order 扫描 + 范围过滤得到，且顺序、集合都与逐点 partial_topN 相同。
// ---------------------------------------------------------------------------
struct WindowRank {
    const WindowScoreFrame* frame = nullptr;
    std::vector<int32_t> order;

    bool valid() const noexcept { return frame && frame->valid() && !order.empty(); }
    void clear() noexcept
    {
        frame = nullptr;
        order.clear();
    }
};

void buildWindowRank(const WindowScoreFrame& frame, WindowRank& out);

struct RankedWindow {
    int nx = 0;
    int nz = 0;
    int64_t score = 0;
};

// 沿全局排名把落在 [nx0,nx1]×[nz0,nz1] 内的窗口写入 out（最多 poolN 个，按全局顺序）。
//   maxScan：最多扫描的 order 条目数；超出则返回 false（调用方应回退逐点枚举）。
//   exhausted：扫描到排名末尾（若仍未收满 poolN，说明区域内窗口总数不足 poolN）。
// 返回值：true = 已收满 poolN 或 exhausted；false = 扫描预算耗尽。
bool collectTopWindows(const WindowRank& rank, int nx0, int nx1, int nz0, int nz1, int poolN,
                       int maxScan, std::vector<RankedWindow>& out, bool* exhausted);

// 区域 R 内「单窗口得分最大的 K 个」之和。要求 R 内所有窗口都在 frame 覆盖范围内；
// 越界部分按 0 处理（调用方保证不缺）。k<=0 或 R 为空返回 0。
int64_t topKSumInRect(const WindowScoreFrame& frame, int nx0, int nx1, int nz0, int nz1, int k);

// 严格上界引理（用于测试与文档）：区域内任意 K 个窗口并集得分 ≤ topKSumInRect。
// 无状态便于单元测试；实际剪枝直接用 topKSumInRect。
int64_t unionUpperBoundTopK(const WindowScoreFrame& frame, int nx0, int nx1, int nz0, int nz1,
                            int k);

// ---------------------------------------------------------------------------
// 「满覆盖」区域上界（比 top-K 单窗口和紧得多）：
//   v_chunk = slime ? max(weight,0) : 0（1e9 定点）。
//   任意 K 个窗口的并集 ⊆ 这些窗口中心张成的区域外扩 128；对包含并集的区域 R：
//     score(union) = Σ_{chunk∈R} v_chunk · coveredBlocks_chunk
//                  ≤ 256 · Σ_{chunk∈R} v_chunk   （每 chunk 至多 256 个 1×1 方块）
//   Σ v_chunk 用二维前缀和 O(1) 查询。K 大（并集接近覆盖整块 R）时该界接近真实值，
//   与 top-K 单窗口和上界取 min 可显著收紧。
// ---------------------------------------------------------------------------
struct ChunkWeightPrefix {
    int minCX = 0;
    int minCZ = 0;
    int w = 0;
    int h = 0;
    std::vector<int64_t> prefix; // (w+1)*(h+1)，行主序；prefix[z*(w+1)+x]

    bool valid() const noexcept { return w > 0 && h > 0; }
    void clear() noexcept
    {
        minCX = 0;
        minCZ = 0;
        w = 0;
        h = 0;
        prefix.clear();
    }
    // 返回矩形（chunk 坐标、含端点；越界自动裁剪到前缀覆盖范围外按 0）的 Σ v_chunk。
    int64_t sum(int cx0, int cx1, int cz0, int cz1) const noexcept;
};

// 从只读栅格构造前缀和（O(|grid|)，int64 无溢出：每 chunk v ≤ 1e9，全图前缀也 < 2^63）。
bool buildChunkWeightPrefix(const GridView& grid, ChunkWeightPrefix& out);

// 满覆盖上界：256 · Σ_{chunk∈[cx0..cx1]×[cz0..cz1]} v_chunk。
int64_t fullCoverUpperBound(const ChunkWeightPrefix& prefix, int cx0, int cx1, int cz0, int cz1);

// ---------------------------------------------------------------------------
// 8 格微格权重前缀和 + 容斥并集评分（K 较小时替代掩码 OR 的精确局部交换评分）。
//
// 关键几何：候选窗口中心在 8 格点阵 ⇒ 窗口边界都是 8 的倍数；任意多个轴对齐窗口的交
// 仍是轴对齐矩形（x/z 区间分别取交），且边界仍是 8 的倍数。把每个 16×16 chunk 拆成
// 4 个 8×8 微格，微格权重 = slime ? 64·w : 0（w 为 1e9 定点），则任意窗口并集得分 =
// 容斥和 Σ_{∅≠T⊆W} (-1)^{|T|+1} score(∩T)，每一项都是 O(1) 微格矩形查询。
// 对 K 个窗口是 2^K-1 次查询（K≤8 时 ≤255 次）；与掩码 OR 路径逐位同值（全整数运算）。
// ---------------------------------------------------------------------------
constexpr int kMaxInclusionExclusionWindows = 8;

struct MicrocellWeightPrefix {
    int originBlockX = 0; // = grid.minCX * 16（8 的倍数）
    int originBlockZ = 0;
    int microW = 0;       // = 2 * grid.w
    int microH = 0;       // = 2 * grid.h
    std::vector<int64_t> prefix; // (microW+1)*(microH+1)，行主序

    bool valid() const noexcept { return microW > 0 && microH > 0; }
    void clear() noexcept
    {
        originBlockX = 0;
        originBlockZ = 0;
        microW = 0;
        microH = 0;
        prefix.clear();
    }
    // 8 格对齐矩形 [minX,maxX]×[minZ,maxZ] 的加权史莱姆方块得分（越界裁剪）。
    int64_t rectScore(int minX, int maxX, int minZ, int maxZ) const noexcept;
};

bool buildMicrocellWeightPrefix(const GridView& grid, MicrocellWeightPrefix& out);

// 容斥求 count 个 8 格对齐窗口的并集加权得分。count ∈ [1, kMaxInclusionExclusionWindows]；
// 越界/非法输入返回 0。minXs/maxXs/minZs/maxZs 为各窗口的 block 坐标（含端点）。
int64_t unionScoreInclusionExclusion(const MicrocellWeightPrefix& prefix, const int* minXs,
                                      const int* maxXs, const int* minZs, const int* maxZs,
                                      int count);

} // namespace multifarm
} // namespace slime
