// v3.15.x（perf-multi-farm）：多人农场「快速全图」搜索档实现。
//
// v3.15.2（fast-quality）：预算驱动 + 逐级加密。
//
// v3.15.2（fast-hours 修复）：主搜索改为**规范（canonical）前缀顺序**：所有预算都从同一
// 最粗 2 倍阶梯代（8·2^k）开始，逐代 step -> step/2 严格减半，再叠加确定性的高分区域细化；
// 预算只决定跑到第几代/完成哪一级细化/尾段花多少时间，不再参与首代步长选择。
// 因此任意两个预算的已处理主搜索位置序列是前缀关系，「更多预算的采样集合是超集」
// （有限预算下尾段位置仍随预算变化，见文档 §7），从结构上消除旧实现由预算反推任意
// 8 倍数步长导致的 2s/5s/20s 质量非单调。
//
// 与精确档（MultiFarmPlanner.cpp）的区别：
// - 不预计算全范围史莱姆位图 / 区块权重网格（全图范围下不可行），而是「位置驱动」：
//   每个采样位置只构造 [小方形 ± 窗口] 的局部栅格；中等范围在内存允许时退化为
//   一次建好的全局只读栅格（避免每次位置重复回调，质量/速度都更好）；
// - 不做 8 格点阵全量海螺：先按预算选粗步长做全局概览，再按各代高分区域逐级细化；
//   预算越大，粗采样越密、细化层数/区域越多、单点候选抽样越完整；
//   中等范围在预算足够时最终会逐级加密到 8 格点阵全枚举（与精确档逐点等价）；
// - 权重回调只对「史莱姆区块」调用（权重只在史莱姆区块上生效），大幅降低回调成本；
// - 单窗口候选评分用区块权重二维前缀和 O(1) 计算（结果与逐区块累加逐位一致）；
// - 候选点阵抽样上限（stride）、局部搜索 pool 由预算决定，但保持与精确档一致的
//   「先选单窗口高分候选、再 K 点局域交换」流程，便于与精确档对比质量；
// - 质量明确不保证（只保证返回合法方案；中心初始解兜底，任何取消/超时路径不会为空）。
//
// 线程模型：
// - 回调（isSlimeChunk/chunkWeight）只在调用线程串行执行（与精确档的预计算约定一致），
//   因此 GUI 的 BiomeMap 等非线程安全回调仍然安全；
// - 局部栅格按批预生成后，纯计算阶段用 OpenMP 并发（每线程独享 workspace），
//   结果按采样顺序归并，deterministic，progress/onBest 回调由调用线程串行触发；
// - 位置按批生成（批大小按预算/内存动态限制），预算与取消在批边界/栅格构建期间检查；
// - 内存有界：局部栅格批次、候选点缓冲、细化区域数、高分位置列表都有上限，
//   与搜索范围/预算大小无关（全局栅格仅在内存可行时启用，并有硬上限）。
//
// 确定性：采样顺序、编号、归并顺序完全由参数决定，不含随机数；不限时（预算 0）时结果
// 对同一配置完全可复现（并行/串行一致）。有限预算下唯一的不确定性来自「墙钟在哪个批次
// 边界到期」——已处理样本永远是确定性序列的前缀（前缀确定性），文档中明确说明。
//
// v3.15.5（fast-gpu）：真实 GPU 加速（详见 docs/research/3.15.5/fast_gpu.md）：
// - 全局栅格模式：GPU window_scores 一次算完整张 8 格点阵窗口得分表（候选评分查表）；
// - 局部栅格模式：同批重叠位置聚成 GPU 稠密瓦片（位图 + 权重按瓦片去重），位置栅格从瓦片复用；
// - 两条路径都是整数运算，与 CPU 逐位一致；GPU 只改变速度，不改变采样/归并顺序/质量口径；
// - GPU 未启用/不可用/数据放不下（显存容量）时回退 CPU，并在结果里如实记录原因；
//   v3.16.x 起不再按“预估构建耗时/预算”自动改用 CPU（即使 GPU 更慢也优先 GPU）。
//
// v3.19.0（strict-backend）：`MultiFarmOptions::gpuRequired=true` 时快速档进入严格 GPU 模式：
// - 只允许 GPU 计算路径（GPU 位图 + GPU window_scores）；任何 CPU 位图/窗口评分/候选评分
//   回退都不存在：GPU 前置失败 → 整个计划失败（error / gpu*SkipReason 写明原因），不返回
//   「半 GPU 半 CPU」的成功结果；范围、预算、瓦片收益门槛、VRAM/整表容量上限都不再触发
//   CPU 路径（大范围走局部 GPU 瓦片 + 逐位置 GPU window_scores；大表按块调用同一内核）。
// - v3.19.x（strict-biome）：全局栅格与局部瓦片的群系权重网格也由 GPU chunkWeights 生成
//   （Java 1.18+ multi-noise；tiled，per-seed 表在 GpuSession 内缓存），不再调用 CPU
//   chunkWeight；严格成功时 result.gpuWeightUsed==true 且 gpuWeightCells>0。
// - v3.19.x（strict-fast-eval）：严格全局栅格模式的候选抽样/排序 + 2 轮局域交换 + 并集
//   评分由 GPU 内核 fast_eval_positions 整体完成（K<=8、poolN<=32；详见
//   docs/planning/strict_fast_eval_gpu_notes.md）。仍留在 CPU：采样调度/归并/工具人
//   v3.19.x（strict-fast-local-wire）：局部（全图）模式也已接入同一内核的 per-position 前缀
//   模式（RasterStorage.weight → 逐位置子格前缀 + meta），K<=8/poolN<=32 全 GPU；K>8 超限
//   批次仍沿用既有 CPU eval 并记录 skip reason。仍留在 CPU：采样调度/归并/工具人后处理。
// - 非严格 GPU 模式（gpuRequired=false，gpu 非空）与纯 CPU 模式保持原有回退/行为不变。

#include "core/MultiFarmFastPlanner.h"

#include "core/BiomeMap.h"
#include "core/MultiFarmGpuWeights.h"
#include "core/MultiFarmGpuLimits.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _OPENMP
#include <omp.h>
#endif

namespace slime {
namespace {

constexpr int kWindowHalf = 128;       // 主世界窗口半边长（block）
constexpr int kChunk = 16;
constexpr int64_t kWeightScale = 1000000000LL;
constexpr int kMaxTiePlans = 20;
constexpr int kMaxCandidates = 20000;
constexpr int kMaxWorkerThreads = 256;

// ---------------------------------------------------------------- 预算/质量模型
//
// 说明：模型用于「计划」而非「硬保证」——真正的时间预算由墙钟检查点保证。
// 模型只需把工作量安排到与预算同一量级，实际跑快时继续加密、跑慢时提前停下。
constexpr int64_t kFastQualityBudgetMs = 3LL * 3600 * 1000;  // 3 参数估计参考「质量档」预算（数小时）
constexpr int kEstimateThreads = 8;          // 估计用参考线程数（固定，保证估计可复现）
constexpr int kCandidateCapBase = 1024;      // 单点候选抽样基数（精确档的 cap 语义）
constexpr double kSlimeCallbackUs = 0.05;    // isSlimeChunk 单次成本（std::function 调用 + 实测 ~5ns）
constexpr double kWeightCallbackUs = 3.2;    // chunkWeight 单次成本（实测 ~3µs，cubiomes 1.18+）
constexpr double kSlimeRate = 0.10;          // Java 史莱姆区块比例（权重只对史莱姆区块采样）
constexpr double kRasterFixedUs = 50.0;      // 单个局部栅格的固定开销（分配/前缀和/缓存）
// v3.15.2（fast-hours）：预算内「实际执行」预测的局部模式墙钟校准。
// 规划模型（perPositionWallUs）≈ 0.5ms/位置；参考机（Ryzen 5 5600，12 线程，真实
// SlimeEngine+BiomeMap 回调）实测全图局部模式墙钟 ≈0.6~0.9ms/位置（串行栅格构建 ≈0.5ms
// 占大头，并行纯计算只占很小一部分），故预算受限场景按 1.5x 校准预测实际可处理位置数。
// 该系数只用于估计/进度分母，不改变实际采样规划与结果。
constexpr double kLocalWallCalibration = 1.5;
// v3.15.2（fast-hours 修复）：粗采样代位置数低于该值时不进入细化（规范顺序下最粗几代
// 只有 1/9/49/… 个位置，细化无统计意义且会挤占「加密到下一代」的预算）。
constexpr int64_t kRefineMinGenPositions = 1024;
constexpr int kFastTopRegions = 12;          // 每代进入细化的高分粗区域数
constexpr int kFastTopAfterRefine = 8;       // 每级细化后保留的区域数
constexpr int kFastRefineRadius = 2;         // 每个区域 (2R+1)^2 个细化位置
constexpr int kFastMaxRefineLevels = 12;
constexpr int kFastTopPositionList = 256;    // 候选加密重评估/尾段铺开用的高分位置数
constexpr int kFinalMaxRegions = 8;          // 尾段局部铺开的高分区域数
constexpr int kFinalRegionSep = 256;         // 尾段区域最小间隔（block，Chebyshev）
constexpr int kFinalStartHalf = 128;         // 尾段铺开初始半边长（block）
constexpr int kFinalMaxHalf = 8192;          // 尾段铺开最大半边长（block；预算更大时自然先耗尽）
constexpr int64_t kGlobalGridMaxCells = 5000000;      // 全局栅格最大区块数（约 45MB）
constexpr int64_t kGlobalGridMaxBytes = 64LL * 1024 * 1024;
constexpr int64_t kGlobalGridMaxBuildUs = 30000000;   // 不限时也最多 30s 建全局栅格
constexpr int64_t kMaxBatchSamples = 512;             // 每批位置数上限（预算/取消响应粒度）
constexpr int64_t kMaxBatchRasterBytes = 32LL * 1024 * 1024;
constexpr int64_t kMaxPicksPerBatch = 1LL << 20;
constexpr int kRasterAbortCheck = 8;                  // 局部栅格构建期间每 N 个检查一次预算/取消
constexpr double kBudgetSafety = 0.85;                // 计划工作量占预算比例（留出收尾时间）

int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int64_t nowUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int floorDiv(int a, int b)
{
    const int q = a / b;
    const int r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
}

int ceilDiv(int a, int b)
{
    return -floorDiv(-a, b);
}

int64_t floorDiv64(int64_t a, int64_t b)
{
    const int64_t q = a / b;
    const int64_t r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
}

// ---------------------------------------------------------------- 数据结构

struct ChunkMask {
    std::array<uint64_t, 4> w{ 0, 0, 0, 0 };
};

struct ScoreMap {
    std::unordered_map<int64_t, ChunkMask> masks;
    int64_t score = 0;
};

int64_t chunkKey(int cx, int cz)
{
    return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
}

struct SmallRect {
    int minX = 0, minZ = 0, maxX = 0, maxZ = 0;
};

struct Candidate {
    int nx = 0, nz = 0;
    int cx = 0, cz = 0;
    int64_t singleScore = 0;
};

struct PickedCenter {
    int nx = 0;
    int nz = 0;
};

struct MaskTemplate {
    int dx = 0;
    int dz = 0;
    ChunkMask mask;
};

struct CandidateMaskRef {
    const std::vector<MaskTemplate>* tmpl = nullptr;
    int baseCX = 0;
    int baseCZ = 0;
};

// 只读栅格视图：覆盖 [小方形 ± 窗口] 内所有会被访问的区块。
// slime 按 z 行优先；weight 通过二维前缀和（prefix）做 O(1) 查询 —— 前缀和按 x 行优先，
// prefix[x*(h+1)+z] = 左上 (0,0)..(x-1,z-1) 的权重和。
struct Raster {
    const MultiFarmOptions* opts = nullptr;
    int minCX = 0;
    int minCZ = 0;
    int w = 0;
    int h = 0;
    const uint8_t* slime = nullptr;
    const int64_t* prefix = nullptr;

    bool slimeAt(int cx, int cz) const
    {
        const int lx = cx - minCX;
        const int lz = cz - minCZ;
        if (lx >= 0 && lz >= 0 && lx < w && lz < h)
            return slime[static_cast<size_t>(lz) * static_cast<size_t>(w) +
                         static_cast<size_t>(lx)] != 0;
        return opts && opts->isSlimeChunk(cx, cz);
    }
    int64_t weightAt(int cx, int cz) const
    {
        const int lx = cx - minCX;
        const int lz = cz - minCZ;
        if (lx >= 0 && lz >= 0 && lx < w && lz < h) {
            const int stride = h + 1;
            const int64_t* p = prefix;
            const int64_t a = p[static_cast<size_t>(lx) * static_cast<size_t>(stride) + lz];
            const int64_t b =
                p[static_cast<size_t>(lx + 1) * static_cast<size_t>(stride) + lz];
            const int64_t c = p[static_cast<size_t>(lx) * static_cast<size_t>(stride) + lz + 1];
            const int64_t d =
                p[static_cast<size_t>(lx + 1) * static_cast<size_t>(stride) + lz + 1];
            return d - b - c + a;
        }
        if (!opts) return 0;
        double wv = opts->chunkWeight(cx, cz);
        if (!(wv > 0.0) || !std::isfinite(wv)) return 0;
        return static_cast<int64_t>(std::llround(wv * static_cast<double>(kWeightScale)));
    }
    int64_t rectSum(int lx0, int lz0, int lx1, int lz1) const
    {
        const int stride = h + 1;
        const int64_t* p = prefix;
        const int64_t d = p[static_cast<size_t>(lx1 + 1) * static_cast<size_t>(stride) + lz1 + 1];
        const int64_t b = p[static_cast<size_t>(lx0) * static_cast<size_t>(stride) + lz1 + 1];
        const int64_t c = p[static_cast<size_t>(lx1 + 1) * static_cast<size_t>(stride) + lz0];
        const int64_t a = p[static_cast<size_t>(lx0) * static_cast<size_t>(stride) + lz0];
        return d - b - c + a;
    }
    // 256x256 窗口的加权得分（与逐区块累加结果逐位一致；前缀和 O(1) 组合）。
    int64_t singleWindowScore(int cx, int cz) const
    {
        const int minX = cx - kWindowHalf;
        const int maxX = cx + kWindowHalf - 1;
        const int minZ = cz - kWindowHalf;
        const int maxZ = cz + kWindowHalf - 1;
        const int xc0 = floorDiv(minX, kChunk);
        const int xc1 = floorDiv(maxX, kChunk);
        const int zc0 = floorDiv(minZ, kChunk);
        const int zc1 = floorDiv(maxZ, kChunk);
        if (xc0 - minCX < 0 || zc0 - minCZ < 0 || xc1 - minCX >= w || zc1 - minCZ >= h) {
            // 几何上不会发生；回调兜底（调用线程）。
            int64_t score = 0;
            for (int ccz = zc0; ccz <= zc1; ++ccz) {
                for (int ccx = xc0; ccx <= xc1; ++ccx) {
                    if (!slimeAt(ccx, ccz)) continue;
                    const int64_t wv = weightAt(ccx, ccz);
                    if (wv <= 0) continue;
                    const int x0 = (std::max)(minX, ccx * kChunk);
                    const int x1 = (std::min)(maxX, ccx * kChunk + kChunk - 1);
                    const int z0 = (std::max)(minZ, ccz * kChunk);
                    const int z1 = (std::min)(maxZ, ccz * kChunk + kChunk - 1);
                    if (x1 < x0 || z1 < z0) continue;
                    score += static_cast<int64_t>(x1 - x0 + 1) * static_cast<int64_t>(z1 - z0 + 1) * wv;
                }
            }
            return score;
        }
        struct Span {
            int c0;
            int c1;
            int width;
        };
        Span xs[3];
        Span zs[3];
        int nx = 0;
        int nz = 0;
        {
            const bool firstPartial = (minX - xc0 * kChunk) != 0;
            const bool lastPartial = ((maxX + 1) - (xc1 * kChunk)) != kChunk;
            const int i0 = firstPartial ? xc0 + 1 : xc0;
            const int i1 = lastPartial ? xc1 - 1 : xc1;
            if (firstPartial) xs[nx++] = Span{ xc0, xc0, (xc0 + 1) * kChunk - minX };
            if (i0 <= i1) xs[nx++] = Span{ i0, i1, kChunk };
            if (lastPartial) xs[nx++] = Span{ xc1, xc1, maxX - xc1 * kChunk + 1 };
        }
        {
            const bool firstPartial = (minZ - zc0 * kChunk) != 0;
            const bool lastPartial = ((maxZ + 1) - (zc1 * kChunk)) != kChunk;
            const int i0 = firstPartial ? zc0 + 1 : zc0;
            const int i1 = lastPartial ? zc1 - 1 : zc1;
            if (firstPartial) zs[nz++] = Span{ zc0, zc0, (zc0 + 1) * kChunk - minZ };
            if (i0 <= i1) zs[nz++] = Span{ i0, i1, kChunk };
            if (lastPartial) zs[nz++] = Span{ zc1, zc1, maxZ - zc1 * kChunk + 1 };
        }
        int64_t score = 0;
        for (int i = 0; i < nx; ++i) {
            for (int j = 0; j < nz; ++j) {
                const int64_t area =
                    static_cast<int64_t>(xs[i].width) * static_cast<int64_t>(zs[j].width);
                score += area * rectSum(xs[i].c0 - minCX, zs[j].c0 - minCZ, xs[i].c1 - minCX,
                                        zs[j].c1 - minCZ);
            }
        }
        return score;
    }
};

// 局部栅格存储（每个采样位置一份；slime + 权重前缀和）。
struct RasterStorage {
    int minCX = 0;
    int minCZ = 0;
    int w = 0;
    int h = 0;
    std::vector<uint8_t> slime;
    std::vector<int64_t> prefix;
    // v3.19.x（strict-fast-local-wire）：GPU fast-eval 的逐位置 chunk 权重网格（已按 slime 清零，
    // 1e9 定点，z 行主序 w*h）。仅当 keepWeight=true 时构建（严格局部 K<=8 批次），其余路径不占内存。
    std::vector<int64_t> weight;
    bool keepWeight = false;

    Raster view(const MultiFarmOptions* opts) const
    {
        Raster r;
        r.opts = opts;
        r.minCX = minCX;
        r.minCZ = minCZ;
        r.w = w;
        r.h = h;
        r.slime = slime.data();
        r.prefix = prefix.data();
        return r;
    }
    void build(const MultiFarmOptions& opts, const SmallRect& small);
    // v3.15.5（fast-gpu）：从 GPU 局部瓦片（共享位图 + 共享权重）构建同一位置的栅格，
    // 结果与 build() 逐位一致（promise：瓦片位图 == 回调判定、权重按区块去重但同值）。
    void buildFromTile(const MultiFarmOptions& opts, const SmallRect& small,
                       const struct GpuTileRaster& tile);
};

// v3.15.5（fast-gpu）：局部栅格模式的 GPU 稠密瓦片（区块坐标，行主序）。
// 由「同批互相重叠的采样位置」合并出的并集 bbox 一次 GPU 位图扫描 + 一次权重回调去重得到；
// 每个位置再从瓦片复制自己的 [小方形 ± 窗口] 区间并重建前缀和。
struct GpuTileRaster {
    int minCX = 0;
    int minCZ = 0;
    int w = 0;
    int h = 0;
    std::vector<uint8_t> slime;    // 1 = 史莱姆区块
    std::vector<int64_t> weight;   // 1e9 定点权重；非史莱姆区块为 0
    std::vector<uint64_t> words;   // v3.19.0：GPU 扫描得到的打包位图（严格模式本地窗口评分输入）

    bool valid() const { return w > 0 && h > 0; }
    void clear()
    {
        slime.clear();
        weight.clear();
        words.clear();
        w = 0;
        h = 0;
        minCX = 0;
        minCZ = 0;
    }
};

// v3.15.5（fast-gpu）：全局栅格模式的 GPU 窗口得分表（8 格点阵候选，行主序）。
// 整表与 CPU 逐窗口整数求和逐位一致（见 docs/research/3.15.5/fast_gpu.md）；
// 搜索期单窗口得分从「9 次前缀和矩形查询」降为一次数组访问。
struct FastGpuScoreTable {
    int nxMin = 0;
    int nxMax = 0;
    int nzMin = 0;
    int nzMax = 0;
    const std::vector<int64_t>* scores = nullptr;

    bool valid() const { return scores != nullptr && nxMax >= nxMin && nzMax >= nzMin; }
    bool contains(int nx, int nz) const
    {
        return valid() && nx >= nxMin && nx <= nxMax && nz >= nzMin && nz <= nzMax;
    }
    int64_t at(int nx, int nz) const
    {
        const size_t nxCount = static_cast<size_t>(nxMax - nxMin + 1);
        const size_t ix = static_cast<size_t>(nx - nxMin);
        const size_t iz = static_cast<size_t>(nz - nzMin);
        return (*scores)[iz * nxCount + ix];
    }
};

// 小方形对应局部栅格覆盖的区块范围（与 RasterStorage::build 完全一致）。
void rasterChunkBounds(const SmallRect& small, int& minCX, int& maxCX, int& minCZ, int& maxCZ)
{
    minCX = floorDiv(small.minX - kWindowHalf, kChunk);
    maxCX = floorDiv(small.maxX + kWindowHalf - 1, kChunk);
    minCZ = floorDiv(small.minZ - kWindowHalf, kChunk);
    maxCZ = floorDiv(small.maxZ + kWindowHalf - 1, kChunk);
}

// v3.15.5（fast-gpu）：GPU 路径运行时统计（只用于结果诊断/profile，不参与算法决策）。
struct FastGpuRuntime {
    bool requested = false;      // opts.gpu != nullptr
    bool available = false;      // opts.gpu->available()
    bool strict = false;         // v3.19.0：gpuRequired（严格 GPU，禁止 CPU 回退）
    bool bitmapUsed = false;     // GPU 位图（全局栅格 或 局部瓦片）实际使用
    bool scoreUsed = false;      // GPU 全局窗口得分表实际使用
    int64_t bitmapCells = 0;     // GPU 实际物化的区块格数（全局栅格 + 局部瓦片）
    int64_t scoreCandidates = 0; // GPU 窗口得分表候选数（计划值）
    int64_t gpuWaitUs = 0;       // 同步阻塞在 GPU 调用上的墙钟（诊断）
    int64_t scoreBuildUs = 0;    // 全局窗口得分表构建耗时
    int64_t scoreCalls = 0;      // v3.19.0：window_scores 调用次数（严格模式分块诊断）
    int64_t tileBatches = 0;     // 走 GPU 局部瓦片的批次数
    int64_t tilePositions = 0;   // 走 GPU 局部瓦片的位置数
    // v3.19.x（strict-biome）：GPU 群系权重网格诊断
    bool weightUsed = false;
    int64_t weightCells = 0;
    std::string weightSkipReason;
    // v3.19.x（strict-fast-eval）：快速档逐位置 GPU 评估（候选池 + 局域交换 + 并集评分）诊断
    bool fastEvalUsed = false;
    int64_t fastEvalPositions = 0;
    int64_t fastEvalCalls = 0;
    int64_t fastEvalUs = 0;
    int64_t fastEvalCpuPositions = 0;  // 因 K>8/poolN>32 超限（或无 GPU）而沿用 CPU eval 的位置数
    std::string fastEvalSkipReason;
    bool tileDisabled = false;   // 瓦片路径失败后本轮禁用（避免重复失败开销）
    std::string bitmapSkipReason;
    std::string scoreSkipReason;
    std::string tileSkipReason;

    void noteBitmapUsed(int64_t cells)
    {
        bitmapUsed = true;
        bitmapCells += cells;
    }
};

// 全局只读栅格（中等范围可选；一次回调建好，所有位置共享）。
struct GlobalGrid {
    int minCX = 0;
    int minCZ = 0;
    int w = 0;
    int h = 0;
    std::vector<uint8_t> slime;
    std::vector<int64_t> prefix;

    Raster view(const MultiFarmOptions* opts) const
    {
        Raster r;
        r.opts = opts;
        r.minCX = minCX;
        r.minCZ = minCZ;
        r.w = w;
        r.h = h;
        r.slime = slime.data();
        r.prefix = prefix.data();
        return r;
    }
};

// 每个 OpenMP 线程独享的位置级临时缓冲。
struct FastWorkspace {
    std::vector<Candidate> candidates;
    std::vector<int> selection;
    std::vector<int> trial;
    std::vector<char> inSelection;
    std::vector<int64_t> gridCellWeight;
    std::vector<CandidateMaskRef> maskRefs;
    std::vector<ChunkMask> unionMasks;
    std::vector<uint32_t> unionStamp;
    std::vector<int> unionTouched;
    uint32_t unionGeneration = 0;
};

struct FastResult {
    bool valid = false;
    SmallRect small{};
    int64_t score = 0;
    int32_t pickCount = 0;
};

struct WorkerStats {
    int64_t candidateUs = 0;
    int64_t maskUs = 0;
    int64_t scoreUs = 0;
};

// 取消/时间预算停止信号（原子量，从采样线程/内联路径读取）。
// v3.15.2：分两段预算——主搜索（粗采样阶梯+细化）使用 mainDeadline（预算的 ~85%），
// 预留尾段给「最优区域局部铺开」深度搜索；尾段使用完整 deadline。
struct FastAbort {
    const MultiFarmOptions* opts = nullptr;
    int64_t deadlineMs = 0;       // 硬截止（0 = 不限时）
    int64_t mainDeadlineMs = 0;   // 主搜索软截止（0 = 无）
    std::atomic<bool> cancelSeen{ false };
    std::atomic<bool> timeSeen{ false };
    std::atomic<bool> mainSeen{ false };
    std::atomic<bool> stop{ false };
    // v3.19.0（strict-backend）：严格 GPU 模式下 GPU 阶段失败/缺表等「硬失败」。
    // 与取消/超时区分：硬失败必须让 planMultiFarmFast 返回 ok=false，而不是当作预算到点。
    std::atomic<bool> failed{ false };
    std::string failReason;
    std::mutex failMu;
    bool ignoreAbort = false;   // 仅初始解（中心可行解）构建时跳过取消/超时检查

    void fail(const std::string& why)
    {
        {
            std::lock_guard<std::mutex> lock(failMu);
            if (!failed.load(std::memory_order_relaxed)) {
                failReason = why;
                failed.store(true, std::memory_order_relaxed);
            }
        }
        stop.store(true, std::memory_order_relaxed);
    }

    bool check()
    {
        if (ignoreAbort) return false;
        if (stop.load(std::memory_order_relaxed)) return true;
        if (opts->cancel && opts->cancel->load(std::memory_order_relaxed)) {
            cancelSeen.store(true, std::memory_order_relaxed);
            stop.store(true, std::memory_order_relaxed);
            return true;
        }
        if (deadlineMs > 0 && nowMs() >= deadlineMs) {
            timeSeen.store(true, std::memory_order_relaxed);
            stop.store(true, std::memory_order_relaxed);
            return true;
        }
        if (mainDeadlineMs > 0 && nowMs() >= mainDeadlineMs) {
            mainSeen.store(true, std::memory_order_relaxed);
            stop.store(true, std::memory_order_relaxed);
            return true;
        }
        return false;
    }

    // 软截止触发后恢复，用于尾段深度搜索（尾段改用硬 deadline）。
    void resumeForFinalPhase()
    {
        stop.store(false, std::memory_order_relaxed);
        mainSeen.store(false, std::memory_order_relaxed);
        mainDeadlineMs = 0;
    }
};

bool cancelled(const MultiFarmOptions& o)
{
    return o.cancel && o.cancel->load(std::memory_order_relaxed);
}

int resolveFastThreads(const MultiFarmOptions& opts)
{
    int threads = opts.threads;
    if (const char* serial = std::getenv("SLIME_MULTI_SERIAL")) {
        if (*serial && std::atoi(serial) != 0) threads = 1;
    }
    if (threads <= 0) {
        const unsigned hw = std::thread::hardware_concurrency();
        threads = hw > 0 ? static_cast<int>(hw) : 1;
    }
    if (threads < 1) threads = 1;
    if (threads > kMaxWorkerThreads) threads = kMaxWorkerThreads;
    return threads;
}

// ---------------------------------------------------------------- 成本模型（预算规划用）

double rasterCellsForScatter(int scatterHalf)
{
    const double dim = (2.0 * static_cast<double>(scatterHalf) + 2.0 * kWindowHalf) /
                           static_cast<double>(kChunk) +
                       2.0;
    return dim * dim;
}

// 单采样位置的纯计算 CPU 成本（µs）：候选单窗口评分 + K 点局域交换 + 并集评分。
double perPositionEvalCpuUs(int candidateCap, int portalCount)
{
    const double cand = static_cast<double>((std::max)(1, candidateCap));
    const double pick = static_cast<double>(portalCount);
    const double pool = (std::max)(pick + 8.0, pick * 4.0);
    const double kPool = pick * pool;
    // v3.15.2 标定：单窗口评分用前缀和 O(1)（约 40ns/候选），局域交换每次 scoreOnly 约 1.35µs。
    const double us = 0.00016 * cand * 289.0 + 2.7 * kPool + 30.0;
    return (std::max)(35.0, us);
}

// 单采样位置串行回调/栅格构建成本（µs）。
double perPositionRasterUs(int scatterHalf)
{
    const double cells = rasterCellsForScatter(scatterHalf);
    return cells * (kSlimeCallbackUs + kSlimeRate * kWeightCallbackUs) + kRasterFixedUs;
}

int64_t countAtStep(int freeHalf, int step)
{
    if (step <= 0) return 0;
    const int64_t r = static_cast<int64_t>(freeHalf) / step;
    return (2 * r + 1) * (2 * r + 1);
}

int nextStepDown(int step)
{
    if (step <= 8) return 8;
    const int half = step / 2;
    const int rounded = (half / 8) * 8;
    return (rounded < 8) ? 8 : rounded;
}

// v3.15.2（fast-hours 修复）：所有预算统一的「最粗代」步长（8·2^k，位置数为 1 或最小）。
// 预算不再参与首代步长的选择：任意预算都从该最粗点阵开始，逐代 step -> step/2 严格减半，
// 因此「已处理的主搜索位置序列」在任意两个预算之间都是前缀关系（预算只决定跑到第几代、
// 完成到哪一级细化、以及在尾段花多少时间）。从结构上保证「更多预算的采样集合是超集」，
// 消除旧实现由预算反推任意步长导致的非单调。
int coarsestStep(int freeHalf)
{
    constexpr int64_t kStepIntMax = 0x7fffffffLL;
    int64_t step = 8;
    while (step <= static_cast<int64_t>(freeHalf) && step <= kStepIntMax / 2) step *= 2;
    if (step > kStepIntMax) step = kStepIntMax;
    return static_cast<int>(step);
}

// 某代粗采样后「细化」预计位置数（与执行逻辑一致：1/4 步长、半径 2、每级保留 8 区域）。
// v3.15.2（fast-hours 修复）：位置数不足 kRefineMinGenPositions 的代不做细化 ——
// 规范顺序下最粗几代只有 1/9/49/… 个位置，对它们做 5x5 细化既无统计意义，
// 又会把预算从「加密到下一代」挪走；细化只在覆盖足够广的代之后进行。
int64_t refineSampleEstimate(int genStep, int64_t genPositions)
{
    if (genStep <= 8 || genPositions < kRefineMinGenPositions) return 0;
    int refineStep = (std::max)(8, (genStep / 4) / 8 * 8);
    int64_t total = 0;
    int regions = kFastTopRegions;
    const int perRegion = (2 * kFastRefineRadius + 1) * (2 * kFastRefineRadius + 1);
    for (int level = 0; level < kFastMaxRefineLevels; ++level) {
        total += static_cast<int64_t>(regions) * perRegion;
        if (refineStep <= 8) break;
        regions = kFastTopAfterRefine;
        refineStep = (std::max)(8, (refineStep / 4) / 8 * 8);
    }
    return total;
}

// 候选点阵总数（与候选抽样上限无关）。
int64_t totalCandidateLattice(int scatterHalf)
{
    const int64_t perDim = static_cast<int64_t>(2 * scatterHalf) / 8 + 1;
    return perDim * perDim;
}

struct FastWorkPlan {
    bool ok = false;
    bool useGlobal = false;
    int64_t gridCells = 0;
    int candidateCap = kCandidateCapBase;
    int step0 = 8;
    int64_t fullLattice = 0;
    int64_t plannedSamples = 0;       // 计划采样位置数（估计/进度用）
    int64_t progressDenominator = 0;  // 进度条分母
    double perPositionWallUs = 0.0;
    double estimatedSeconds = 0.0;
    // v3.15.2（fast-hours）：预算内「实际执行」预测（仅 timeBudgetMs > 0 时给出）。
    // 计划工作量（按代完整规划）≠ 预算受限时的实际执行：主搜索会跑满预算（末代只做一部分），
    // 未收敛时剩余预算还会用于尾段局部铺开。估计/进度分母使用这里的预测值。
    int64_t predictedSamples = 0;     // 预算内预计实际处理位置数
    double predictedSeconds = 0.0;    // 预算内预计实际墙钟秒数
    bool predictedComplete = false;   // 预计预算内是否完成位置维度收敛
};

FastWorkPlan planFastWork(int searchHalf, int scatterHalf, int portalCount, int64_t timeBudgetMs,
                          int threads)
{
    FastWorkPlan wp;
    if (searchHalf <= 0 || scatterHalf <= 0 || scatterHalf > searchHalf || portalCount <= 0)
        return wp;
    if (threads < 1) threads = 1;
    const int freeHalf = searchHalf - scatterHalf;
    wp.fullLattice = countAtStep(freeHalf, 8);

    // 全局栅格可行性：内存 + 预估构建成本占比（预算太小时不值得先建全局栅格）。
    {
        const int64_t dim = (2LL * (freeHalf + scatterHalf) + 2LL * kWindowHalf) / kChunk + 3;
        const int64_t cells = dim * dim;
        wp.gridCells = cells;
        const int64_t bytesPerCell = static_cast<int64_t>(sizeof(uint8_t) + sizeof(int64_t));
        bool memoryOk = cells > 0 && cells <= kGlobalGridMaxCells &&
                        cells * bytesPerCell <= kGlobalGridMaxBytes;
        const int64_t budgetUs = timeBudgetMs > 0 ? timeBudgetMs * 1000 : kFastQualityBudgetMs * 1000;
        const int64_t allowanceUs =
            timeBudgetMs > 0 ? (std::max)(budgetUs * 3 / 10, int64_t(60000)) : kGlobalGridMaxBuildUs;
        const double buildUs =
            static_cast<double>(cells) * (kSlimeCallbackUs + kSlimeRate * kWeightCallbackUs);
        wp.useGlobal = memoryOk && buildUs <= static_cast<double>(allowanceUs);
    }

    const int64_t candTotal = totalCandidateLattice(scatterHalf);
    int cap = static_cast<int>((std::min)(static_cast<int64_t>(kCandidateCapBase), candTotal));
    if (cap < 1) cap = 1;

    const double rasterUs = wp.useGlobal ? 0.0 : perPositionRasterUs(scatterHalf);
    const int64_t budgetUs = timeBudgetMs > 0 ? timeBudgetMs * 1000 : kFastQualityBudgetMs * 1000;
    const int64_t fixedUs = 3000;  // 初始解 / 模板 / 收尾的粗略预留

    auto perPosWall = [&](int candidateCap) {
        return rasterUs +
               perPositionEvalCpuUs(candidateCap, portalCount) / static_cast<double>(threads);
    };
    auto affordablePositions = [&](int candidateCap) {
        const double wall = perPosWall(candidateCap);
        if (wall <= 0.0) return static_cast<int64_t>(kMaxCandidates) * kMaxCandidates;
        const double avail = static_cast<double>((std::max)(int64_t(1), budgetUs - fixedUs)) / wall;
        if (!(avail > 0.0)) return int64_t(0);
        if (avail > 9.0e15) return static_cast<int64_t>(9.0e15);
        return static_cast<int64_t>(avail);
    };

    // 若「8 格点阵全枚举」在预算内可完成，则逐步加密候选抽样（质量优先）。
    const double gridBuildEstimateUs =
        wp.useGlobal ? static_cast<double>(wp.gridCells) *
                           (kSlimeCallbackUs + kSlimeRate * kWeightCallbackUs)
                     : 0.0;
    if (affordablePositions(cap) >= wp.fullLattice) {
        while (cap < candTotal) {
            const int nextCap =
                static_cast<int>((std::min)(candTotal, static_cast<int64_t>(cap) * 2));
            if (nextCap <= cap) break;
            const double needUs =
                static_cast<double>(wp.fullLattice) * perPosWall(nextCap) + gridBuildEstimateUs;
            if (timeBudgetMs > 0 && needUs > static_cast<double>(budgetUs) * kBudgetSafety) {
                break;
            }
            cap = nextCap;
        }
    }
    wp.candidateCap = cap;

    const int64_t affordable = affordablePositions(cap);
    wp.perPositionWallUs = perPosWall(cap);
    // v3.15.2（fast-hours 修复）：首代步长与预算无关（统一从最粗代开始，逐代 strict /2），
    // 预算只控制规范顺序跑到第几代/哪一级细化/尾段 —— 保证任意两个预算的已处理主搜索
    // 位置序列是前缀关系，从而「更多预算不更差」。
    wp.step0 = coarsestStep(freeHalf);
    if (wp.fullLattice <= 1) wp.step0 = 8;

    // 模拟逐代加密，得到计划工作量 / 预计耗时（预算内从粗到细真实执行）。
    const double globalBuildUs =
        wp.useGlobal ? static_cast<double>(wp.gridCells) *
                           (kSlimeCallbackUs + kSlimeRate * kWeightCallbackUs)
                     : 0.0;
    int64_t planned = 0;
    double costUs = globalBuildUs + static_cast<double>(fixedUs);
    int64_t prevCount = 0;
    int step = wp.step0;
    for (int gen = 0; gen < 64; ++gen) {
        const int64_t cnt = countAtStep(freeHalf, step);
        int64_t newPos = cnt - prevCount;
        if (newPos < 0) newPos = 0;
        const int64_t refinePos = refineSampleEstimate(step, cnt);
        const double genCost = static_cast<double>(newPos + refinePos) * wp.perPositionWallUs;
        if (timeBudgetMs > 0 && planned > 0 &&
            costUs + genCost > static_cast<double>(budgetUs) * kBudgetSafety) {
            break;
        }
        planned += newPos + refinePos;
        costUs += genCost;
        prevCount = cnt;
        if (step == 8) break;
        const int next = nextStepDown(step);
        if (next == step) break;
        step = next;
    }
    if (planned <= 0) {
        planned = 1;
        costUs = static_cast<double>(wp.gridCells) *
                     (kSlimeCallbackUs + kSlimeRate * kWeightCallbackUs) +
                 static_cast<double>(planned) * wp.perPositionWallUs +
                 static_cast<double>(fixedUs);
    }

    // v3.15.2（fast-hours）：预算内「实际执行」预测。
    // 计划模拟只统计「完整跑完的代」，但实际执行在预算到期前不会停：
    // - 主搜索使用预算的 (1 - reserve)（末代可能只处理一部分，按剩余墙钟折算位置数）；
    // - 未收敛时剩余预算用于尾段局部铺开（单位置成本与主段相同）。
    // 这修正了旧估计「预算 60s 报 17s / 报 3.4 万位置，实际跑满 60s / 处理 7.5 万」的模型错误。
    if (timeBudgetMs > 0) {
        const int64_t reserveMs =
            (std::max)(int64_t(20), (std::min)(int64_t(1800000), timeBudgetMs * 12 / 100));
        const int64_t mainBudgetUs = (std::max)(int64_t(1), timeBudgetMs - reserveMs) * 1000;
        const double execWallUs =
            (std::max)(1.0, wp.perPositionWallUs * (wp.useGlobal ? 1.0 : kLocalWallCalibration));
        double execCostUs = static_cast<double>(fixedUs) + globalBuildUs;
        int64_t execSamples = 0;
        bool execComplete = false;
        int64_t execPrevCount = 0;
        int execStep = wp.step0;
        for (int gen = 0; gen < 64; ++gen) {
            const int64_t cnt = countAtStep(freeHalf, execStep);
            const int64_t newPos = (std::max)(int64_t(0), cnt - execPrevCount);
            const int64_t stagePos = newPos + refineSampleEstimate(execStep, cnt);
            const double stageUs = static_cast<double>(stagePos) * execWallUs;
            if (execCostUs + stageUs > static_cast<double>(mainBudgetUs)) {
                const double remainUs = static_cast<double>(mainBudgetUs) - execCostUs;
                if (remainUs > 0.0) execSamples += static_cast<int64_t>(remainUs / execWallUs);
                execCostUs = static_cast<double>(mainBudgetUs);
                break;
            }
            execSamples += stagePos;
            execCostUs += stageUs;
            execPrevCount = cnt;
            if (execStep == 8) {
                execComplete = true;
                break;
            }
            const int execNext = nextStepDown(execStep);
            if (execNext == execStep) {
                execComplete = true;
                break;
            }
            execStep = execNext;
        }
        double execSeconds = 0.0;
        if (execComplete) {
            execSeconds = execCostUs / 1e6;
        } else {
            const double tailUs = static_cast<double>(timeBudgetMs) * 1000.0 - execCostUs;
            if (tailUs > 0.0) execSamples += static_cast<int64_t>(tailUs / execWallUs);
            execSeconds = static_cast<double>(timeBudgetMs) / 1000.0;
        }
        if (execSamples > 0) {
            wp.predictedSamples = execSamples;
            wp.predictedSeconds = execSeconds;
            wp.predictedComplete = execComplete;
        }
    }

    wp.plannedSamples = planned;
    const double wallSeconds = costUs / 1e6;
    wp.estimatedSeconds =
        timeBudgetMs > 0
            ? (std::min)(static_cast<double>(timeBudgetMs) / 1000.0, wallSeconds)
            : wallSeconds;
    if (timeBudgetMs > 0) {
        // 进度分母优先用「预算内实际执行」预测（末代部分 + 尾段），否则小预算下进度会严重不动。
        const int64_t denominatorBase =
            wp.predictedSamples > 0 ? wp.predictedSamples : planned;
        wp.progressDenominator = (std::max)(denominatorBase, affordable * 9 / 10);
    } else {
        wp.progressDenominator = planned;
    }
    wp.ok = true;
    return wp;
}

// ---------------------------------------------------------------- 栅格构建

void RasterStorage::build(const MultiFarmOptions& opts, const SmallRect& small)
{
    int maxCX = 0;
    int maxCZ = 0;
    rasterChunkBounds(small, minCX, maxCX, minCZ, maxCZ);
    w = maxCX - minCX + 1;
    h = maxCZ - minCZ + 1;
    slime.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
    prefix.assign(static_cast<size_t>(w + 1) * static_cast<size_t>(h + 1), 0);
    if (keepWeight) weight.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    const int stride = h + 1;
    for (int lx = 0; lx < w; ++lx) {
        const int cx = minCX + lx;
        const int64_t* prevRow = prefix.data() + static_cast<size_t>(lx) * static_cast<size_t>(stride);
        int64_t* curRow = prefix.data() + static_cast<size_t>(lx + 1) * static_cast<size_t>(stride);
        int64_t rowAcc = 0;
        for (int lz = 0; lz < h; ++lz) {
            const int cz = minCZ + lz;
            const bool isSlime = opts.isSlimeChunk(cx, cz);
            slime[static_cast<size_t>(lz) * static_cast<size_t>(w) + static_cast<size_t>(lx)] =
                isSlime ? 1 : 0;
            int64_t wv = 0;
            if (isSlime) {
                // 权重只在史莱姆区块上生效：非史莱姆区块不调用昂贵的群系回调。
                double wvRaw = opts.chunkWeight(cx, cz);
                if (wvRaw > 0.0 && std::isfinite(wvRaw)) {
                    wv = static_cast<int64_t>(
                        std::llround(wvRaw * static_cast<double>(kWeightScale)));
                }
            }
            if (keepWeight) {
                weight[static_cast<size_t>(lz) * static_cast<size_t>(w) + static_cast<size_t>(lx)] =
                    wv;
            }
            rowAcc += wv;
            curRow[lz + 1] = prevRow[lz + 1] + rowAcc;
        }
    }
}

// v3.15.5（fast-gpu）：从共享瓦片构建位置栅格。语义与 build() 完全一致：
// - 位图来自 GPU（contract：与 opts.isSlimeChunk 对 (Version::Java, opts.seed) 逐位一致）；
// - 权重在瓦片构建时已按区块调用过一次 opts.chunkWeight（同样 1e9 定点量化），此处只复制；
// - 前缀和公式与 build() 相同（行累加 + 上方行前缀相加），因此逐位相等。
void RasterStorage::buildFromTile(const MultiFarmOptions& opts, const SmallRect& small,
                                  const GpuTileRaster& tile)
{
    (void)opts;
    int maxCX = 0;
    int maxCZ = 0;
    rasterChunkBounds(small, minCX, maxCX, minCZ, maxCZ);
    w = maxCX - minCX + 1;
    h = maxCZ - minCZ + 1;
    const int tileW = tile.w;
    const int tileH = tile.h;
    const int offX = minCX - tile.minCX;
    const int offZ = minCZ - tile.minCZ;
    slime.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
    prefix.assign(static_cast<size_t>(w + 1) * static_cast<size_t>(h + 1), 0);
    if (keepWeight) weight.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    else weight.clear();
    const int stride = h + 1;
    for (int lx = 0; lx < w; ++lx) {
        const int tlx = offX + lx;
        const int64_t* prevRow = prefix.data() + static_cast<size_t>(lx) * static_cast<size_t>(stride);
        int64_t* curRow = prefix.data() + static_cast<size_t>(lx + 1) * static_cast<size_t>(stride);
        int64_t rowAcc = 0;
        for (int lz = 0; lz < h; ++lz) {
            const int tlz = offZ + lz;
            // 几何上恒在瓦片内（瓦片 bbox 覆盖簇内所有位置栅格的并集）；越界按 0 防御。
            const bool inTile = tlx >= 0 && tlz >= 0 && tlx < tileW && tlz < tileH;
            const size_t tileAt = static_cast<size_t>(tlz) * static_cast<size_t>(tileW) +
                                  static_cast<size_t>(tlx);
            const uint8_t isSlime = inTile ? tile.slime[tileAt] : 0;
            slime[static_cast<size_t>(lz) * static_cast<size_t>(w) + static_cast<size_t>(lx)] =
                isSlime;
            const int64_t wv = inTile ? tile.weight[tileAt] : 0;
            if (keepWeight) {
                weight[static_cast<size_t>(lz) * static_cast<size_t>(w) + static_cast<size_t>(lx)] =
                    wv;
            }
            rowAcc += wv;
            curRow[lz + 1] = prevRow[lz + 1] + rowAcc;
        }
    }
}

// v3.15.5（fast-gpu）：全局栅格的 GPU 预取/权重物化选项。
struct FastGlobalGridGpu {
    bool wantBitmap = false;   // 尝试用 GPU 位图替代 isSlimeChunk 串行回调
    bool wantWeights = false;  // 额外物化 int64 权重数组（GPU window_scores 输入）
    bool bitmapUsed = false;
    std::string bitmapErr;
    // v3.19.x（strict-biome）：全局栅格权重由 GPU 生成（严格模式）
    bool weightUsed = false;
    int64_t weightCells = 0;
    std::vector<uint64_t> words;    // GPU 位图 word（wantBitmap 成功时；否则 CPU 打包）
    std::vector<int64_t> weights;   // 仅 wantWeights
};

bool buildGlobalGrid(const MultiFarmOptions& opts, FastAbort& abort, GlobalGrid& grid,
                     FastGlobalGridGpu* gpuOpt, bool strictGpu = false, std::string* errOut = nullptr)
{
    const int64_t minX = static_cast<int64_t>(opts.centerX) - opts.searchHalf - kWindowHalf;
    const int64_t maxX = static_cast<int64_t>(opts.centerX) + opts.searchHalf + kWindowHalf - 1;
    const int64_t minZ = static_cast<int64_t>(opts.centerZ) - opts.searchHalf - kWindowHalf;
    const int64_t maxZ = static_cast<int64_t>(opts.centerZ) + opts.searchHalf + kWindowHalf - 1;
    const int64_t minCX64 = floorDiv64(minX, kChunk);
    const int64_t maxCX64 = floorDiv64(maxX, kChunk);
    const int64_t minCZ64 = floorDiv64(minZ, kChunk);
    const int64_t maxCZ64 = floorDiv64(maxZ, kChunk);
    const int64_t w64 = maxCX64 - minCX64 + 1;
    const int64_t h64 = maxCZ64 - minCZ64 + 1;
    if (w64 <= 0 || h64 <= 0 || w64 * h64 > kGlobalGridMaxCells ||
        w64 * h64 * static_cast<int64_t>(sizeof(uint8_t) + sizeof(int64_t)) >
            kGlobalGridMaxBytes) {
        if (errOut) *errOut = "global grid exceeds host memory cap";
        return false;
    }
    grid.minCX = static_cast<int>(minCX64);
    grid.minCZ = static_cast<int>(minCZ64);
    grid.w = static_cast<int>(w64);
    grid.h = static_cast<int>(h64);
    const int w = grid.w;
    const int h = grid.h;
    grid.slime.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    grid.prefix.assign(static_cast<size_t>(w + 1) * static_cast<size_t>(h + 1), 0);

    // ---- 1) 史莱姆位图：优先 GPU（contract：与 isSlimeChunk 对 Java+seed 逐位一致） ----
    bool bitmapFromGpu = false;
    std::vector<uint64_t> gpuWords;
    if (strictGpu && (!gpuOpt || !gpuOpt->wantBitmap || !opts.gpu)) {
        if (errOut) *errOut = "strict GPU mode: GPU bitmap stage not configured";
        return false;
    }
    if (gpuOpt && gpuOpt->wantBitmap && opts.gpu) {
        const int wpr = (w + 63) / 64;
        std::string err;
        const int64_t t0 = nowUs();
        if (opts.gpu->scanRectWords(Version::Java, opts.seed, grid.minCX, grid.minCZ, w, h, gpuWords,
                                    &err)) {
            if (gpuWords.size() >= static_cast<size_t>(wpr) * static_cast<size_t>(h)) {
                bitmapFromGpu = true;
                gpuOpt->bitmapUsed = true;
                gpuOpt->words = std::move(gpuWords);
            } else {
                gpuOpt->bitmapErr = "GPU bitmap size mismatch (" + std::to_string(gpuWords.size()) +
                                    " words, expected " +
                                    std::to_string(static_cast<size_t>(wpr) * h) + ")";
            }
        } else {
            gpuOpt->bitmapErr =
                "GPU bitmap prefetch failed" + (err.empty() ? std::string() : ": " + err);
        }
        (void)t0;
    }
    if (bitmapFromGpu) {
        const int wpr = (w + 63) / 64;
        for (int lz = 0; lz < h; ++lz) {
            for (int lx = 0; lx < w; ++lx) {
                const uint64_t word =
                    gpuOpt->words[static_cast<size_t>(lz) * static_cast<size_t>(wpr) +
                                  static_cast<size_t>(lx >> 6)];
                grid.slime[static_cast<size_t>(lz) * static_cast<size_t>(w) +
                           static_cast<size_t>(lx)] =
                    ((word >> (static_cast<unsigned>(lx) & 63U)) & 1ULL) ? 1 : 0;
            }
        }
    } else if (strictGpu) {
        // v3.19.0（strict-backend）：严格 GPU 模式绝不改走 CPU isSlimeChunk 回调；
        // 位图是 GPU 必需阶段，失败即整个计划失败（调用方返回明确错误）。
        if (errOut) {
            *errOut = !gpuOpt || gpuOpt->bitmapErr.empty()
                          ? "strict GPU bitmap prefetch failed"
                          : gpuOpt->bitmapErr;
        }
        return false;
    } else {
        for (int lx = 0; lx < w; ++lx) {
            if ((lx & 255) == 0 && abort.check()) return false;
            const int cx = grid.minCX + lx;
            for (int lz = 0; lz < h; ++lz) {
                grid.slime[static_cast<size_t>(lz) * static_cast<size_t>(w) +
                           static_cast<size_t>(lx)] =
                    opts.isSlimeChunk(cx, grid.minCZ + lz) ? 1 : 0;
            }
        }
    }
    // 全局窗口得分表需要 packed word；GPU 位图失败但 GPU 仍可用于评分时在 CPU 侧打包。
    if (gpuOpt && gpuOpt->wantWeights && !bitmapFromGpu) {
        const int wpr = (w + 63) / 64;
        gpuOpt->words.assign(static_cast<size_t>(wpr) * static_cast<size_t>(h), 0);
        for (int lz = 0; lz < h; ++lz) {
            for (int lx = 0; lx < w; ++lx) {
                if (!grid.slime[static_cast<size_t>(lz) * static_cast<size_t>(w) +
                                static_cast<size_t>(lx)])
                    continue;
                gpuOpt->words[static_cast<size_t>(lz) * static_cast<size_t>(wpr) +
                              static_cast<size_t>(lx >> 6)] |=
                    (1ULL << (static_cast<unsigned>(lx) & 63U));
            }
        }
    }

    // ---- 2) 权重前缀和（权重只在史莱姆区块上生效；GPU 表需要时同步物化权重数组） ----
    // v3.19.x（strict-biome）：严格模式下整张权重网格由 GPU 生成（Java 1.18+
    // multi-noise，tiled chunkWeights）；不再调用 CPU chunkWeight 回调。
    if (gpuOpt && gpuOpt->wantWeights)
        gpuOpt->weights.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    const int stride = h + 1;
    if (strictGpu) {
        if (!gpuOpt || !opts.gpu) {
            if (errOut) *errOut = "biome-weight: strict GPU weight stage not configured";
            return false;
        }
        std::vector<int64_t> gpuWeights;
        std::string weightErr;
        int64_t weightCells = 0;
        if (!computeGpuChunkWeightGrid(*opts.gpu, opts, grid.minCX, grid.minCZ, w, h, gpuWeights,
                                       &weightErr, &weightCells)) {
            if (errOut) *errOut = "biome-weight: " + weightErr;
            return false;
        }
        gpuOpt->weightUsed = true;
        gpuOpt->weightCells = weightCells;
        if (gpuOpt->wantWeights) gpuOpt->weights = gpuWeights;
        for (int lx = 0; lx < w; ++lx) {
            const int64_t* prevRow = grid.prefix.data() + static_cast<size_t>(lx) * stride;
            int64_t* curRow = grid.prefix.data() + static_cast<size_t>(lx + 1) * stride;
            int64_t rowAcc = 0;
            for (int lz = 0; lz < h; ++lz) {
                const size_t at = static_cast<size_t>(lz) * static_cast<size_t>(w) +
                                  static_cast<size_t>(lx);
                // CPU build() only adds weight on slime chunks; mirror that in the prefix.
                const int64_t wv = grid.slime[at] ? gpuWeights[at] : 0;
                if (gpuOpt->wantWeights) gpuOpt->weights[at] = wv;
                rowAcc += wv;
                curRow[lz + 1] = prevRow[lz + 1] + rowAcc;
            }
        }
        return true;
    }
    int64_t cellsDone = 0;
    for (int lx = 0; lx < w; ++lx) {
        if ((cellsDone & 4095) == 0 && abort.check()) return false;
        const int cx = grid.minCX + lx;
        const int64_t* prevRow = grid.prefix.data() + static_cast<size_t>(lx) * stride;
        int64_t* curRow = grid.prefix.data() + static_cast<size_t>(lx + 1) * stride;
        int64_t rowAcc = 0;
        for (int lz = 0; lz < h; ++lz) {
            const int cz = grid.minCZ + lz;
            const size_t at = static_cast<size_t>(lz) * static_cast<size_t>(w) +
                              static_cast<size_t>(lx);
            const bool isSlime = grid.slime[at] != 0;
            int64_t wv = 0;
            if (isSlime) {
                double wvRaw = opts.chunkWeight(cx, cz);
                if (wvRaw > 0.0 && std::isfinite(wvRaw)) {
                    wv = static_cast<int64_t>(
                        std::llround(wvRaw * static_cast<double>(kWeightScale)));
                }
            }
            if (gpuOpt && gpuOpt->wantWeights) gpuOpt->weights[at] = wv;
            rowAcc += wv;
            curRow[lz + 1] = prevRow[lz + 1] + rowAcc;
        }
        cellsDone += h;
    }
    return true;
}

// v3.15.5（fast-gpu）：局部栅格模式的稠密批次聚类。
// 把同批 tasks[0,count) 中「互相重叠」的位置聚成空间簇：簇的并集 bbox 至少比逐位置
// 栅格面积之和显著小（fastGpuTileWorthwhile），这样 GPU 瓦片的权重回调去重才有净收益。
// 只依赖任务顺序与几何，输出确定性的 [first,last) 区间列表；单元素簇不输出（无共享收益）。
void clusterDenseTileTasks(const SmallRect* tasks, int count, std::vector<std::pair<int, int>>& out)
{
    using namespace multifarm_gpu_limits;
    out.clear();
    int i = 0;
    while (i < count) {
        int e = i;
        int bbMinCX = 0, bbMaxCX = 0, bbMinCZ = 0, bbMaxCZ = 0;
        int64_t sumCells = 0;
        bool init = false;
        while (e < count) {
            int mnX = 0, mxX = 0, mnZ = 0, mxZ = 0;
            rasterChunkBounds(tasks[e], mnX, mxX, mnZ, mxZ);
            const int64_t cells =
                static_cast<int64_t>(mxX - mnX + 1) * static_cast<int64_t>(mxZ - mnZ + 1);
            int nMinCX = init ? (std::min)(bbMinCX, mnX) : mnX;
            int nMaxCX = init ? (std::max)(bbMaxCX, mxX) : mxX;
            int nMinCZ = init ? (std::min)(bbMinCZ, mnZ) : mnZ;
            int nMaxCZ = init ? (std::max)(bbMaxCZ, mxZ) : mxZ;
            const int64_t bboxCells =
                static_cast<int64_t>(nMaxCX - nMinCX + 1) * static_cast<int64_t>(nMaxCZ - nMinCZ + 1);
            const int64_t nextSum = sumCells + cells;
            // 第一个位置无条件纳入（单元素簇在收敛判定上没有意义）；其后要求并集 bbox
            // 满足瓦片上限且相对逐位置面积之和有足够共享收益。
            const bool accept =
                (e == i) ? (bboxCells <= kFastGpuTileMaxCells)
                         : (bboxCells <= kFastGpuTileMaxCells &&
                            fastGpuTileWorthwhile(bboxCells, nextSum));
            if (!accept) break;
            bbMinCX = nMinCX;
            bbMaxCX = nMaxCX;
            bbMinCZ = nMinCZ;
            bbMaxCZ = nMaxCZ;
            sumCells = nextSum;
            init = true;
            ++e;
        }
        if (e - i >= 2) {
            out.emplace_back(i, e);
            i = e;
        } else {
            ++i;
        }
    }
}

enum class GpuTileBuildStatus { NotApplicable, Ok, Aborted, Failed };

// v3.19.x（strict-biome）：局部瓦片构建同时包含 GPU 位图与 GPU 群系权重；tileErr 以
// "biome-weight: " 开头时属于群系权重阶段，否则归为位图阶段（严格失败 error 的 stage 名）。
std::string fastTileFailureText(const char* bitmapPrefix, const std::string& tileErr)
{
    static const char kPrefix[] = "biome-weight: ";
    if (tileErr.rfind(kPrefix, 0) == 0)
        return std::string("biome-weight failed: ") + tileErr.substr(sizeof(kPrefix) - 1);
    return std::string(bitmapPrefix) +
           (tileErr.empty() ? std::string("unknown GPU error") : tileErr);
}

// v3.19.0（strict-backend）：为给定区块矩形构建 GPU 瓦片（一次 scanRectWords + 一次按区块
// 去重的权重回调）。严格模式与普通模式共用；严格模式的单位置栅格、剩余位置也走这里
// （不再调用 CPU isSlimeChunk 回调）。tile.words 保留 GPU 打包位图，供严格模式
// window_scores 输入（与 tile.slime / tile.weight 同几何）。
GpuTileBuildStatus buildGpuTileRegion(const MultiFarmOptions& opts, int minCX, int maxCX, int minCZ,
                                      int maxCZ, int positions, FastAbort& abort,
                                      FastGpuRuntime& gpuRt, GpuTileRaster& tile, std::string* err)
{
    if (!opts.gpu) {
        if (err) *err = "GPU not provided";
        return GpuTileBuildStatus::Failed;
    }
    if (maxCX < minCX || maxCZ < minCZ) {
        if (err) *err = "empty GPU tile region";
        return GpuTileBuildStatus::Failed;
    }
    const int w = maxCX - minCX + 1;
    const int h = maxCZ - minCZ + 1;
    const int wpr = (w + 63) / 64;
    std::vector<uint64_t> words;
    std::string scanErr;
    const int64_t t0 = nowUs();
    const bool scanned =
        opts.gpu->scanRectWords(Version::Java, opts.seed, minCX, minCZ, w, h, words, &scanErr);
    gpuRt.gpuWaitUs += nowUs() - t0;
    if (!scanned || words.size() < static_cast<size_t>(wpr) * static_cast<size_t>(h)) {
        if (err) {
            *err = scanned ? "GPU local tile bitmap size mismatch"
                           : ("GPU local tile bitmap failed" +
                              (scanErr.empty() ? std::string() : ": " + scanErr));
        }
        return GpuTileBuildStatus::Failed;
    }
    tile.minCX = minCX;
    tile.minCZ = minCZ;
    tile.w = w;
    tile.h = h;
    tile.words = std::move(words);
    tile.slime.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    tile.weight.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    for (int lz = 0; lz < h; ++lz) {
        for (int lx = 0; lx < w; ++lx) {
            const uint64_t word =
                tile.words[static_cast<size_t>(lz) * static_cast<size_t>(wpr) +
                           static_cast<size_t>(lx >> 6)];
            tile.slime[static_cast<size_t>(lz) * static_cast<size_t>(w) + static_cast<size_t>(lx)] =
                ((word >> (static_cast<unsigned>(lx) & 63U)) & 1ULL) ? 1 : 0;
        }
    }
    // 权重：CPU 路径按区块去重，瓦片 bbox 内每个史莱姆区块只调用一次；严格 GPU 模式
    // （v3.19.x strict-biome）用 GPU chunkWeights 整块生成，非史莱姆格清零以与 CPU
    // RasterStorage::build() 的前缀和口径逐位一致。
    if (gpuRt.strict) {
        std::vector<int64_t> gpuWeights;
        std::string weightErr;
        int64_t weightCells = 0;
        if (!computeGpuChunkWeightGrid(*opts.gpu, opts, minCX, minCZ, w, h, gpuWeights,
                                       &weightErr, &weightCells)) {
            if (err) *err = "biome-weight: " + weightErr;
            return GpuTileBuildStatus::Failed;
        }
        for (size_t at = 0; at < tile.weight.size(); ++at)
            tile.weight[at] = tile.slime[at] ? gpuWeights[at] : 0;
        gpuRt.weightUsed = true;
        gpuRt.weightCells += weightCells;
    } else {
        int64_t slimeSeen = 0;
        for (int lx = 0; lx < w; ++lx) {
            const int cx = minCX + lx;
            for (int lz = 0; lz < h; ++lz) {
                const size_t at =
                    static_cast<size_t>(lz) * static_cast<size_t>(w) + static_cast<size_t>(lx);
                if (!tile.slime[at]) continue;
                if ((slimeSeen++ & 511) == 0 && abort.check()) return GpuTileBuildStatus::Aborted;
                const double wvRaw = opts.chunkWeight(cx, minCZ + lz);
                if (wvRaw > 0.0 && std::isfinite(wvRaw)) {
                    tile.weight[at] =
                        static_cast<int64_t>(std::llround(wvRaw * static_cast<double>(kWeightScale)));
                }
            }
        }
    }
    const int64_t bboxCells = static_cast<int64_t>(w) * static_cast<int64_t>(h);
    gpuRt.noteBitmapUsed(bboxCells);
    ++gpuRt.tileBatches;
    gpuRt.tilePositions += positions;
    return GpuTileBuildStatus::Ok;
}

// v3.15.5（fast-gpu）：为 tasks[first,last) 的并集 bbox 构建 GPU 瓦片。
// 一次 GPU 位图扫描 + 一次按区块去重的权重回调；成功后每个位置的栅格由 buildFromTile 复用。
// v3.19.0：严格模式不再使用瓦片收益/上限门控来改走 CPU —— 不满足密集成簇收益的位置
// 由 buildGpuSingleTile 逐个用 GPU 位图（仍为 GPU，只是更慢）。
GpuTileBuildStatus buildGpuDenseTile(const MultiFarmOptions& opts, const SmallRect* tasks, int first,
                                     int last, FastAbort& abort, FastGpuRuntime& gpuRt,
                                     GpuTileRaster& tile, std::string* err)
{
    using namespace multifarm_gpu_limits;
    if (!opts.gpu || last - first < 2 || gpuRt.tileDisabled) return GpuTileBuildStatus::NotApplicable;
    int minCX = 0, maxCX = 0, minCZ = 0, maxCZ = 0;
    bool init = false;
    int64_t sumCells = 0;
    for (int i = first; i < last; ++i) {
        int mnX = 0, mxX = 0, mnZ = 0, mxZ = 0;
        rasterChunkBounds(tasks[i], mnX, mxX, mnZ, mxZ);
        if (!init) {
            minCX = mnX;
            maxCX = mxX;
            minCZ = mnZ;
            maxCZ = mxZ;
            init = true;
        } else {
            minCX = (std::min)(minCX, mnX);
            maxCX = (std::max)(maxCX, mxX);
            minCZ = (std::min)(minCZ, mnZ);
            maxCZ = (std::max)(maxCZ, mxZ);
        }
        sumCells += static_cast<int64_t>(mxX - mnX + 1) * static_cast<int64_t>(mxZ - mnZ + 1);
    }
    if (!init) return GpuTileBuildStatus::NotApplicable;
    const int64_t bboxCells =
        static_cast<int64_t>(maxCX - minCX + 1) * static_cast<int64_t>(maxCZ - minCZ + 1);
    if (bboxCells > kFastGpuTileMaxCells || !fastGpuTileWorthwhile(bboxCells, sumCells))
        return GpuTileBuildStatus::NotApplicable;
    return buildGpuTileRegion(opts, minCX, maxCX, minCZ, maxCZ, last - first, abort, gpuRt, tile,
                              err);
}

// v3.19.0（strict-backend）：严格模式局部路径的单位置 GPU 位图（覆盖该位置的完整局部栅格）。
// 无「>=2 个任务 / bbox <= 2M / 收益 >= 25%」门槛：即使位置彼此稀疏也仍由 GPU 建位图，
// 绝不改走 CPU isSlimeChunk 回调（慢是允许的）。
GpuTileBuildStatus buildGpuSingleTile(const MultiFarmOptions& opts, const SmallRect& small,
                                      FastAbort& abort, FastGpuRuntime& gpuRt, GpuTileRaster& tile,
                                      std::string* err)
{
    int minCX = 0, maxCX = 0, minCZ = 0, maxCZ = 0;
    rasterChunkBounds(small, minCX, maxCX, minCZ, maxCZ);
    return buildGpuTileRegion(opts, minCX, maxCX, minCZ, maxCZ, 1, abort, gpuRt, tile, err);
}

// v3.19.0（strict-backend）：严格快速档 GPU 窗口得分表的数据源。
// words / weights 覆盖同一区块矩形（z 行主序；words 每行按 64 位打包，wpr = ceil(w/64)）。
struct GpuScoreSource {
    int minCX = 0;
    int minCZ = 0;
    int w = 0;
    int h = 0;
    const uint64_t* words = nullptr;
    const int64_t* weights = nullptr;
    bool valid() const { return words != nullptr && weights != nullptr && w > 0 && h > 0; }
};

enum class GpuScoreBuildStatus { Ok, Aborted, Failed };

// v3.19.0（strict-backend）：严格模式下把候选矩形 [nxMin..nxMax]×[nzMin..nzMax] 的窗口得分
// 全部交给 GPU window_scores 计算（返回行主序表 [iz*nxCount+ix]，与 CPU 逐窗口整数求和逐位一致）。
//
// 不再受「整表 64MB / 显存候选上限」限制：把候选矩形按 nz 带（必要时再按 x）切成小块，
// 每块候选数 ≤ min(kStrictGpuScoreChunkCandidates, multiFarmGpuScoreCandidateLimit(显存, 切片格数))；
// 每次只上传覆盖该块候选窗口的最小栅格切片（words 重打包 + weights 行切片）并调用同一内核，
// 结果拼回完整表。若单个候选的切片都不满足显存上限，或 GPU 调用失败/尺寸不符 → 失败
// （严格模式绝不改走 CPU 评分）。
GpuScoreBuildStatus buildGpuScoreTableStrict(const MultiFarmOptions& opts, const GpuScoreSource& src,
                                             int nxMin, int nxMax, int nzMin, int nzMax,
                                             int64_t chunkCandidates, FastAbort& abort,
                                             FastGpuRuntime& gpuRt, std::vector<int64_t>& out,
                                             std::string* err)
{
    using namespace multifarm_gpu_limits;
    const auto setErr = [&](const std::string& why) {
        if (err) *err = why;
        return GpuScoreBuildStatus::Failed;
    };
    if (err) err->clear();
    if (!opts.gpu || !src.valid()) return setErr("GPU window-score source unavailable");
    const int nxCount = nxMax - nxMin + 1;
    const int nzCount = nzMax - nzMin + 1;
    if (nxCount <= 0 || nzCount <= 0) return setErr("GPU window-score candidate range is empty");
    const int64_t total = static_cast<int64_t>(nxCount) * static_cast<int64_t>(nzCount);
    out.assign(static_cast<size_t>(total), 0);
    if (chunkCandidates <= 0) chunkCandidates = kStrictGpuScoreChunkCandidates;
    if (chunkCandidates > kStrictGpuScoreChunkCandidates) chunkCandidates = kStrictGpuScoreChunkCandidates;

    struct Chunk {
        int x0, x1, z0, z1;
    };
    std::vector<Chunk> pending;
    pending.push_back(Chunk{ nxMin, nxMax, nzMin, nzMax });
    std::vector<uint64_t> subWords;
    std::vector<int64_t> subWeights;
    std::vector<int64_t> chunkOut;
    const int srcWpr = (src.w + 63) / 64;
    while (!pending.empty()) {
        if (abort.check()) return GpuScoreBuildStatus::Aborted;
        const Chunk c = pending.back();
        pending.pop_back();
        // 覆盖本块候选窗口的最小区块切片。
        const int rMinCX = floorDiv(c.x0 * 8 - kWindowHalf, kChunk);
        const int rMaxCX = floorDiv(c.x1 * 8 + kWindowHalf - 1, kChunk);
        const int rMinCZ = floorDiv(c.z0 * 8 - kWindowHalf, kChunk);
        const int rMaxCZ = floorDiv(c.z1 * 8 + kWindowHalf - 1, kChunk);
        if (rMinCX < src.minCX || rMaxCX > src.minCX + src.w - 1 || rMinCZ < src.minCZ ||
            rMaxCZ > src.minCZ + src.h - 1) {
            return setErr("GPU window-score source does not cover candidate windows at n=(" +
                          std::to_string(c.x0) + "," + std::to_string(c.z0) + ")");
        }
        const int xCount = c.x1 - c.x0 + 1;
        const int zCount = c.z1 - c.z0 + 1;
        const int64_t count = static_cast<int64_t>(xCount) * static_cast<int64_t>(zCount);
        const int subW = rMaxCX - rMinCX + 1;
        const int subH = rMaxCZ - rMinCZ + 1;
        int64_t limit = kStrictGpuScoreChunkCandidates;
        if (chunkCandidates < limit) limit = chunkCandidates;
        const int64_t vramLimit = multiFarmGpuScoreCandidateLimit(
            opts.gpu->globalMemBytes(), static_cast<int64_t>(subW) * static_cast<int64_t>(subH));
        if (vramLimit < limit) limit = vramLimit;
        if (count > limit) {
            // 先切 nz 带（保持 x 连续），再切 x；直到单候选仍放不下才报错。
            if (c.z1 > c.z0) {
                const int mid = c.z0 + (c.z1 - c.z0) / 2;
                pending.push_back(Chunk{ c.x0, c.x1, mid + 1, c.z1 });
                pending.push_back(Chunk{ c.x0, c.x1, c.z0, mid });
                continue;
            }
            if (c.x1 > c.x0) {
                const int mid = c.x0 + (c.x1 - c.x0) / 2;
                pending.push_back(Chunk{ mid + 1, c.x1, c.z0, c.z1 });
                pending.push_back(Chunk{ c.x0, mid, c.z0, c.z1 });
                continue;
            }
            return setErr("GPU window-score chunk for a single candidate exceeds GPU/VRAM limit (" +
                          std::to_string(limit) + ")");
        }

        const bool fullSource = rMinCX == src.minCX && rMaxCX == src.minCX + src.w - 1 &&
                                rMinCZ == src.minCZ && rMaxCZ == src.minCZ + src.h - 1;
        const uint64_t* wordsPtr = src.words;
        const int64_t* weightsPtr = src.weights;
        int wpr = srcWpr;
        if (!fullSource) {
            const int subWpr = (subW + 63) / 64;
            subWords.assign(static_cast<size_t>(subWpr) * static_cast<size_t>(subH), 0);
            subWeights.resize(static_cast<size_t>(subW) * static_cast<size_t>(subH));
            const int offX = rMinCX - src.minCX;
            const int offZ = rMinCZ - src.minCZ;
            for (int lz = 0; lz < subH; ++lz) {
                const uint64_t* srow =
                    src.words + static_cast<size_t>(offZ + lz) * static_cast<size_t>(srcWpr);
                const int64_t* wrow = src.weights +
                                      static_cast<size_t>(offZ + lz) * static_cast<size_t>(src.w) +
                                      static_cast<size_t>(offX);
                uint64_t* drow = subWords.data() + static_cast<size_t>(lz) * static_cast<size_t>(subWpr);
                int64_t* dwrow = subWeights.data() + static_cast<size_t>(lz) * static_cast<size_t>(subW);
                for (int lx = 0; lx < subW; ++lx) {
                    const int sx = offX + lx;
                    if ((srow[sx >> 6] >> (static_cast<unsigned>(sx) & 63U)) & 1ULL)
                        drow[lx >> 6] |= 1ULL << (static_cast<unsigned>(lx) & 63U);
                    dwrow[lx] = wrow[lx];
                }
            }
            wordsPtr = subWords.data();
            weightsPtr = subWeights.data();
            wpr = subWpr;
        }

        WindowScoreParams wsp;
        wsp.regionMinCX = rMinCX;
        wsp.regionMinCZ = rMinCZ;
        wsp.regionW = subW;
        wsp.regionH = subH;
        wsp.wpr = wpr;
        wsp.slimeWords = wordsPtr;
        wsp.chunkWeights = weightsPtr;
        wsp.nxMin = c.x0;
        wsp.nxMax = c.x1;
        wsp.nzMin = c.z0;
        wsp.nzMax = c.z1;
        wsp.windowHalf = kWindowHalf;
        std::string scoreErr;
        chunkOut.clear();
        const int64_t t0 = nowUs();
        const bool ok = opts.gpu->windowScores(wsp, chunkOut, &scoreErr);
        const int64_t us = nowUs() - t0;
        gpuRt.gpuWaitUs += us;
        gpuRt.scoreBuildUs += us;
        ++gpuRt.scoreCalls;
        if (!ok || chunkOut.size() != static_cast<size_t>(count)) {
            if (ok) {
                return setErr("GPU window scores size mismatch (" + std::to_string(chunkOut.size()) +
                              " != " + std::to_string(count) + ")");
            }
            return setErr("GPU window scoring failed" +
                          (scoreErr.empty() ? std::string() : ": " + scoreErr));
        }
        for (int iz = 0; iz < zCount; ++iz) {
            int64_t* dst = out.data() +
                           static_cast<size_t>(c.z0 - nzMin + iz) * static_cast<size_t>(nxCount) +
                           static_cast<size_t>(c.x0 - nxMin);
            const int64_t* srcRow =
                chunkOut.data() + static_cast<size_t>(iz) * static_cast<size_t>(xCount);
            std::copy(srcRow, srcRow + xCount, dst);
        }
    }
    return GpuScoreBuildStatus::Ok;
}

// ---------------------------------------------------------------- 窗口掩码/评分

std::array<std::vector<MaskTemplate>, 4> buildMaskTemplates()
{
    std::array<std::vector<MaskTemplate>, 4> out;
    for (int pz = 0; pz < 2; ++pz) {
        for (int px = 0; px < 2; ++px) {
            std::vector<MaskTemplate>& templates = out[static_cast<size_t>(pz * 2 + px)];
            const int cx = px ? 8 : 0;
            const int cz = pz ? 8 : 0;
            const int minX = cx - kWindowHalf;
            const int maxX = cx + kWindowHalf - 1;
            const int minZ = cz - kWindowHalf;
            const int maxZ = cz + kWindowHalf - 1;
            const int baseCX = floorDiv(minX, kChunk);
            const int baseCZ = floorDiv(minZ, kChunk);
            for (int ccz = baseCZ; ccz <= floorDiv(maxZ, kChunk); ++ccz) {
                for (int ccx = baseCX; ccx <= floorDiv(maxX, kChunk); ++ccx) {
                    const int x0 = (std::max)(minX, ccx * kChunk);
                    const int x1 = (std::min)(maxX, ccx * kChunk + kChunk - 1);
                    const int z0 = (std::max)(minZ, ccz * kChunk);
                    const int z1 = (std::min)(maxZ, ccz * kChunk + kChunk - 1);
                    if (x1 < x0 || z1 < z0) continue;
                    ChunkMask mask;
                    for (int z = z0; z <= z1; ++z) {
                        const int lz = z - ccz * kChunk;
                        const int lx0 = x0 - ccx * kChunk;
                        const int lx1 = x1 - ccx * kChunk;
                        const uint64_t row = ((~0ULL) >> (63 - (lx1 - lx0))) << lx0;
                        mask.w[lz >> 2] |= row << ((lz & 3) * 16);
                    }
                    templates.push_back(MaskTemplate{ ccx - baseCX, ccz - baseCZ, mask });
                }
            }
        }
    }
    return out;
}

CandidateMaskRef maskRefFor(const std::array<std::vector<MaskTemplate>, 4>& templates,
                            const Candidate& c)
{
    const int parityX = (((c.cx % 16) + 16) % 16 == 8) ? 1 : 0;
    const int parityZ = (((c.cz % 16) + 16) % 16 == 8) ? 1 : 0;
    CandidateMaskRef r;
    r.tmpl = &templates[static_cast<size_t>(parityZ * 2 + parityX)];
    r.baseCX = floorDiv(c.cx - kWindowHalf, kChunk);
    r.baseCZ = floorDiv(c.cz - kWindowHalf, kChunk);
    return r;
}

bool candidateBounds(const SmallRect& small, int& nMinX, int& nMaxX, int& nMinZ, int& nMaxZ)
{
    nMinX = ceilDiv(small.minX, 8);
    nMaxX = floorDiv(small.maxX, 8);
    nMinZ = ceilDiv(small.minZ, 8);
    nMaxZ = floorDiv(small.maxZ, 8);
    return nMaxX >= nMinX && nMaxZ >= nMinZ;
}

// v3.19.x（strict-fast-eval）：候选抽样几何。CPU evaluateFastPosition 与 GPU 描述符
// （FastEvalMeta）共用本函数，保证 stride / pick / poolN 公式只保留一份、逐位一致。
struct FastEvalGeom {
    int nMinX = 0, nMaxX = 0, nMinZ = 0, nMaxZ = 0;
    int nxCount = 0, nzCount = 0;
    int stride = 1;
    int pick = 0;
    int poolN = 0;
    bool valid = false;
};

FastEvalGeom fastEvalGeom(const SmallRect& small, int portalCount, int candidateCap)
{
    FastEvalGeom g;
    if (!candidateBounds(small, g.nMinX, g.nMaxX, g.nMinZ, g.nMaxZ)) return g;
    g.nxCount = g.nMaxX - g.nMinX + 1;
    g.nzCount = g.nMaxZ - g.nMinZ + 1;
    const int64_t totalCandidates = static_cast<int64_t>(g.nxCount) * g.nzCount;
    if (totalCandidates < portalCount) return g;
    int stride = 1;
    if (candidateCap > 0 && totalCandidates > candidateCap) {
        stride = static_cast<int>(std::floor(std::sqrt(static_cast<double>(totalCandidates) /
                                                       static_cast<double>(candidateCap))));
        if (stride < 1) stride = 1;
        auto sampleCount = [&](int s) {
            return static_cast<int64_t>((g.nxCount - 1) / s + 1) *
                   static_cast<int64_t>((g.nzCount - 1) / s + 1);
        };
        while (stride > 1 && sampleCount(stride) < portalCount) --stride;
        if (sampleCount(stride) < portalCount) stride = 1;
    }
    const int64_t sampledCount = static_cast<int64_t>((g.nxCount - 1) / stride + 1) *
                                 static_cast<int64_t>((g.nzCount - 1) / stride + 1);
    if (sampledCount < portalCount) return g;
    g.stride = stride;
    g.pick = (std::min)(portalCount, static_cast<int>(sampledCount));
    g.poolN = (std::min)(static_cast<int>(sampledCount), (std::max)(g.pick + 8, g.pick * 4));
    g.valid = true;
    return g;
}

// v3.19.x（strict-fast-eval）：宿主构建 8 方块子格加权前缀和（GPU 并集评分输入）。
//   weights: chunk 权重网格（z 行主序，w*h；已按 slime 清零，1e9 定点）。
//   子格 (sx,sz) 权重 = 64 * weights[(sz>>1)*w + (sx>>1)]（8×8 方块 = 64 方块，单 chunk）。
//   out: (2h+1)*(2w+1) 个 int64，P[z*(2w+1)+x] = Σ_{zz<z, xx<x} 子格权重。
// 与 slime_kernel.cl 的 fev_union_score 读取口径逐位一致；一次性数据准备，不是搜索判定。
void buildFastEvalSubcellPrefix(const int64_t* weights, int w, int h, std::vector<int64_t>& out)
{
    const int pw = 2 * w;
    const int ph = 2 * h;
    const int stride = pw + 1;
    out.assign(static_cast<size_t>(ph + 1) * static_cast<size_t>(stride), 0);
    // 行前缀写入第 z+1 行（第 0 行保持全 0），随后按列累加 → P[z][x] = Σ_{zz<z, xx<x}。
    for (int z = 0; z < ph; ++z) {
        const int cz = z >> 1;
        const int64_t* wrow = weights + static_cast<size_t>(cz) * static_cast<size_t>(w);
        int64_t* row = out.data() + static_cast<size_t>(z + 1) * static_cast<size_t>(stride);
        int64_t acc = 0;
        for (int x = 0; x < pw; ++x) {
            acc += 64LL * wrow[x >> 1];
            row[x + 1] = acc;
        }
    }
    for (int z = 0; z < ph; ++z) {
        int64_t* cur = out.data() + static_cast<size_t>(z + 1) * static_cast<size_t>(stride);
        const int64_t* prev = out.data() + static_cast<size_t>(z) * static_cast<size_t>(stride);
        for (int x = 0; x <= pw; ++x) cur[x] += prev[x];
    }
}

// v3.19.x（strict-fast-local-wire）：局部（全图）严格批次的 GPU fast-eval 数据准备。
// 与全局模式共用同一内核（per-position 前缀模式）：每个位置用自己的 chunk 权重网格
// （RasterStorage.weight，已按 slime 清零）构建 8 方块子格前缀和；该位置的 GPU 窗口得分表
// 拼进 scores（meta.scoreOff/scoreNxMin/scoreNzMin/scoreNxCount），meta.prefOff 为前缀偏移。
//   tasks/storages/scoreData 同序、长度 cnt；仅 g.valid 的位置需要数据（无效位置 pick=0）。
//   eligible=false：任一有效位置 pick > kFastEvalMaxPick 或 poolN > kFastEvalMaxPool
//                   （K>8 等）→ 调用方沿用既有 CPU evaluateFastPosition（skip reason 如实）。
//   返回 false 且 *hardErr 非空：本地数据不一致（严格模式硬失败，不回退 CPU）。
struct FastEvalLocalBatch {
    bool eligible = true;
    std::vector<FastEvalMeta> metas;
    std::vector<int64_t> scoreBuf;
    std::vector<int64_t> prefixBuf;
    std::vector<uint8_t> valid;
    std::vector<int32_t> pickCount;
};

bool buildFastEvalLocalBatch(const SmallRect* tasks, int cnt,
                             const std::vector<RasterStorage>& storages,
                             const std::vector<std::vector<int64_t>>& scoreData, int portalCount,
                             int candidateCap, FastEvalLocalBatch& out, std::string* hardErr)
{
    out = FastEvalLocalBatch{};
    out.metas.assign(static_cast<size_t>(cnt), FastEvalMeta{});
    out.valid.assign(static_cast<size_t>(cnt), 0);
    out.pickCount.assign(static_cast<size_t>(cnt), 0);
    int64_t prefRunning = 0;
    std::vector<int64_t> tmpPrefix;
    for (int i = 0; i < cnt; ++i) {
        const size_t at = static_cast<size_t>(i);
        FastEvalMeta& m = out.metas[at];
        m = FastEvalMeta{};
        const FastEvalGeom g = fastEvalGeom(tasks[at], portalCount, candidateCap);
        if (!g.valid) {
            m.pick = 0;
            m.stride = 1;
            continue;
        }
        if (g.pick > kFastEvalMaxPick || g.poolN > kFastEvalMaxPool) {
            out.eligible = false;
            return true;
        }
        const RasterStorage& st = storages[at];
        const std::vector<int64_t>& sd = scoreData[at];
        const size_t gridCells = static_cast<size_t>(st.w) * static_cast<size_t>(st.h);
        if (st.w <= 0 || st.h <= 0 || st.weight.size() != gridCells) {
            if (hardErr)
                *hardErr = "local GPU fast-eval weight grid missing at position " +
                           std::to_string(i);
            return false;
        }
        const int64_t expectedScores = static_cast<int64_t>(g.nxCount) * g.nzCount;
        if (static_cast<int64_t>(sd.size()) != expectedScores) {
            if (hardErr)
                *hardErr = "local GPU fast-eval score table size mismatch at position " +
                           std::to_string(i);
            return false;
        }
        const int64_t scoreOff = static_cast<int64_t>(out.scoreBuf.size());
        const int64_t prefOff = prefRunning;
        const int64_t prefLen =
            (static_cast<int64_t>(2 * st.w) + 1) * (static_cast<int64_t>(2 * st.h) + 1);
        if (scoreOff + expectedScores > INT32_MAX || prefOff + prefLen > INT32_MAX) {
            if (hardErr) *hardErr = "local GPU fast-eval batch offset exceeds int32";
            return false;
        }
        m.nMinX = g.nMinX;
        m.nMaxX = g.nMaxX;
        m.nMinZ = g.nMinZ;
        m.nMaxZ = g.nMaxZ;
        m.stride = g.stride;
        m.pick = g.pick;
        m.poolN = g.poolN;
        m.scoreOff = static_cast<int32_t>(scoreOff);
        m.scoreNxMin = g.nMinX;
        m.scoreNzMin = g.nMinZ;
        m.scoreNxCount = g.nxCount;
        out.scoreBuf.insert(out.scoreBuf.end(), sd.begin(), sd.end());
        buildFastEvalSubcellPrefix(st.weight.data(), st.w, st.h, tmpPrefix);
        m.prefOff = static_cast<int32_t>(prefOff);
        m.prefBaseX = 2 * st.minCX;
        m.prefBaseZ = 2 * st.minCZ;
        m.prefW = 2 * st.w;
        m.prefH = 2 * st.h;
        m.weightOff = 0;
        out.prefixBuf.insert(out.prefixBuf.end(), tmpPrefix.begin(), tmpPrefix.end());
        prefRunning += prefLen;
        out.valid[at] = 1;
        out.pickCount[at] = static_cast<int32_t>(g.pick);
    }
    return true;
}

// v3.19.0（strict-backend）：严格模式局部路径的逐位置 GPU 窗口得分表。
// 用覆盖该位置的 GPU 瓦片（tile.words / tile.weight，几何为 [小方形 ± 窗口] 或更大簇瓦片）
// 作为 window_scores 输入，按候选矩形分块计算全部候选的单窗口得分。调用方随后仍按与 CPU
// 快速档完全相同的 stride 抽样/局部搜索读取本表（数值与 CPU 前缀和逐位一致）。
// 候选不足 portalCount 的位置不建表（evaluateFastPosition 会把它判为无效位置）。
GpuScoreBuildStatus buildGpuPositionScoreTableStrict(const MultiFarmOptions& opts,
                                                     const SmallRect& small,
                                                     const GpuTileRaster& tile, FastAbort& abort,
                                                     FastGpuRuntime& gpuRt,
                                                     int64_t chunkCandidates,
                                                     std::vector<int64_t>& data,
                                                     FastGpuScoreTable& table, std::string* err)
{
    table = FastGpuScoreTable{};
    data.clear();
    int nMinX = 0, nMaxX = 0, nMinZ = 0, nMaxZ = 0;
    if (!candidateBounds(small, nMinX, nMaxX, nMinZ, nMaxZ)) return GpuScoreBuildStatus::Ok;
    const int64_t totalCandidates =
        static_cast<int64_t>(nMaxX - nMinX + 1) * static_cast<int64_t>(nMaxZ - nMinZ + 1);
    if (totalCandidates < opts.portalCount) return GpuScoreBuildStatus::Ok;
    GpuScoreSource src;
    src.minCX = tile.minCX;
    src.minCZ = tile.minCZ;
    src.w = tile.w;
    src.h = tile.h;
    src.words = tile.words.data();
    src.weights = tile.weight.data();
    const GpuScoreBuildStatus st = buildGpuScoreTableStrict(
        opts, src, nMinX, nMaxX, nMinZ, nMaxZ, chunkCandidates, abort, gpuRt, data, err);
    if (st != GpuScoreBuildStatus::Ok) return st;
    table.nxMin = nMinX;
    table.nxMax = nMaxX;
    table.nzMin = nMinZ;
    table.nzMax = nMaxZ;
    table.scores = &data;
    gpuRt.scoreUsed = true;
    gpuRt.scoreCandidates += totalCandidates;
    return GpuScoreBuildStatus::Ok;
}

void buildScoreMap(const MultiFarmOptions&, const Raster& raster, const std::vector<Candidate>& cs,
                   ScoreMap& sm)
{
    sm.masks.clear();
    sm.score = 0;
    for (const Candidate& c : cs) {
        const int minX = c.cx - kWindowHalf;
        const int maxX = c.cx + kWindowHalf - 1;
        const int minZ = c.cz - kWindowHalf;
        const int maxZ = c.cz + kWindowHalf - 1;
        for (int ccz = floorDiv(minZ, kChunk); ccz <= floorDiv(maxZ, kChunk); ++ccz) {
            for (int ccx = floorDiv(minX, kChunk); ccx <= floorDiv(maxX, kChunk); ++ccx) {
                const int x0 = (std::max)(minX, ccx * kChunk);
                const int x1 = (std::min)(maxX, ccx * kChunk + kChunk - 1);
                const int z0 = (std::max)(minZ, ccz * kChunk);
                const int z1 = (std::min)(maxZ, ccz * kChunk + kChunk - 1);
                if (x1 < x0 || z1 < z0) continue;
                ChunkMask& mask = sm.masks[chunkKey(ccx, ccz)];
                for (int z = z0; z <= z1; ++z) {
                    const int lz = z - ccz * kChunk;
                    const int lx0 = x0 - ccx * kChunk;
                    const int lx1 = x1 - ccx * kChunk;
                    const uint64_t row = ((~0ULL) >> (63 - (lx1 - lx0))) << lx0;
                    mask.w[lz >> 2] |= row << ((lz & 3) * 16);
                }
            }
        }
    }
    for (const auto& kv : sm.masks) {
        const int cx = static_cast<int>(kv.first >> 32);
        const int cz = static_cast<int>(static_cast<int32_t>(kv.first & 0xffffffffULL));
        if (!raster.slimeAt(cx, cz)) continue;
        const int64_t w = raster.weightAt(cx, cz);
        if (w <= 0) continue;
        int blocks = 0;
        for (uint64_t v : kv.second.w) blocks += std::popcount(v);
        sm.score += static_cast<int64_t>(blocks) * w;
    }
}

MultiFarmPlan makePlan(const SmallRect& small, const std::vector<Candidate>& cs, int64_t score)
{
    MultiFarmPlan p;
    p.smallMinX = small.minX;
    p.smallMinZ = small.minZ;
    p.smallMaxX = small.maxX;
    p.smallMaxZ = small.maxZ;
    p.scoreScaled = score;
    p.score = static_cast<double>(score) / static_cast<double>(kWeightScale);
    p.portals.reserve(cs.size());
    p.windows.reserve(cs.size());
    for (const Candidate& c : cs) {
        MultiFarmPortal port;
        port.netherX = c.nx;
        port.netherZ = c.nz;
        port.overX = c.cx;
        port.overZ = c.cz;
        p.portals.push_back(port);
        MultiFarmWindow w;
        w.minX = c.cx - kWindowHalf;
        w.maxX = c.cx + kWindowHalf - 1;
        w.minZ = c.cz - kWindowHalf;
        w.maxZ = c.cz + kWindowHalf - 1;
        p.windows.push_back(w);
    }
    return p;
}

// 近似最少挂机点（与精确档同一优化器；只在被接受的方案上调用）。
// v3.15.5：与精确档共用 core/MultiFarmTools 的 Java 1.18+ 锁定几何（平台 Y=-63、
// 假人固定 Y=-38、半径 sqrt(128²-25²) 圆盘集合覆盖）：硬约束 = 完整覆盖，主目标 = 最少
// 假人数。只在被接受的方案上调用（调用线程）。
void buildTools(const MultiFarmOptions& opts, const Raster& raster, const ScoreMap& sm,
                MultiFarmPlan& plan)
{
    std::vector<MultiFarmToolChunk> targets;
    targets.reserve(sm.masks.size());
    for (const auto& kv : sm.masks) {
        const int cx = static_cast<int>(kv.first >> 32);
        const int cz = static_cast<int>(static_cast<int32_t>(kv.first & 0xffffffffULL));
        if (!raster.slimeAt(cx, cz)) continue;
        const int64_t w = raster.weightAt(cx, cz);
        if (w <= 0) continue;
        bool any = false;
        for (uint64_t v : kv.second.w) any = any || v != 0;
        if (!any) continue;
        MultiFarmToolChunk t;
        t.cx = cx;
        t.cz = cz;
        t.weightScaled = w;
        t.blocks = kv.second.w;
        targets.push_back(t);
    }
    MultiFarmToolOptions toolOpts;   // 锁定几何（默认 MultiFarmToolGeometry）
    toolOpts.cancel = opts.cancel;
    MultiFarmToolBuildResult built = buildMultiFarmTools(targets, toolOpts);
    plan.tools = std::move(built.tools);
    plan.coverage = built.coverage;
}


// ---------------------------------------------------------------- 单位置评估

// 单采样位置评估：抽样候选 -> top-poolN -> 局域交换最大化并集得分。
bool evaluateFastPosition(const MultiFarmOptions& opts,
                          const std::array<std::vector<MaskTemplate>, 4>& templates,
                          const Raster& raster, const FastGpuScoreTable* gpuScoreTable,
                          FastAbort& abort, bool profile, bool requireGpuScore,
                          const SmallRect& small, FastWorkspace& ws, FastResult& out,
                          PickedCenter* picks, WorkerStats& stats, int candidateCap)
{
    out = FastResult{};
    out.small = small;
    if (abort.check()) return false;
    const int64_t tStage0 = profile ? nowUs() : 0;
    // v3.19.x（strict-fast-eval）：候选抽样几何抽到 fastEvalGeom()，CPU 与 GPU 描述符共用。
    const FastEvalGeom geom = fastEvalGeom(small, opts.portalCount, candidateCap);
    if (!geom.valid) return false;
    const int nMinX = geom.nMinX, nMaxX = geom.nMaxX;
    const int nMinZ = geom.nMinZ, nMaxZ = geom.nMaxZ;
    const int stride = geom.stride;
    const int pick = geom.pick;
    const int poolN = geom.poolN;
    const auto betterSingle = [](const Candidate& a, const Candidate& b) {
        if (a.singleScore != b.singleScore) return a.singleScore > b.singleScore;
        if (a.nz != b.nz) return a.nz < b.nz;
        return a.nx < b.nx;
    };
    ws.candidates.clear();
    ws.candidates.reserve(static_cast<size_t>(poolN) + 1);
    bool sorted = false;
    int64_t scanned = 0;
    for (int nz = nMinZ; nz <= nMaxZ; nz += stride) {
        for (int nx = nMinX; nx <= nMaxX; nx += stride) {
            if ((scanned++ & 1023) == 1023 && abort.check()) return false;
            Candidate c;
            c.nx = nx;
            c.nz = nz;
            c.cx = nx * 8;
            c.cz = nz * 8;
            // v3.15.5（fast-gpu）：全局栅格模式下命中 GPU 窗口得分表（与 CPU 前缀和逐位同值）；
            // 无 GPU/表未覆盖时退回局部栅格前缀和，数值等价。
            // v3.19.0（strict-backend）：严格 GPU 模式要求每个抽样候选都必须命中 GPU 得分表；
            // 缺表/未覆盖是硬失败（绝不改用 CPU 前缀和评分）。
            if (gpuScoreTable != nullptr && gpuScoreTable->contains(nx, nz)) {
                c.singleScore = gpuScoreTable->at(nx, nz);
            } else if (requireGpuScore) {
                abort.fail("GPU candidate window score missing from GPU score table at n=(" +
                           std::to_string(nx) + "," + std::to_string(nz) + ")");
                return false;
            } else {
                c.singleScore = raster.singleWindowScore(c.cx, c.cz);
            }
            const size_t size = ws.candidates.size();
            if (size < static_cast<size_t>(poolN)) {
                ws.candidates.push_back(c);
                if (size + 1 == static_cast<size_t>(poolN)) {
                    std::sort(ws.candidates.begin(), ws.candidates.end(), betterSingle);
                    sorted = true;
                }
            } else if (betterSingle(c, ws.candidates.back())) {
                const auto pos = std::upper_bound(
                    ws.candidates.begin(), ws.candidates.end(), c,
                    [&](const Candidate& value, const Candidate& element) {
                        return betterSingle(value, element);
                    });
                ws.candidates.insert(pos, c);
                ws.candidates.pop_back();
            }
        }
    }
    if (!sorted) std::sort(ws.candidates.begin(), ws.candidates.end(), betterSingle);
    if (profile) stats.candidateUs += nowUs() - tStage0;

    // 固定网格上的史莱姆权重（只与栅格有关）。
    const int gridMinCX = floorDiv(small.minX - kWindowHalf, kChunk);
    const int gridMinCZ = floorDiv(small.minZ - kWindowHalf, kChunk);
    const int gridMaxCX = floorDiv(small.maxX + kWindowHalf - 1, kChunk);
    const int gridMaxCZ = floorDiv(small.maxZ + kWindowHalf - 1, kChunk);
    const int gridW = gridMaxCX - gridMinCX + 1;
    const int gridH = gridMaxCZ - gridMinCZ + 1;
    ws.selection.resize(static_cast<size_t>(pick));
    ws.inSelection.assign(ws.candidates.size(), 0);
    for (int i = 0; i < pick; ++i) {
        ws.selection[static_cast<size_t>(i)] = i;
        ws.inSelection[static_cast<size_t>(i)] = 1;
    }
    const int64_t tMask0 = profile ? nowUs() : 0;
    ws.gridCellWeight.resize(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
    for (int lz = 0; lz < gridH; ++lz) {
        for (int lx = 0; lx < gridW; ++lx) {
            const int cx = gridMinCX + lx;
            const int cz = gridMinCZ + lz;
            const int64_t w = raster.slimeAt(cx, cz) ? raster.weightAt(cx, cz) : 0;
            ws.gridCellWeight[static_cast<size_t>(lz) * static_cast<size_t>(gridW) +
                               static_cast<size_t>(lx)] = w > 0 ? w : 0;
        }
    }
    ws.maskRefs.resize(static_cast<size_t>(poolN));
    for (int i = 0; i < poolN; ++i)
        ws.maskRefs[static_cast<size_t>(i)] = maskRefFor(templates, ws.candidates[static_cast<size_t>(i)]);
    if (profile) stats.maskUs += nowUs() - tMask0;

    const int64_t tScore0 = profile ? nowUs() : 0;
    ws.unionMasks.resize(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
    ws.unionStamp.resize(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
    ws.unionTouched.reserve(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
    auto scoreOnly = [&](const std::vector<int>& idx) -> int64_t {
        ++ws.unionGeneration;
        if (ws.unionGeneration == 0) {
            std::fill(ws.unionStamp.begin(), ws.unionStamp.end(), 0);
            ws.unionGeneration = 1;
        }
        ws.unionTouched.clear();
        for (int i : idx) {
            const CandidateMaskRef& ref = ws.maskRefs[static_cast<size_t>(i)];
            for (const MaskTemplate& mt : *ref.tmpl) {
                const int ccx = ref.baseCX + mt.dx;
                const int ccz = ref.baseCZ + mt.dz;
                const int localIdx = (ccz - gridMinCZ) * gridW + (ccx - gridMinCX);
                const size_t at = static_cast<size_t>(localIdx);
                if (ws.unionStamp[at] != ws.unionGeneration) {
                    ws.unionStamp[at] = ws.unionGeneration;
                    ws.unionMasks[at] = mt.mask;
                    ws.unionTouched.push_back(localIdx);
                } else {
                    ChunkMask& dst = ws.unionMasks[at];
                    dst.w[0] |= mt.mask.w[0];
                    dst.w[1] |= mt.mask.w[1];
                    dst.w[2] |= mt.mask.w[2];
                    dst.w[3] |= mt.mask.w[3];
                }
            }
        }
        int64_t score = 0;
        for (int localIdx : ws.unionTouched) {
            const int64_t w = ws.gridCellWeight[static_cast<size_t>(localIdx)];
            if (w <= 0) continue;
            int blocks = 0;
            for (uint64_t v : ws.unionMasks[static_cast<size_t>(localIdx)].w)
                blocks += std::popcount(v);
            score += static_cast<int64_t>(blocks) * w;
        }
        return score;
    };
    int64_t bestLocal = scoreOnly(ws.selection);
    for (int pass = 0; pass < 2; ++pass) {
        if (abort.check()) return false;
        bool improved = false;
        for (int si = 0; si < pick && !improved; ++si) {
            for (int ci = 0; ci < poolN; ++ci) {
                if (ws.inSelection[static_cast<size_t>(ci)]) continue;
                ws.trial = ws.selection;
                ws.trial[static_cast<size_t>(si)] = ci;
                const int64_t v = scoreOnly(ws.trial);
                if (v > bestLocal) {
                    ws.inSelection[static_cast<size_t>(ws.selection[static_cast<size_t>(si)])] = 0;
                    ws.inSelection[static_cast<size_t>(ci)] = 1;
                    ws.selection.swap(ws.trial);
                    bestLocal = v;
                    improved = true;
                    break;
                }
                if ((ci & 31) == 31 && abort.check()) return false;
            }
        }
        if (!improved) break;
        if (abort.check()) return false;
    }
    if (profile) stats.scoreUs += nowUs() - tScore0;

    for (int i = 0; i < pick; ++i) {
        const Candidate& c =
            ws.candidates[static_cast<size_t>(ws.selection[static_cast<size_t>(i)])];
        picks[static_cast<size_t>(i)].nx = c.nx;
        picks[static_cast<size_t>(i)].nz = c.nz;
    }
    out.score = bestLocal;
    out.pickCount = static_cast<int32_t>(pick);
    out.valid = true;
    return true;
}

// ---------------------------------------------------------------- 结果归并

struct Region {
    int64_t score = 0;
    int x = 0;
    int z = 0;
};

struct PositionScore {
    int64_t score = 0;
    SmallRect small;
};

void keepTopRegions(std::vector<Region>& top, size_t limit, int64_t score, int x, int z)
{
    Region r;
    r.score = score;
    r.x = x;
    r.z = z;
    top.push_back(r);
    if (top.size() > limit * 8) {
        std::sort(top.begin(), top.end(), [](const Region& a, const Region& b) {
            if (a.score != b.score) return a.score > b.score;
            if (a.x != b.x) return a.x < b.x;
            return a.z < b.z;
        });
        top.resize(limit);
    }
}

void trimTopRegions(std::vector<Region>& top, size_t limit)
{
    std::sort(top.begin(), top.end(), [](const Region& a, const Region& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.x != b.x) return a.x < b.x;
        return a.z < b.z;
    });
    if (top.size() > limit) top.resize(limit);
}

void keepTopPosition(std::vector<PositionScore>& top, size_t limit, int64_t score,
                     const SmallRect& small)
{
    top.push_back(PositionScore{ score, small });
    if (top.size() > limit * 2) {
        std::sort(top.begin(), top.end(), [](const PositionScore& a, const PositionScore& b) {
            if (a.score != b.score) return a.score > b.score;
            if (a.small.minX != b.small.minX) return a.small.minX < b.small.minX;
            return a.small.minZ < b.small.minZ;
        });
        top.resize(limit);
    }
}

bool sameSmallRect(const SmallRect& a, const SmallRect& b)
{
    return a.minX == b.minX && a.minZ == b.minZ && a.maxX == b.maxX && a.maxZ == b.maxZ;
}

// 方案合并（只在调用线程执行；回调串行）。
class FastMerger {
public:
    FastMerger(const MultiFarmOptions& opts, MultiFarmResult& result, int64_t startMs)
        : opts_(opts), result_(result), startMs_(startMs), lastBestMs_(startMs)
    {
    }

    void progress(double fraction)
    {
        if (!opts_.progress) return;
        MultiFarmProgress mp;
        mp.fraction = fraction;
        mp.bestScore = result_.best.empty() ? 0 : result_.best.front().scoreScaled;
        const int64_t now = nowMs();
        mp.elapsedMs = now - startMs_;
        mp.sinceBestMs = now - lastBestMs_;
        // v3.15.2（sim-upper）：把已采样位置的得分流式统计带给 GUI（与 bestScore 同单位）。
        mp.sampleCount = stats_.sampleCount;
        mp.sampleMean = stats_.mean;
        mp.sampleStddev = stats_.stddev();
        opts_.progress(mp);
    }

    // v3.15.2（sim-upper）：每个有效采样结果在进入最优/同分判定之前统计（含未被接受的样本）。
    void observeSample(int64_t score) { stats_.add(static_cast<double>(score)); }
    const MultiFarmScoreStats& stats() const { return stats_; }

    void offerInitial(const Raster& raster, MultiFarmPlan& plan, const std::vector<Candidate>& cs)
    {
        std::vector<PickedCenter> picks;
        picks.reserve(cs.size());
        for (const Candidate& c : cs) picks.push_back(PickedCenter{ c.nx, c.nz });
        bool newBest = false;
        if (!accept(plan.scoreScaled, picks.data(), static_cast<int>(picks.size()), &newBest))
            return;
        ScoreMap sm;
        buildScoreMap(opts_, raster, cs, sm);
        buildTools(opts_, raster, sm, plan);
        result_.best.push_back(plan);
        if (newBest) notifyBest(result_.best.back());
    }

    void offerSample(const SmallRect& small, int64_t score, const PickedCenter* picks, int count,
                     const Raster& raster)
    {
        bool newBest = false;
        if (!accept(score, picks, count, &newBest)) return;
        std::vector<Candidate> cs;
        cs.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            Candidate c;
            c.nx = picks[i].nx;
            c.nz = picks[i].nz;
            c.cx = c.nx * 8;
            c.cz = c.nz * 8;
            cs.push_back(c);
        }
        ScoreMap sm;
        buildScoreMap(opts_, raster, cs, sm);
        MultiFarmPlan plan = makePlan(small, cs, score);
        buildTools(opts_, raster, sm, plan);
        result_.best.push_back(std::move(plan));
        if (newBest) notifyBest(result_.best.back());
    }

private:
    bool accept(int64_t score, const PickedCenter* picks, int count, bool* newBest)
    {
        *newBest = false;
        if (result_.best.empty()) {
            *newBest = true;
            return true;
        }
        if (score > result_.best.front().scoreScaled) {
            result_.best.clear();
            *newBest = true;
            return true;
        }
        if (score != result_.best.front().scoreScaled) return false;
        for (const MultiFarmPlan& kept : result_.best) {
            if (static_cast<int>(kept.portals.size()) != count) continue;
            bool same = true;
            for (int i = 0; i < count; ++i) {
                if (kept.portals[static_cast<size_t>(i)].netherX != picks[i].nx ||
                    kept.portals[static_cast<size_t>(i)].netherZ != picks[i].nz) {
                    same = false;
                    break;
                }
            }
            if (same) return false;
        }
        return static_cast<int>(result_.best.size()) < kMaxTiePlans;
    }

    void notifyBest(const MultiFarmPlan& p)
    {
        const int64_t now = nowMs();
        lastBestMs_ = now;
        if (opts_.onBest && (lastBestNotifyMs_ == 0 || now - lastBestNotifyMs_ >= 100)) {
            lastBestNotifyMs_ = now;
            opts_.onBest(p, now - startMs_);
        }
    }

    const MultiFarmOptions& opts_;
    MultiFarmResult& result_;
    int64_t startMs_ = 0;
    int64_t lastBestMs_ = 0;
    int64_t lastBestNotifyMs_ = 0;
    MultiFarmScoreStats stats_;   // v3.15.2（sim-upper）：有效采样位置得分流式统计
};

} // namespace

// ---------------------------------------------------------------- 对外：估计

MultiFarmEstimate estimateMultiFarmFastTime(int searchHalf, int scatterHalf, int portalCount)
{
    return estimateMultiFarmFastTime(searchHalf, scatterHalf, portalCount, 0);
}

MultiFarmEstimate estimateMultiFarmFastTime(int searchHalf, int scatterHalf, int portalCount,
                                            int64_t timeBudgetMs)
{
    MultiFarmEstimate e;
    const int planThreads = kEstimateThreads;
    const int64_t budget = timeBudgetMs > 0 ? timeBudgetMs : kFastQualityBudgetMs;
    const FastWorkPlan wp = planFastWork(searchHalf, scatterHalf, portalCount, budget, planThreads);
    if (!wp.ok) return e;
    e.ok = true;
    if (timeBudgetMs > 0 && wp.predictedSamples > 0) {
        // v3.15.2（fast-hours）：预算受限时按「实际执行」预测（主搜索跑满预算、未收敛则加尾段），
        // 而不是按「计划完整工作量」；后者会明显低估预算受限时的实际耗时/样本数。
        e.smallSquareCount = wp.predictedSamples;
        e.seconds = wp.predictedSeconds;
        e.lowSeconds = wp.predictedSeconds * 0.6;
        e.highSeconds = wp.predictedSeconds * 1.8;
    } else {
        e.smallSquareCount = wp.plannedSamples;
        e.seconds = wp.estimatedSeconds;
        e.lowSeconds = wp.estimatedSeconds * 0.5;
        e.highSeconds = wp.estimatedSeconds * 2.5;
    }
    return e;
}

// v3.15.2（fast-hours 审计修复）测试/诊断：快速档统一的首代粗采样步长。
int fastTierFirstStep(int searchHalf, int scatterHalf, int portalCount, int64_t timeBudgetMs)
{
    const int64_t budget = timeBudgetMs > 0 ? timeBudgetMs : kFastQualityBudgetMs;
    const FastWorkPlan wp =
        planFastWork(searchHalf, scatterHalf, portalCount, budget, kEstimateThreads);
    return wp.ok ? wp.step0 : 0;
}

// ---------------------------------------------------------------- 对外：规划入口

MultiFarmResult planMultiFarmFast(const MultiFarmOptions& opts)
{
    const int64_t startMs = nowMs();
    MultiFarmResult result;
    result.error.clear();
    result.cancelled = false;
    result.complete = false;
    // v3.15.5（fast-gpu）：GPU 路径诊断。快速档现在有两条真实 GPU 路径：
    //   1) 全局栅格模式（中等范围）：GPU window_scores 一次算完整张 8 格点阵窗口得分表；
    //   2) 局部栅格模式（全图/超大范围）：GPU 稠密瓦片位图 + 权重回调按瓦片去重。
    // 两条路径都保持与 CPU 逐位一致（整数运算）；不满足条件时如实记录原因并回退 CPU。
    FastGpuRuntime gpuRt;
    gpuRt.requested = opts.gpu != nullptr;
    gpuRt.available = opts.gpu != nullptr && opts.gpu->available();
    gpuRt.strict = opts.gpuRequired;
    result.gpuRequested = gpuRt.requested;
    result.gpuUsed = false;
    result.gpuScoreUsed = false;
    // v3.19.x（strict-biome）：与精确档一致，fast 结果也必须如实报告严格模式标志
    // （此前 fast 只设置了 gpuRt.strict，未回填 result.gpuStrict）。
    result.gpuStrict = opts.gpuRequired;

    auto fail = [&](const char* why) {
        result.ok = false;
        result.error = why ? why : "multi farm planning failed";
        result.elapsedMs = nowMs() - startMs;
        return result;
    };
    // v3.19.0（strict-backend）：严格 GPU 模式的失败出口。error / skip reasons 都写明
    // 「strict GPU mode + 具体阶段/原因」，绝不把 CPU 回退的成功结果伪装成 GPU 成功。
    auto failStrict = [&](const std::string& why) -> MultiFarmResult {
        result.gpuUsed = gpuRt.bitmapUsed;
        result.gpuScoreUsed = gpuRt.scoreUsed;
        result.gpuBitmapCells = gpuRt.bitmapCells;
        result.gpuScoreCandidates = gpuRt.scoreUsed ? gpuRt.scoreCandidates : 0;
        result.gpuWeightUsed = gpuRt.weightUsed;
        result.gpuWeightCells = gpuRt.weightCells;
        result.gpuFastEvalUsed = gpuRt.fastEvalUsed;
        result.gpuFastEvalPositions = gpuRt.fastEvalPositions;
        result.gpuFastEvalUs = gpuRt.fastEvalUs;
        result.gpuFastEvalSkipReason = gpuRt.fastEvalSkipReason;
        if (!gpuRt.bitmapUsed && gpuRt.bitmapSkipReason.empty())
            gpuRt.bitmapSkipReason = "strict GPU mode: " + why;
        if (!gpuRt.scoreUsed && gpuRt.scoreSkipReason.empty())
            gpuRt.scoreSkipReason = "strict GPU mode: " + why;
        if (!gpuRt.weightUsed && gpuRt.weightSkipReason.empty())
            gpuRt.weightSkipReason = "strict GPU mode: " + why;
        result.gpuBitmapSkipReason = gpuRt.bitmapSkipReason;
        result.gpuScoreSkipReason = gpuRt.scoreSkipReason;
        result.gpuWeightSkipReason = gpuRt.weightSkipReason;
        // 失败的计划不返回任何部分结果（调用方以 ok=false + error 判定；不伪装成功）。
        result.best.clear();
        result.complete = false;
        result.cancelled = false;
        return fail(("strict GPU mode: " + why).c_str());
    };

    if (opts.version != Version::Java) return fail("multi farm is Java-only");
    // v3.15.5：AFK 最小玩家数覆盖锁定 Java 1.18+ 几何；更早版本直接拒绝（不消耗预算）。
    if (opts.javaVersionId >= 0 && !isJavaVersion118OrLater(opts.javaVersionId))
        return fail("multi farm requires Java 1.18+ (selected map version is too old)");
    // v3.19.0（strict-backend）：gpuRequired 必须由调用方（GUI 自检通过后）注入可用 GPU；
    // 没有 GPU / GPU 不可用 / 非真实 GPU 设备都在触碰任何计算前失败（不退回 CPU）。
    if (opts.gpuRequired) {
        if (!opts.gpu)
            return failStrict("gpuRequired set but no GPU backend was provided");
        if (!gpuRt.available)
            return failStrict("GPU backend unavailable after self-check");
        if (!opts.gpu->isGpuDevice())
            return failStrict("GPU backend is not a hardware GPU device");
    }
    if (!opts.isSlimeChunk || !opts.chunkWeight) return fail("missing callbacks");
    if (opts.searchHalf <= 0 || opts.scatterHalf <= 0 || opts.scatterHalf > opts.searchHalf)
        return fail("invalid square sizes");
    if (opts.portalCount <= 0) return fail("invalid portal count");
    const int freeHalf = opts.searchHalf - opts.scatterHalf;
    {
        // v3.15.2（审计修复）：lattice² 在大 scatterHalf 下超过 32 位（有符号溢出 UB），
        // 会让合法输入被误判为「too many portal points」；点阵总数按 64 位计算。
        const int64_t lattice = (2 * static_cast<int64_t>(opts.scatterHalf)) / 8 + 1;
        if (static_cast<int64_t>(opts.portalCount) > lattice * lattice)
            return fail("too many portal points");
    }
    {
        // 防御：极端 scatter 会让单个局部栅格大到不可控（旧实现同样会 OOM），快速档明确报错。
        const double dim = (2.0 * opts.scatterHalf + 2.0 * kWindowHalf) / kChunk + 3.0;
        if (dim * dim > 4000000.0) return fail("scatter too large for fast tier");
    }

    const bool profile = std::getenv("SLIME_MULTI_PROFILE") != nullptr;
    const int resolvedThreads = resolveFastThreads(opts);
    int threads = resolvedThreads;
    // 每线程 workspace 内存估算：极端 scatter 下限制线程数，避免内存放大。
    {
        const int64_t rasterChunks = (2LL * opts.scatterHalf + 2LL * kWindowHalf) / kChunk + 3;
        const int64_t perWorkerBytes =
            rasterChunks * rasterChunks * static_cast<int64_t>(sizeof(uint8_t) + sizeof(int64_t)) +
            512 * 1024;
        const int64_t cap = 256LL * 1024 * 1024;
        if (perWorkerBytes * static_cast<int64_t>(threads) > cap) {
            threads = static_cast<int>((std::max)(int64_t(1), cap / perWorkerBytes));
        }
    }

    const std::array<std::vector<MaskTemplate>, 4> templates = buildMaskTemplates();
    FastMerger merger(opts, result, startMs);
    const int pickAlloc = (std::min)(opts.portalCount, kMaxCandidates);

    FastAbort abortState;
    abortState.opts = &opts;
    if (opts.timeBudgetMs > 0) {
        abortState.deadlineMs = startMs + opts.timeBudgetMs;
        // 主搜索（粗采样阶梯 + 细化）先用预算的 ~85%，预留尾段做「最优区域局部铺开」。
        // 尾段对超大范围的小预算尤其重要：它把剩余预算花在最有希望的区域上。
        const int64_t reserveMs =
            (std::max)(int64_t(20), (std::min)(int64_t(1800000), opts.timeBudgetMs * 12 / 100));
        abortState.mainDeadlineMs = startMs + (std::max)(int64_t(1), opts.timeBudgetMs - reserveMs);
    }

    bool cancelledByUser = false;
    bool outOfTime = false;
    bool converged = false;
    bool anySmall = false;
    int64_t processed = 0;
    int gensRun = 0;
    int refineLevels = 0;
    int polishRounds = 0;
    int64_t rasterBuildUs = 0;
    int64_t globalBuildUs = 0;
    int64_t batchWallUs = 0;
    int64_t evalWallUs = 0;
    int64_t mergeUs = 0;
    int64_t lastProgressMs = startMs;
    double lastProgressFraction = 0.0;

    // ---------------------------------------------------------------- 0) 初始可行解
    // 中心小方形（按到中心距离取最近的 K 个点阵候选）。任何取消/超时路径都至少返回它。
    {
        const SmallRect small{ opts.centerX - opts.scatterHalf, opts.centerZ - opts.scatterHalf,
                               opts.centerX + opts.scatterHalf, opts.centerZ + opts.scatterHalf };
        RasterStorage storage;
        RasterStorage gpuStorage;
        if (gpuRt.strict) {
            // v3.19.0（strict-backend）：初始解的局部栅格位图也必须来自 GPU（单点 GPU 瓦片），
            // 不调用 CPU isSlimeChunk。初始解不做取消/超时检查（与 CPU 初始解一致：任何
            // 取消/超时路径仍应至少返回中心可行解）；GPU 失败则整个计划失败。
            FastAbort initAbort;
            initAbort.opts = &opts;
            initAbort.ignoreAbort = true;
            GpuTileRaster initTile;
            std::string tileErr;
            const GpuTileBuildStatus st =
                buildGpuSingleTile(opts, small, initAbort, gpuRt, initTile, &tileErr);
            if (st != GpuTileBuildStatus::Ok) {
                return failStrict(fastTileFailureText("initial solution GPU bitmap failed: ", tileErr));
            }
            gpuStorage.buildFromTile(opts, small, initTile);
        } else {
            storage.build(opts, small);
        }
        const Raster raster = gpuRt.strict ? gpuStorage.view(&opts) : storage.view(&opts);
        int nMinX = 0, nMaxX = 0, nMinZ = 0, nMaxZ = 0;
        if (candidateBounds(small, nMinX, nMaxX, nMinZ, nMaxZ)) {
            // v3.15.2：初始解只需「小方形内离中心最近的 K 个点阵中心」，用有界窗口生成，
            // 避免 scatter 很大时物化整个候选点阵（旧实现此处可能分配数 GB）。
            const double kNeeded = 2.0 * static_cast<double>(opts.portalCount);
            int windowR = static_cast<int>(std::ceil(std::sqrt(kNeeded))) + 1;
            if (windowR < 1) windowR = 1;
            const int nxc = static_cast<int>(std::llround(static_cast<double>(opts.centerX) / 8.0));
            const int nzc = static_cast<int>(std::llround(static_cast<double>(opts.centerZ) / 8.0));
            int wx0 = (std::max)(nMinX, nxc - windowR);
            int wx1 = (std::min)(nMaxX, nxc + windowR);
            int wz0 = (std::max)(nMinZ, nzc - windowR);
            int wz1 = (std::min)(nMaxZ, nzc + windowR);
            if (wx1 < wx0) {
                wx0 = nMinX;
                wx1 = nMaxX;
            }
            if (wz1 < wz0) {
                wz0 = nMinZ;
                wz1 = nMaxZ;
            }
            std::vector<Candidate> cs;
            cs.reserve(static_cast<size_t>(wx1 - wx0 + 1) * static_cast<size_t>(wz1 - wz0 + 1));
            for (int nz = wz0; nz <= wz1; ++nz) {
                for (int nx = wx0; nx <= wx1; ++nx) {
                    Candidate c;
                    c.nx = nx;
                    c.nz = nz;
                    c.cx = nx * 8;
                    c.cz = nz * 8;
                    cs.push_back(c);
                }
            }
            if (static_cast<int>(cs.size()) >= opts.portalCount) {
                std::sort(cs.begin(), cs.end(), [&](const Candidate& a, const Candidate& b) {
                    const int64_t da = static_cast<int64_t>(a.cx - opts.centerX) *
                                           (a.cx - opts.centerX) +
                                       static_cast<int64_t>(a.cz - opts.centerZ) *
                                           (a.cz - opts.centerZ);
                    const int64_t db = static_cast<int64_t>(b.cx - opts.centerX) *
                                           (b.cx - opts.centerX) +
                                       static_cast<int64_t>(b.cz - opts.centerZ) *
                                           (b.cz - opts.centerZ);
                    if (da != db) return da < db;
                    if (a.nz != b.nz) return a.nz < b.nz;
                    return a.nx < b.nx;
                });
                cs.resize(static_cast<size_t>(opts.portalCount));
                ScoreMap sm;
                buildScoreMap(opts, raster, cs, sm);
                MultiFarmPlan initial = makePlan(small, cs, sm.score);
                merger.offerInitial(raster, initial, cs);
                merger.progress(0.01);
            }
        }
    }

    // ---------------------------------------------------------------- 1) 预算工作规划
    const FastWorkPlan wp =
        planFastWork(opts.searchHalf, opts.scatterHalf, opts.portalCount, opts.timeBudgetMs, threads);
    if (!wp.ok) return fail("fast planner: invalid work plan");
    const int64_t candTotal = totalCandidateLattice(opts.scatterHalf);
    int64_t progressDenom = (std::max)(wp.progressDenominator, int64_t(1));

    // ---------------------------------------------------------------- 1.5) GPU 路径规划
    // GPU 窗口得分表候选范围（8 格点阵；与候选中心定义一致）。
    const int scoreNxMin = ceilDiv(static_cast<int64_t>(opts.centerX) - opts.searchHalf, 8);
    const int scoreNxMax = floorDiv(static_cast<int64_t>(opts.centerX) + opts.searchHalf, 8);
    const int scoreNzMin = ceilDiv(static_cast<int64_t>(opts.centerZ) - opts.searchHalf, 8);
    const int scoreNzMax = floorDiv(static_cast<int64_t>(opts.centerZ) + opts.searchHalf, 8);
    const int64_t scoreNxCount = (scoreNxMax >= scoreNxMin) ? scoreNxMax - scoreNxMin + 1 : 0;
    const int64_t scoreNzCount = (scoreNzMax >= scoreNzMin) ? scoreNzMax - scoreNzMin + 1 : 0;
    const int64_t scoreCandidateCount = scoreNxCount * scoreNzCount;

    bool globalGpuBitmapWanted = false;
    bool globalGpuTableWanted = false;
    if (gpuRt.requested && !gpuRt.available) {
        gpuRt.bitmapSkipReason = "GPU requested but unavailable";
        gpuRt.scoreSkipReason = "GPU requested but unavailable";
    } else if (gpuRt.available) {
        if (wp.useGlobal) {
            globalGpuBitmapWanted = true;
            if (gpuRt.strict) {
                // v3.19.0（strict-backend）：严格模式不因整表候选上限/VRAM 估算改走 CPU；
                // 得分表由 GPU 分块 window_scores 构建（见下）。空候选范围属非法输入。
                if (scoreCandidateCount <= 0) return failStrict("no window-score candidates");
                globalGpuTableWanted = true;
            } else {
                if (scoreCandidateCount <= 0) {
                    gpuRt.scoreSkipReason = "no window-score candidates";
                } else {
                    const int64_t tableLimit =
                        fastGpuScoreTableCandidateLimit(opts.gpu->globalMemBytes(), wp.gridCells);
                    // v3.16.x: GPU enabled => no CPU fallback based on estimated build time.
                    if (scoreCandidateCount > tableLimit) {
                        gpuRt.scoreSkipReason =
                            "window-score candidates " + std::to_string(scoreCandidateCount) +
                            " exceed fast-tier GPU table limit " + std::to_string(tableLimit);
                    } else {
                        globalGpuTableWanted = true;
                    }
                }
            }
        }
    }

    // ---------------------------------------------------------------- 2) 全局栅格（可选）
    GlobalGrid grid;
    bool useGlobal = false;
    FastGlobalGridGpu gridGpu;
    gridGpu.wantBitmap = globalGpuBitmapWanted;
    gridGpu.wantWeights = globalGpuTableWanted;
    if (wp.useGlobal && !cancelled(opts)) {
        const int64_t t0 = nowUs();
        std::string globalErr;
        const bool built =
            buildGlobalGrid(opts, abortState, grid, &gridGpu, gpuRt.strict, &globalErr);
        globalBuildUs = nowUs() - t0;
        if (gridGpu.bitmapUsed) gpuRt.noteBitmapUsed(static_cast<int64_t>(grid.w) * grid.h);
        if (gridGpu.weightUsed) {
            gpuRt.weightUsed = true;
            gpuRt.weightCells += gridGpu.weightCells;
        }
        if (built) {
            useGlobal = true;
        } else {
            const bool cancelledSeen = abortState.cancelSeen.load(std::memory_order_relaxed);
            const bool timedSeen = abortState.timeSeen.load(std::memory_order_relaxed);
            if (cancelledSeen) cancelledByUser = true;
            if (timedSeen) outOfTime = true;
            // 注意：buildGlobalGrid 在取消/预算（含 mainDeadline 软截止）中止时返回 false
            // 且 globalErr 为空；那属于快速档「预算到点返回当前解」语义，不是 GPU 失败。
            // 只有明确 GPU 阶段错误（globalErr 非空）才硬失败。这样不会把主阶段软截止误判成
            // 严格 GPU 失败，也不会因此改走 CPU（中止后主搜索不再执行）。
            if (gpuRt.strict && !globalErr.empty()) {
                if (globalErr.rfind("biome-weight: ", 0) == 0) {
                    const std::string wmsg = globalErr.substr(std::strlen("biome-weight: "));
                    gpuRt.weightSkipReason = "strict GPU mode: " + wmsg;
                    return failStrict("biome-weight failed: " + wmsg);
                }
                // v3.19.0（strict-backend）：全局 GPU 位图是必需阶段；失败即计划失败，
                // 不改走 CPU isSlimeChunk 位图。取消/超时仍按快速档语义返回当前已知解。
                if (gpuRt.bitmapSkipReason.empty()) gpuRt.bitmapSkipReason = globalErr;
                return failStrict("GPU bitmap prefetch failed: " + globalErr);
            }
        }
    }
    if (gpuRt.requested && gpuRt.available && !gridGpu.bitmapErr.empty() && !gridGpu.bitmapUsed)
        gpuRt.bitmapSkipReason = gridGpu.bitmapErr;

    // GPU 窗口得分表（全局栅格模式）：一次同步调用算完整张 8 格点阵窗口得分。
    std::vector<int64_t> gpuScoreTableStorage;
    FastGpuScoreTable gpuScoreTable;
    if (useGlobal && globalGpuTableWanted && opts.gpu) {
        const size_t expect = static_cast<size_t>(scoreCandidateCount);
        const int wpr = (grid.w + 63) / 64;
        const bool paramsOk =
            gridGpu.words.size() >= static_cast<size_t>(wpr) * static_cast<size_t>(grid.h) &&
            gridGpu.weights.size() == static_cast<size_t>(grid.w) * static_cast<size_t>(grid.h);
        if (!paramsOk) {
            gpuRt.scoreSkipReason = "GPU score-table input buffers unavailable";
            if (gpuRt.strict)
                return failStrict("GPU score-table input buffers unavailable");
        } else if (gpuRt.strict) {
            // v3.19.0（strict-backend）：严格模式按块调用 window_scores（不再受 64MB 整表
            // 上限 / 显存估算限制而切 CPU；无论多大范围都保留 GPU 评分，慢是允许的）。
            GpuScoreSource src;
            src.minCX = grid.minCX;
            src.minCZ = grid.minCZ;
            src.w = grid.w;
            src.h = grid.h;
            src.words = gridGpu.words.data();
            src.weights = gridGpu.weights.data();
            std::string scoreErr;
            const GpuScoreBuildStatus sst = buildGpuScoreTableStrict(
                opts, src, scoreNxMin, scoreNxMax, scoreNzMin, scoreNzMax,
                multifarm_gpu_limits::kStrictGpuScoreChunkCandidates, abortState, gpuRt,
                gpuScoreTableStorage, &scoreErr);
            if (sst == GpuScoreBuildStatus::Aborted) {
                if (abortState.cancelSeen.load(std::memory_order_relaxed)) cancelledByUser = true;
                if (abortState.timeSeen.load(std::memory_order_relaxed)) outOfTime = true;
                gpuRt.scoreSkipReason =
                    "strict GPU mode: run ended before GPU window-score table completed";
            } else if (sst != GpuScoreBuildStatus::Ok) {
                if (!scoreErr.empty()) gpuRt.scoreSkipReason = scoreErr;
                return failStrict("GPU window-score table failed: " +
                                  (scoreErr.empty() ? std::string("unknown GPU error") : scoreErr));
            } else {
                gpuRt.scoreUsed = true;
                gpuRt.scoreCandidates = scoreCandidateCount;
                gpuScoreTable.nxMin = scoreNxMin;
                gpuScoreTable.nxMax = scoreNxMax;
                gpuScoreTable.nzMin = scoreNzMin;
                gpuScoreTable.nzMax = scoreNzMax;
                gpuScoreTable.scores = &gpuScoreTableStorage;
            }
        } else {
            WindowScoreParams wsp;
            wsp.regionMinCX = grid.minCX;
            wsp.regionMinCZ = grid.minCZ;
            wsp.regionW = grid.w;
            wsp.regionH = grid.h;
            wsp.wpr = wpr;
            wsp.slimeWords = gridGpu.words.data();
            wsp.chunkWeights = gridGpu.weights.data();
            wsp.nxMin = scoreNxMin;
            wsp.nxMax = scoreNxMax;
            wsp.nzMin = scoreNzMin;
            wsp.nzMax = scoreNzMax;
            wsp.windowHalf = kWindowHalf;
            std::string scoreErr;
            const int64_t t0 = nowUs();
            const bool ok = opts.gpu->windowScores(wsp, gpuScoreTableStorage, &scoreErr);
            gpuRt.scoreBuildUs = nowUs() - t0;
            gpuRt.gpuWaitUs += gpuRt.scoreBuildUs;
            if (ok && gpuScoreTableStorage.size() == expect) {
                gpuRt.scoreUsed = true;
                gpuRt.scoreCandidates = scoreCandidateCount;
                gpuScoreTable.nxMin = scoreNxMin;
                gpuScoreTable.nxMax = scoreNxMax;
                gpuScoreTable.nzMin = scoreNzMin;
                gpuScoreTable.nzMax = scoreNzMax;
                gpuScoreTable.scores = &gpuScoreTableStorage;
            } else if (ok) {
                gpuRt.scoreSkipReason = "GPU window scores size mismatch (" +
                                        std::to_string(gpuScoreTableStorage.size()) + " != " +
                                        std::to_string(expect) + ")";
                gpuScoreTableStorage.clear();
            } else {
                gpuRt.scoreSkipReason = "GPU window scoring failed" +
                                        (scoreErr.empty() ? std::string() : ": " + scoreErr);
            }
        }
    }
    // v3.19.x（strict-fast-eval）：严格全局模式：用 GPU 生成的权重网格（已按 slime 清零）
    // 构建一次 8 方块子格加权前缀和（所有位置共享），供 GPU 候选池/局域交换/并集评分内核使用。
    // 前缀是权重网格的确定性数据准备（O(cells)），不是搜索判定；候选/交换/并集均在 GPU。
    std::vector<int64_t> fastEvalSharedPrefix;
    bool fastEvalGlobalReady = false;
    if (gpuRt.strict && useGlobal) {
        if (gpuRt.scoreUsed && gpuRt.weightUsed && grid.w > 0 && grid.h > 0 &&
            gridGpu.weights.size() == static_cast<size_t>(grid.w) * static_cast<size_t>(grid.h)) {
            buildFastEvalSubcellPrefix(gridGpu.weights.data(), grid.w, grid.h,
                                       fastEvalSharedPrefix);
            fastEvalGlobalReady = true;
        } else {
            return failStrict("fast GPU evaluation prefix unavailable (missing GPU weights)");
        }
    }
    // 表已算完：释放 GPU 评分输入权重数组（不参与后续任何计算）。
    std::vector<int64_t>().swap(gridGpu.weights);
    std::vector<uint64_t>().swap(gridGpu.words);
    const FastGpuScoreTable* gpuScoreTablePtr = gpuRt.scoreUsed ? &gpuScoreTable : nullptr;
    // 局部栅格模式（全图/超大范围）：搜索期把同批重叠位置聚成 GPU 稠密瓦片。
    const bool denseTileEnabled = gpuRt.requested && gpuRt.available && !useGlobal;
    // v3.19.x（strict-fast-local-wire）：严格局部（全图）模式 GPU fast-eval 的静态门限。
    // 有效位置的 pick=portalCount、poolN<=max(pick+8,pick*4)；pick<=8 时 poolN<=32，故按
    // portalCount<=8 预判（批内仍逐位校验 pick/poolN）；K>8 保持既有 CPU evaluateFastPosition。
    const bool gpuLocalEvalWanted =
        gpuRt.strict && opts.gpu != nullptr && opts.portalCount <= kFastEvalMaxPick;
    static const GlobalGrid kEmptyGrid{};
    const Raster globalRaster = useGlobal ? grid.view(&opts) : kEmptyGrid.view(&opts);

    auto progressCadence = [&]() {
        if (!opts.progress) return;
        const int64_t now = nowMs();
        if (now - lastProgressMs < 50) return;
        lastProgressMs = now;
        const double denom = static_cast<double>((std::max)(progressDenom, processed + 1));
        double fraction = (std::min)(0.99, static_cast<double>(processed) / denom);
        if (fraction < lastProgressFraction) fraction = lastProgressFraction;
        if (fraction < 0.01 && processed > 0) fraction = 0.01;
        lastProgressFraction = fraction;
        merger.progress(fraction);
    };

    // 批大小：按「单批墙钟 ≈ 预算/10（4~32ms）」和内存上限决定，保证预算/取消响应。
    int batchTarget = 1;
    {
        const double wallUs = (std::max)(1.0, wp.perPositionWallUs);
        const int64_t batchTimeUs =
            opts.timeBudgetMs > 0
                ? (std::max)(int64_t(4000),
                             (std::min)(int64_t(32000), opts.timeBudgetMs * 1000 / 10))
                : int64_t(32000);
        int byTime = static_cast<int>(static_cast<double>(batchTimeUs) / wallUs);
        if (byTime < 8) byTime = 8;
        if (byTime > static_cast<int>(kMaxBatchSamples)) byTime = static_cast<int>(kMaxBatchSamples);
        batchTarget = byTime;
        if (!useGlobal) {
            // 局部栅格批次内存上限：slime 1B/格 + 前缀和 8B/格（按最坏维度估计）。
            const double dim = (2.0 * opts.scatterHalf + 2.0 * kWindowHalf) / kChunk + 3.0;
            const double prefixCells = (dim + 1.0) * (dim + 1.0);
            const int64_t bytesPerRaster =
                static_cast<int64_t>(dim * dim + prefixCells * static_cast<double>(sizeof(int64_t))) +
                256;
            if (bytesPerRaster > 0) {
                const int64_t memCap = kMaxBatchRasterBytes / bytesPerRaster;
                if (memCap < byTime) batchTarget = static_cast<int>((std::max)(int64_t(1), memCap));
            }
        }
        const int64_t picksCap = kMaxPicksPerBatch / (std::max)(1, pickAlloc);
        if (picksCap < batchTarget) batchTarget = static_cast<int>((std::max)(int64_t(1), picksCap));
        if (batchTarget < 1) batchTarget = 1;
    }

    std::vector<FastWorkspace> workspaces(static_cast<size_t>(threads));
    std::vector<WorkerStats> workerStats(static_cast<size_t>(threads));
    std::vector<FastResult> results;
    std::vector<PickedCenter> picks;
    std::vector<RasterStorage> storages;
    std::vector<PositionScore> topPositions;
    // v3.15.5（fast-gpu）：局部模式稠密瓦片复用的临时缓冲（每簇重建，容量复用）。
    GpuTileRaster gpuTileScratch;
    std::vector<std::pair<int, int>> denseClusters;
    // v3.19.0（strict-backend）：严格局部模式的逐位置 GPU 窗口得分表（数据 + 视图）。
    std::vector<FastGpuScoreTable> localScoreTables;
    std::vector<std::vector<int64_t>> localScoreData;

    // 处理一批位置：串行构造局部栅格（回调只在调用线程）→ 并行纯计算 → 顺序归并。
    auto runPositions = [&](const std::vector<SmallRect>& tasks, int candidateCap,
                            std::vector<Region>* topOut) -> bool {
        const int total = static_cast<int>(tasks.size());
        for (int base = 0; base < total; base += batchTarget) {
            if (abortState.check()) return false;
            const int cnt = (std::min)(batchTarget, total - base);
            const int64_t tPlan0 = profile ? nowUs() : 0;
            if (useGlobal) {
                results.assign(static_cast<size_t>(cnt), FastResult{});
                picks.resize(static_cast<size_t>(cnt) * static_cast<size_t>(pickAlloc));
                const int64_t tEval0 = profile ? nowUs() : 0;
                bool gpuEvaluated = false;
                if (gpuRt.strict && fastEvalGlobalReady && opts.gpu &&
                    !abortState.stop.load(std::memory_order_relaxed)) {
                    // v3.19.x（strict-fast-eval）：整批 GPU 评估（候选池 top-poolN + 2 轮局域交换
                    // + 并集评分）。采样顺序/步长/pick/poolN 与 CPU evaluateFastPosition 完全相同；
                    // 任一位置 pick/poolN 超出内核约束（K>8 等）则本批沿用既有 CPU eval。
                    std::vector<FastEvalMeta> metas(static_cast<size_t>(cnt));
                    bool eligible = true;
                    for (int i = 0; i < cnt; ++i) {
                        const FastEvalGeom g = fastEvalGeom(tasks[static_cast<size_t>(base + i)],
                                                             opts.portalCount, candidateCap);
                        FastEvalMeta& m = metas[static_cast<size_t>(i)];
                        m = FastEvalMeta{};
                        if (!g.valid) {
                            m.pick = 0;
                            m.stride = 1;
                            continue;
                        }
                        if (g.pick > kFastEvalMaxPick || g.poolN > kFastEvalMaxPool) {
                            eligible = false;
                            break;
                        }
                        m.nMinX = g.nMinX;
                        m.nMaxX = g.nMaxX;
                        m.nMinZ = g.nMinZ;
                        m.nMaxZ = g.nMaxZ;
                        m.stride = g.stride;
                        m.pick = g.pick;
                        m.poolN = g.poolN;
                        m.scoreOff = 0;
                        m.scoreNxMin = scoreNxMin;
                        m.scoreNzMin = scoreNzMin;
                        m.scoreNxCount = static_cast<int>(gpuScoreTable.nxMax - gpuScoreTable.nxMin + 1);
                        m.prefOff = 0;
                        m.prefBaseX = 2 * grid.minCX;
                        m.prefBaseZ = 2 * grid.minCZ;
                        m.prefW = 2 * grid.w;
                        m.prefH = 2 * grid.h;
                    }
                    if (eligible) {
                        FastEvalRequest req;
                        req.meta = metas.data();
                        req.positionCount = cnt;
                        req.pickStride = pickAlloc;
                        req.scores = gpuScoreTableStorage.data();
                        req.scoreCount = static_cast<int64_t>(gpuScoreTableStorage.size());
                        req.prefix = fastEvalSharedPrefix.data();
                        req.prefixCount = static_cast<int64_t>(fastEvalSharedPrefix.size());
                        req.sharedPrefix = true;
                        std::vector<int64_t> outScores;
                        std::vector<int32_t> outPicks;
                        std::vector<int32_t> outValid;
                        std::string evalErr;
                        const int64_t tGpu0 = nowUs();
                        const bool okEval =
                            opts.gpu->fastEvalPositions(req, outScores, outPicks, outValid, &evalErr);
                        const int64_t evalUs = nowUs() - tGpu0;
                        gpuRt.fastEvalUs += evalUs;
                        gpuRt.gpuWaitUs += evalUs;
                        ++gpuRt.fastEvalCalls;
                        if (!okEval || outScores.size() != static_cast<size_t>(cnt) ||
                            outValid.size() != static_cast<size_t>(cnt) ||
                            outPicks.size() != static_cast<size_t>(cnt) *
                                                   static_cast<size_t>(pickAlloc) * 2) {
                            abortState.fail(
                                "fast GPU evaluation failed: " +
                                (okEval ? std::string("output size mismatch")
                                        : (evalErr.empty() ? std::string("unknown GPU error")
                                                           : evalErr)));
                            return false;
                        }
                        gpuRt.fastEvalUsed = true;
                        gpuRt.fastEvalPositions += cnt;
                        for (int i = 0; i < cnt; ++i) {
                            const size_t at = static_cast<size_t>(i);
                            results[at] = FastResult{};
                            results[at].small = tasks[static_cast<size_t>(base + i)];
                            if (!outValid[at]) continue;
                            const FastEvalGeom g = fastEvalGeom(
                                results[at].small, opts.portalCount, candidateCap);
                            results[at].valid = true;
                            results[at].score = outScores[at];
                            results[at].pickCount = static_cast<int32_t>(g.pick);
                            PickedCenter* dst =
                                picks.data() + at * static_cast<size_t>(pickAlloc);
                            for (int j = 0; j < g.pick; ++j) {
                                const size_t po = (at * static_cast<size_t>(pickAlloc) +
                                                   static_cast<size_t>(j)) * 2;
                                dst[j].nx = outPicks[po];
                                dst[j].nz = outPicks[po + 1];
                            }
                        }
                        gpuEvaluated = true;
                    } else {
                        gpuRt.fastEvalSkipReason =
                            "portalCount/poolN exceed GPU fast-eval limits (K<=8, poolN<=32)";
                    }
                }
                if (gpuEvaluated) {
                    if (profile) evalWallUs += nowUs() - tEval0;
                } else {
                gpuRt.fastEvalCpuPositions += cnt;
#ifdef _OPENMP
#pragma omp parallel for schedule(dynamic, 1) num_threads(threads)
#endif
                for (int i = 0; i < cnt; ++i) {
                    if (abortState.stop.load(std::memory_order_relaxed)) continue;
                    int slot = 0;
#ifdef _OPENMP
                    slot = omp_get_thread_num();
#endif
                    if (slot >= threads) slot = 0;
                    evaluateFastPosition(opts, templates, globalRaster, gpuScoreTablePtr, abortState,
                                         profile, gpuRt.strict, tasks[static_cast<size_t>(base + i)],
                                         workspaces[static_cast<size_t>(slot)],
                                         results[static_cast<size_t>(i)],
                                         picks.data() + static_cast<size_t>(i) *
                                                            static_cast<size_t>(pickAlloc),
                                         workerStats[static_cast<size_t>(slot)], candidateCap);
                }
                if (profile) evalWallUs += nowUs() - tEval0;
                }
            } else {
                const int64_t tBuild0 = profile ? nowUs() : 0;
                storages.resize(static_cast<size_t>(cnt));
                // v3.19.x（strict-fast-local-wire）：严格局部 K<=8 批次保留逐位置权重网格
                // （GPU fast-eval 前馈；其余路径 keepWeight=false 不占额外内存）。
                for (int i = 0; i < cnt; ++i)
                    storages[static_cast<size_t>(i)].keepWeight = gpuLocalEvalWanted;
                if (gpuRt.strict) {
                    // v3.19.0（strict-backend）：局部（全图/超大范围）严格 GPU 路径。
                    // 所有位置的位图必须来自 GPU：先按空间重叠贪心分簇用密集瓦片复用，
                    // 不满足密集成簇收益/上限的剩余位置逐个用单点 GPU 瓦片（仍为 GPU，
                    // 不再回退 CPU isSlimeChunk / RasterStorage::build）。
                    // 所有候选窗口得分由 GPU window_scores 逐位置计算（分块），
                    // 不再回退 CPU 前缀和 singleWindowScore。
                    localScoreTables.assign(static_cast<size_t>(cnt), FastGpuScoreTable{});
                    localScoreData.assign(static_cast<size_t>(cnt), std::vector<int64_t>{});
                    auto buildPositionOnGpu = [&](int i) -> bool {
                        std::string tileErr;
                        const GpuTileBuildStatus st =
                            buildGpuSingleTile(opts, tasks[static_cast<size_t>(base + i)],
                                               abortState, gpuRt, gpuTileScratch, &tileErr);
                        if (st == GpuTileBuildStatus::Aborted) return false;
                        if (st != GpuTileBuildStatus::Ok) {
                            abortState.fail(fastTileFailureText(
                                "local position GPU bitmap failed: ", tileErr));
                            return false;
                        }
                        storages[static_cast<size_t>(i)].buildFromTile(
                            opts, tasks[static_cast<size_t>(base + i)], gpuTileScratch);
                        std::string scoreErr;
                        const GpuScoreBuildStatus sst = buildGpuPositionScoreTableStrict(
                            opts, tasks[static_cast<size_t>(base + i)], gpuTileScratch, abortState,
                            gpuRt, multifarm_gpu_limits::kStrictGpuScoreChunkCandidates,
                            localScoreData[static_cast<size_t>(i)],
                            localScoreTables[static_cast<size_t>(i)], &scoreErr);
                        if (sst == GpuScoreBuildStatus::Aborted) return false;
                        if (sst != GpuScoreBuildStatus::Ok) {
                            abortState.fail("local position GPU window scoring failed: " +
                                            (scoreErr.empty() ? std::string("unknown GPU error")
                                                              : scoreErr));
                            return false;
                        }
                        return true;
                    };
                    int idx = 0;
                    if (cnt >= 2) {
                        clusterDenseTileTasks(tasks.data() + base, cnt, denseClusters);
                        for (const auto& cluster : denseClusters) {
                            while (idx < cluster.first) {
                                if ((idx % kRasterAbortCheck) == 0 && abortState.check()) return false;
                                if (!buildPositionOnGpu(idx)) return false;
                                ++idx;
                            }
                            std::string tileErr;
                            const GpuTileBuildStatus status = buildGpuDenseTile(
                                opts, tasks.data() + base, cluster.first, cluster.second, abortState,
                                gpuRt, gpuTileScratch, &tileErr);
                            if (status == GpuTileBuildStatus::Ok) {
                                for (int j = cluster.first; j < cluster.second; ++j) {
                                    if ((j % kRasterAbortCheck) == 0 && abortState.check())
                                        return false;
                                    storages[static_cast<size_t>(j)].buildFromTile(
                                        opts, tasks[static_cast<size_t>(base + j)], gpuTileScratch);
                                }
                                for (int j = cluster.first; j < cluster.second; ++j) {
                                    if ((j % kRasterAbortCheck) == 0 && abortState.check())
                                        return false;
                                    std::string scoreErr;
                                    const GpuScoreBuildStatus sst =
                                        buildGpuPositionScoreTableStrict(
                                            opts, tasks[static_cast<size_t>(base + j)], gpuTileScratch,
                                            abortState, gpuRt,
                                            multifarm_gpu_limits::kStrictGpuScoreChunkCandidates,
                                            localScoreData[static_cast<size_t>(j)],
                                            localScoreTables[static_cast<size_t>(j)], &scoreErr);
                                    if (sst == GpuScoreBuildStatus::Aborted) return false;
                                    if (sst != GpuScoreBuildStatus::Ok) {
                                        abortState.fail(
                                            "local position GPU window scoring failed: " +
                                            (scoreErr.empty()
                                                 ? std::string("unknown GPU error")
                                                 : scoreErr));
                                        return false;
                                    }
                                }
                                idx = cluster.second;
                            } else if (status == GpuTileBuildStatus::Aborted) {
                                return false;
                            } else if (status == GpuTileBuildStatus::Failed) {
                                // v3.19.0：严格模式不接受「瓦片失败后改走 CPU」的静默回退。
                                abortState.fail(fastTileFailureText(
                                    "dense GPU tile bitmap failed: ", tileErr));
                                return false;
                            } else {
                                // NotApplicable（与分簇门槛不一致的防御分支）：仍逐个用 GPU 位图。
                                while (idx < cluster.second) {
                                    if (!buildPositionOnGpu(idx)) return false;
                                    ++idx;
                                }
                            }
                        }
                    }
                    while (idx < cnt) {
                        if (abortState.stop.load(std::memory_order_relaxed)) return false;
                        if ((idx % kRasterAbortCheck) == 0 && abortState.check()) return false;
                        if (!buildPositionOnGpu(idx)) return false;
                        ++idx;
                    }
                } else if (denseTileEnabled && !gpuRt.tileDisabled && cnt >= 2) {
                    // v3.15.5（fast-gpu）：先按空间重叠贪心分簇；每簇一次 GPU 位图扫描 +
                    // 一次按区块去重的权重回调，簇内位置复用瓦片构建栅格。不满足共享收益
                    // （粗采样位置彼此相距很远）或 GPU 不可用时逐位置 CPU 构建。
                    clusterDenseTileTasks(tasks.data() + base, cnt, denseClusters);
                    int idx = 0;
                    for (const auto& cluster : denseClusters) {
                        while (idx < cluster.first) {
                            if ((idx % kRasterAbortCheck) == 0 && abortState.check()) return false;
                            storages[static_cast<size_t>(idx)].build(
                                opts, tasks[static_cast<size_t>(base + idx)]);
                            ++idx;
                        }
                        std::string tileErr;
                        const GpuTileBuildStatus status =
                            buildGpuDenseTile(opts, tasks.data() + base, cluster.first, cluster.second,
                                              abortState, gpuRt, gpuTileScratch, &tileErr);
                        if (status == GpuTileBuildStatus::Ok) {
                            for (int j = cluster.first; j < cluster.second; ++j) {
                                storages[static_cast<size_t>(j)].buildFromTile(
                                    opts, tasks[static_cast<size_t>(base + j)], gpuTileScratch);
                            }
                            idx = cluster.second;
                        } else if (status == GpuTileBuildStatus::Aborted) {
                            return false;
                        } else if (status == GpuTileBuildStatus::Failed) {
                            // 一次失败后本轮禁用瓦片路径（避免重复失败开销），回退 CPU。
                            gpuRt.tileDisabled = true;
                            gpuRt.tileSkipReason = tileErr.empty() ? "GPU local tile failed" : tileErr;
                            break;
                        } else {
                            break;   // NotApplicable：防御性回退
                        }
                    }
                    while (idx < cnt) {
                        if (abortState.stop.load(std::memory_order_relaxed)) break;
                        if ((idx % kRasterAbortCheck) == 0 && abortState.check()) return false;
                        storages[static_cast<size_t>(idx)].build(
                            opts, tasks[static_cast<size_t>(base + idx)]);
                        ++idx;
                    }
                } else {
                    for (int i = 0; i < cnt; ++i) {
                        if ((i % kRasterAbortCheck) == 0 && abortState.check()) return false;
                        storages[static_cast<size_t>(i)].build(
                            opts, tasks[static_cast<size_t>(base + i)]);
                    }
                }
                if (profile) rasterBuildUs += nowUs() - tBuild0;
                results.assign(static_cast<size_t>(cnt), FastResult{});
                picks.resize(static_cast<size_t>(cnt) * static_cast<size_t>(pickAlloc));
                const int64_t tEval1 = profile ? nowUs() : 0;
                bool gpuEvaluatedLocal = false;
                if (gpuRt.strict && gpuLocalEvalWanted && opts.gpu &&
                    !abortState.stop.load(std::memory_order_relaxed)) {
                    // v3.19.x（strict-fast-local-wire）：局部（全图）批次的 per-position 前缀模式
                    // fast_eval_positions：每位置用 RasterStorage.weight 构建子格前缀并拼得分表。
                    // 采样/细化/归并顺序与 CPU evaluateFastPosition 相同；失败即硬失败，不回退 CPU。
                    FastEvalLocalBatch batch;
                    std::string batchErr;
                    if (!buildFastEvalLocalBatch(tasks.data() + base, cnt, storages,
                                                 localScoreData, opts.portalCount, candidateCap,
                                                 batch, &batchErr)) {
                        abortState.fail("fast GPU evaluation prep failed: " + batchErr);
                        return false;
                    }
                    if (batch.eligible) {
                        FastEvalRequest req;
                        req.meta = batch.metas.data();
                        req.positionCount = cnt;
                        req.pickStride = pickAlloc;
                        req.scores = batch.scoreBuf.empty() ? nullptr : batch.scoreBuf.data();
                        req.scoreCount = static_cast<int64_t>(batch.scoreBuf.size());
                        req.prefix = batch.prefixBuf.empty() ? nullptr : batch.prefixBuf.data();
                        req.prefixCount = static_cast<int64_t>(batch.prefixBuf.size());
                        req.sharedPrefix = false;
                        std::vector<int64_t> outScores;
                        std::vector<int32_t> outPicks;
                        std::vector<int32_t> outValid;
                        std::string evalErr;
                        const int64_t tGpu0 = nowUs();
                        const bool okEval =
                            opts.gpu->fastEvalPositions(req, outScores, outPicks, outValid,
                                                        &evalErr);
                        const int64_t evalUs = nowUs() - tGpu0;
                        gpuRt.fastEvalUs += evalUs;
                        gpuRt.gpuWaitUs += evalUs;
                        ++gpuRt.fastEvalCalls;
                        if (!okEval || outScores.size() != static_cast<size_t>(cnt) ||
                            outValid.size() != static_cast<size_t>(cnt) ||
                            outPicks.size() != static_cast<size_t>(cnt) *
                                                   static_cast<size_t>(pickAlloc) * 2) {
                            abortState.fail(
                                "fast GPU evaluation failed: " +
                                (okEval ? std::string("output size mismatch")
                                        : (evalErr.empty() ? std::string("unknown GPU error")
                                                           : evalErr)));
                            return false;
                        }
                        gpuRt.fastEvalUsed = true;
                        gpuRt.fastEvalPositions += cnt;
                        for (int i = 0; i < cnt; ++i) {
                            const size_t at = static_cast<size_t>(i);
                            results[at] = FastResult{};
                            results[at].small = tasks[static_cast<size_t>(base + i)];
                            if (!outValid[at]) continue;
                            results[at].valid = true;
                            results[at].score = outScores[at];
                            results[at].pickCount = batch.pickCount[at];
                            const int pick = static_cast<int>(batch.pickCount[at]);
                            PickedCenter* dst =
                                picks.data() + at * static_cast<size_t>(pickAlloc);
                            for (int j = 0; j < pick; ++j) {
                                const size_t po = (at * static_cast<size_t>(pickAlloc) +
                                                   static_cast<size_t>(j)) * 2;
                                dst[j].nx = outPicks[po];
                                dst[j].nz = outPicks[po + 1];
                            }
                        }
                        gpuEvaluatedLocal = true;
                    } else {
                        gpuRt.fastEvalSkipReason =
                            "portalCount/poolN exceed GPU fast-eval limits (K<=8, poolN<=32)";
                    }
                }
                if (gpuEvaluatedLocal) {
                    if (profile) evalWallUs += nowUs() - tEval1;
                } else {
                    gpuRt.fastEvalCpuPositions += cnt;
                    if (gpuRt.strict && gpuRt.fastEvalSkipReason.empty())
                        gpuRt.fastEvalSkipReason =
                            "portalCount/poolN exceed GPU fast-eval limits (K<=8, poolN<=32)";
#ifdef _OPENMP
#pragma omp parallel for schedule(dynamic, 1) num_threads(threads)
#endif
                    for (int i = 0; i < cnt; ++i) {
                        if (abortState.stop.load(std::memory_order_relaxed)) continue;
                        int slot = 0;
#ifdef _OPENMP
                        slot = omp_get_thread_num();
#endif
                        if (slot >= threads) slot = 0;
                        const Raster raster = storages[static_cast<size_t>(i)].view(&opts);
                        const FastGpuScoreTable* tablePtr =
                            gpuRt.strict ? &localScoreTables[static_cast<size_t>(i)] : nullptr;
                        evaluateFastPosition(opts, templates, raster, tablePtr, abortState, profile,
                                             gpuRt.strict,
                                             tasks[static_cast<size_t>(base + i)],
                                             workspaces[static_cast<size_t>(slot)],
                                             results[static_cast<size_t>(i)],
                                             picks.data() + static_cast<size_t>(i) *
                                                                static_cast<size_t>(pickAlloc),
                                             workerStats[static_cast<size_t>(slot)], candidateCap);
                    }
                    if (profile) evalWallUs += nowUs() - tEval1;
                }
            }
            if (profile) batchWallUs += nowUs() - tPlan0;
            for (int i = 0; i < cnt; ++i) {
                if (!results[static_cast<size_t>(i)].valid) continue;
                anySmall = true;
                const FastResult& r = results[static_cast<size_t>(i)];
                // v3.15.2（sim-upper）：先统计每个有效采样结果，再进入最优/同分归并。
                merger.observeSample(r.score);
                const int64_t tMerge0 = profile ? nowUs() : 0;
                const Raster raster = useGlobal
                                          ? globalRaster
                                          : storages[static_cast<size_t>(i)].view(&opts);
                merger.offerSample(r.small, r.score,
                                   picks.data() + static_cast<size_t>(i) *
                                                     static_cast<size_t>(pickAlloc),
                                   r.pickCount, raster);
                if (profile) mergeUs += nowUs() - tMerge0;
                keepTopPosition(topPositions, static_cast<size_t>(kFastTopPositionList), r.score,
                                r.small);
                if (topOut) {
                    const int cx = (r.small.minX + r.small.maxX) / 2;
                    const int cz = (r.small.minZ + r.small.maxZ) / 2;
                    keepTopRegions(*topOut, static_cast<size_t>(kFastTopRegions), r.score, cx, cz);
                }
                ++processed;
                progressCadence();
            }
            if (abortState.stop.load(std::memory_order_relaxed)) return false;
        }
        return true;
    };

    // 第 g 代粗采样：步长 step 的方阵点阵，跳过之前各代已访问的点（确定性顺序：由内向外）。
    auto runCoarseGeneration = [&](int step, const std::vector<int>& prevSteps,
                                   std::vector<Region>* topOut) -> bool {
        std::vector<SmallRect> tasks;
        tasks.reserve(static_cast<size_t>(batchTarget));
        for (int ring = 0; ring <= freeHalf; ring += step) {
            if (abortState.check()) return false;
            const int ringPositions = (ring == 0) ? 1 : 4 * (2 * ring / step);
            const int side = (std::max)(1, (2 * ring) / step);
            for (int pi = 0; pi < ringPositions; ++pi) {
                if ((pi & 1023) == 1023 && abortState.check()) return false;
                int ox = 0;
                int oz = 0;
                if (ring == 0) {
                    ox = 0;
                    oz = 0;
                } else {
                    const int k = pi % (4 * side);
                    if (k < side) {
                        ox = -ring + k * step;
                        oz = -ring;
                    } else if (k < 2 * side) {
                        ox = ring;
                        oz = -ring + (k - side) * step;
                    } else if (k < 3 * side) {
                        ox = ring - (k - 2 * side) * step;
                        oz = ring;
                    } else {
                        ox = -ring;
                        oz = ring - (k - 3 * side) * step;
                    }
                }
                if (std::abs(ox) > freeHalf || std::abs(oz) > freeHalf) continue;
                bool visited = false;
                for (int prev : prevSteps) {
                    if (prev > 0 && ox % prev == 0 && oz % prev == 0) {
                        visited = true;
                        break;
                    }
                }
                if (visited) continue;
                const int cx = opts.centerX + ox;
                const int cz = opts.centerZ + oz;
                const SmallRect small{ cx - opts.scatterHalf, cz - opts.scatterHalf,
                                       cx + opts.scatterHalf, cz + opts.scatterHalf };
                if (small.minX < opts.centerX - opts.searchHalf ||
                    small.maxX > opts.centerX + opts.searchHalf ||
                    small.minZ < opts.centerZ - opts.searchHalf ||
                    small.maxZ > opts.centerZ + opts.searchHalf) {
                    continue;
                }
                tasks.push_back(small);
                if (static_cast<int>(tasks.size()) >= batchTarget) {
                    if (!runPositions(tasks, wp.candidateCap, topOut)) return false;
                    tasks.clear();
                }
            }
        }
        if (!tasks.empty()) return runPositions(tasks, wp.candidateCap, topOut);
        return true;
    };

    // 对高分粗区域逐级细化（1/4 步长、半径 2、逐级保留 top 区域）。
    auto runRefine = [&](const std::vector<Region>& regionsIn, int genStep) -> bool {
        if (regionsIn.empty()) return true;
        std::vector<Region> regions = regionsIn;
        trimTopRegions(regions, static_cast<size_t>(kFastTopRegions));
        if (regions.empty()) return true;
        int refineStep = (std::max)(8, (genStep / 4) / 8 * 8);
        for (int level = 0; level < kFastMaxRefineLevels; ++level) {
            if (abortState.check()) return false;
            std::vector<SmallRect> tasks;
            tasks.reserve(regions.size() * 25);
            for (const Region& rg : regions) {
                for (int dz = -kFastRefineRadius; dz <= kFastRefineRadius; ++dz) {
                    for (int dx = -kFastRefineRadius; dx <= kFastRefineRadius; ++dx) {
                        const int cx = rg.x + dx * refineStep;
                        const int cz = rg.z + dz * refineStep;
                        const SmallRect small{ cx - opts.scatterHalf, cz - opts.scatterHalf,
                                               cx + opts.scatterHalf, cz + opts.scatterHalf };
                        if (small.minX < opts.centerX - opts.searchHalf ||
                            small.maxX > opts.centerX + opts.searchHalf ||
                            small.minZ < opts.centerZ - opts.searchHalf ||
                            small.maxZ > opts.centerZ + opts.searchHalf) {
                            continue;
                        }
                        tasks.push_back(small);
                    }
                }
            }
            std::sort(tasks.begin(), tasks.end(), [](const SmallRect& a, const SmallRect& b) {
                if (a.minX != b.minX) return a.minX < b.minX;
                if (a.minZ != b.minZ) return a.minZ < b.minZ;
                return a.maxX < b.maxX;
            });
            tasks.erase(std::unique(tasks.begin(), tasks.end(),
                                    [](const SmallRect& a, const SmallRect& b) {
                                        return sameSmallRect(a, b);
                                    }),
                        tasks.end());
            if (tasks.empty()) break;
            std::vector<Region> nextTop;
            if (!runPositions(tasks, wp.candidateCap, &nextTop)) return false;
            ++refineLevels;
            if (nextTop.empty()) break;
            trimTopRegions(nextTop, static_cast<size_t>(kFastTopAfterRefine));
            regions.swap(nextTop);
            if (refineStep <= 8) break;
            refineStep = (std::max)(8, (refineStep / 4) / 8 * 8);
        }
        return true;
    };

    // ---------------------------------------------------------------- 3) 逐代加密 + 细化
    if (!cancelledByUser && !outOfTime) {
        std::vector<int> prevSteps;
        int step = wp.step0;
        for (int gen = 0; gen < 64; ++gen) {
            if (abortState.check()) break;
            // 该代预计工作量计入进度分母，保证进度单调且不越过 1。
            const int64_t genCount = countAtStep(freeHalf, step);
            progressDenom = (std::max)(
                progressDenom,
                processed + genCount + refineSampleEstimate(step, genCount));
            std::vector<Region> genTop;
            if (!runCoarseGeneration(step, prevSteps, &genTop)) break;
            prevSteps.push_back(step);
            ++gensRun;
            if (step == 8) {
                converged = true;  // 8 格点阵已全枚举：位置维度收敛
                break;
            }
            // v3.15.2（fast-hours 修复）：最粗几代位置数不足 kRefineMinGenPositions 时
            // 不做细化（与 refineSampleEstimate 的计划口径一致），把预算留给下一代加密。
            if (genCount >= kRefineMinGenPositions && !runRefine(genTop, step)) break;
            const int next = nextStepDown(step);
            if (next == step) break;
            step = next;
        }
        if (abortState.cancelSeen.load(std::memory_order_relaxed)) cancelledByUser = true;
        if (abortState.timeSeen.load(std::memory_order_relaxed)) outOfTime = true;
    }
    if (abortState.failed.load(std::memory_order_relaxed))
        return failStrict(abortState.failReason);
    if (cancelled(opts)) cancelledByUser = true;

    // ---------------------------------------------------------------- 4) 候选加密（位置已收敛后）
    // 点阵全枚举后，若单点候选抽样仍不完整且预算还有余量，则对高分位置逐步放大候选抽样密度，
    // 直到没有改进（质量收敛）或预算耗尽。
    if (!cancelledByUser && !outOfTime && converged && wp.candidateCap < candTotal &&
        !topPositions.empty()) {
        int cap = wp.candidateCap;
        while (cap < candTotal) {
            if (abortState.check()) break;
            cap = static_cast<int>((std::min)(candTotal, static_cast<int64_t>(cap) * 2));
            const int64_t before =
                result.best.empty() ? 0 : result.best.front().scoreScaled;
            std::vector<SmallRect> tasks;
            tasks.reserve(topPositions.size());
            for (const PositionScore& ps : topPositions) tasks.push_back(ps.small);
            std::sort(tasks.begin(), tasks.end(), [](const SmallRect& a, const SmallRect& b) {
                if (a.minX != b.minX) return a.minX < b.minX;
                if (a.minZ != b.minZ) return a.minZ < b.minZ;
                return a.maxX < b.maxX;
            });
            tasks.erase(std::unique(tasks.begin(), tasks.end(),
                                    [](const SmallRect& a, const SmallRect& b) {
                                        return sameSmallRect(a, b);
                                    }),
                        tasks.end());
            progressDenom += static_cast<int64_t>(tasks.size());
            if (!runPositions(tasks, cap, nullptr)) break;
            ++polishRounds;
            const int64_t after = result.best.empty() ? 0 : result.best.front().scoreScaled;
            if (after <= before) break;  // 质量不再提升：收敛
            if (cap >= candTotal) break;
        }
    }
    if (abortState.cancelSeen.load(std::memory_order_relaxed)) cancelledByUser = true;
    if (abortState.timeSeen.load(std::memory_order_relaxed)) outOfTime = true;
    if (abortState.failed.load(std::memory_order_relaxed))
        return failStrict(abortState.failReason);
    if (cancelled(opts)) cancelledByUser = true;

    // v3.15.2（fast-hours）：预算受限时的阶段诊断（仅 profile 输出，不影响算法）。
    // mainScore 记录主搜索结束时的最优分（尾段增益 = 最终分 - mainScore），
    // tailRegions/tailSpread 记录尾段铺开用了几个高分区域、区域间最大 Chebyshev 距离，
    // 用于判断「尾段是否过度聚集在局部」。
    int64_t mainScoreScaled = result.best.empty() ? 0 : result.best.front().scoreScaled;
    int tailRegions = 0;
    int64_t tailSpread = 0;

    // ---------------------------------------------------------------- 5) 尾段：最优区域局部铺开
    // 预算受限、点阵尚未全枚举时（超大范围常见），主搜索使用预算的 ~85% 做「粗采样阶梯 + 细化」；
    // 剩余预算围绕当前得分最高的若干区域，在 8 格点阵上由内向外逐环铺开
    // （128→256→…→8192 格；跨区域/跨环去重），把预算花在最可能提升得分的位置上。
    // 位置按批生成，内存有界；该阶段只使用硬截止（完整预算），取消/超时仍然即时响应。
    int finalRounds = 0;
    if (!cancelledByUser && !outOfTime && !converged && !topPositions.empty()) {
        abortState.resumeForFinalPhase();
        std::vector<PositionScore> ranked = topPositions;
        std::sort(ranked.begin(), ranked.end(), [](const PositionScore& a, const PositionScore& b) {
            if (a.score != b.score) return a.score > b.score;
            if (a.small.minX != b.small.minX) return a.small.minX < b.small.minX;
            return a.small.minZ < b.small.minZ;
        });
        struct FinalRegion {
            int cx = 0;
            int cz = 0;
        };
        std::vector<FinalRegion> regions;
        regions.reserve(kFinalMaxRegions);
        for (const PositionScore& ps : ranked) {
            const int cx = (ps.small.minX + ps.small.maxX) / 2;
            const int cz = (ps.small.minZ + ps.small.maxZ) / 2;
            bool ok = true;
            for (const FinalRegion& r : regions) {
                if ((std::max)(std::abs(cx - r.cx), std::abs(cz - r.cz)) < kFinalRegionSep) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            regions.push_back(FinalRegion{ cx, cz });
            if (static_cast<int>(regions.size()) >= kFinalMaxRegions) break;
        }
        tailRegions = static_cast<int>(regions.size());
        for (size_t a = 0; a < regions.size(); ++a) {
            for (size_t b = a + 1; b < regions.size(); ++b) {
                const int64_t d = (std::max)(std::abs(regions[a].cx - regions[b].cx),
                                             std::abs(regions[a].cz - regions[b].cz));
                if (d > tailSpread) tailSpread = d;
            }
        }
        std::vector<SmallRect> tasks;
        tasks.reserve(static_cast<size_t>(batchTarget) * 4);
        auto flushFinal = [&]() -> bool {
            if (tasks.empty()) return true;
            progressDenom += static_cast<int64_t>(tasks.size());
            const bool ok = runPositions(tasks, wp.candidateCap, nullptr);
            tasks.clear();
            return ok;
        };
        bool finalOk = true;
        int prevR = 0;
        // 铺开范围不超过大方形有效范围太多（区域中心 ± R 至少有一半落在大方形内）。
        int maxR = freeHalf > 0 ? freeHalf * 2 : kFinalStartHalf;
        if (maxR < kFinalStartHalf) maxR = kFinalStartHalf;
        if (maxR > kFinalMaxHalf) maxR = kFinalMaxHalf;
        for (int R = kFinalStartHalf; R <= maxR && finalOk; R *= 2) {
            for (size_t ri = 0; ri < regions.size() && finalOk; ++ri) {
                if (abortState.check()) {
                    finalOk = false;
                    break;
                }
                const FinalRegion& own = regions[ri];
                for (int dz = -R; dz <= R && finalOk; dz += 8) {
                    if ((dz & 1023) == 0 && abortState.check()) {
                        finalOk = false;
                        break;
                    }
                    for (int dx = -R; dx <= R; dx += 8) {
                        const int d = (std::max)(std::abs(dx), std::abs(dz));
                        if (d <= prevR) continue;
                        bool duplicate = false;
                        for (size_t rj = 0; rj < regions.size(); ++rj) {
                            if (rj == ri) continue;
                            const FinalRegion& other = regions[rj];
                            const int dj =
                                (std::max)(std::abs(own.cx + dx - other.cx),
                                           std::abs(own.cz + dz - other.cz));
                            if (dj > prevR && dj <= R) {
                                duplicate = true;
                                break;
                            }
                        }
                        if (duplicate) continue;
                        const int cx = own.cx + dx;
                        const int cz = own.cz + dz;
                        const SmallRect small{ cx - opts.scatterHalf, cz - opts.scatterHalf,
                                               cx + opts.scatterHalf, cz + opts.scatterHalf };
                        if (small.minX < opts.centerX - opts.searchHalf ||
                            small.maxX > opts.centerX + opts.searchHalf ||
                            small.minZ < opts.centerZ - opts.searchHalf ||
                            small.maxZ > opts.centerZ + opts.searchHalf) {
                            continue;
                        }
                        tasks.push_back(small);
                        if (static_cast<int>(tasks.size()) >= batchTarget * 4) {
                            if (!flushFinal()) {
                                finalOk = false;
                                break;
                            }
                        }
                    }
                }
            }
            if (!flushFinal()) finalOk = false;
            prevR = R;
        }
        ++finalRounds;
        if (abortState.cancelSeen.load(std::memory_order_relaxed)) cancelledByUser = true;
        if (abortState.timeSeen.load(std::memory_order_relaxed)) outOfTime = true;
        if (cancelled(opts)) cancelledByUser = true;
    }
    if (abortState.failed.load(std::memory_order_relaxed))
        return failStrict(abortState.failReason);

    // ---------------------------------------------------------------- 收尾
    // v3.15.5（fast-gpu）：回填 GPU 诊断（truthful：只有真的走了 GPU 才置位；否则写明原因）。
    if (gpuRt.requested && gpuRt.available) {
        if (gpuRt.strict) {
            // v3.19.0（strict-backend）：严格模式成功收尾时两类 GPU 阶段都应已使用；
            // 若因取消/超时提前结束，写明「提前结束」而不是伪造回退原因。
            if (!gpuRt.bitmapUsed && gpuRt.bitmapSkipReason.empty()) {
                gpuRt.bitmapSkipReason =
                    "strict GPU mode: run ended before GPU bitmap was materialized";
            }
            if (!gpuRt.scoreUsed && gpuRt.scoreSkipReason.empty()) {
                gpuRt.scoreSkipReason =
                    "strict GPU mode: run ended before GPU window scoring (cancelled or time "
                    "budget exhausted)";
            }
            if (!gpuRt.weightUsed && gpuRt.weightSkipReason.empty()) {
                gpuRt.weightSkipReason =
                    "strict GPU mode: run ended before GPU biome weights were materialized "
                    "(cancelled or time budget exhausted)";
            }
        } else {
        if (!gpuRt.bitmapUsed) {
            if (!gpuRt.tileSkipReason.empty()) {
                gpuRt.bitmapSkipReason = gpuRt.tileSkipReason;
            } else if (gpuRt.bitmapSkipReason.empty()) {
                gpuRt.bitmapSkipReason =
                    useGlobal
                        ? "GPU bitmap not used"
                        : "fast tier local (full-map) mode: no dense GPU tile batch (sparse "
                          "sampling is dominated by serial biome-weight callbacks; per-position "
                          "GPU bitmap prefetch has no net benefit)";
            }
        }
        if (!gpuRt.scoreUsed && gpuRt.scoreSkipReason.empty()) {
            gpuRt.scoreSkipReason =
                useGlobal ? "GPU score table not used"
                          : "fast tier local (full-map) mode: global window-score table not "
                            "feasible (search range too large)";
        }
        }
    }
    result.gpuUsed = gpuRt.bitmapUsed;
    result.gpuScoreUsed = gpuRt.scoreUsed;
    result.gpuBitmapCells = gpuRt.bitmapCells;
    result.gpuScoreCandidates = gpuRt.scoreUsed ? gpuRt.scoreCandidates : 0;
    result.gpuBitmapSkipReason = gpuRt.bitmapSkipReason;
    result.gpuScoreSkipReason = gpuRt.scoreSkipReason;
    result.gpuWeightUsed = gpuRt.weightUsed;
    result.gpuWeightCells = gpuRt.weightCells;
    result.gpuWeightSkipReason = gpuRt.weightSkipReason;
    result.gpuFastEvalUsed = gpuRt.fastEvalUsed;
    result.gpuFastEvalPositions = gpuRt.fastEvalPositions;
    result.gpuFastEvalUs = gpuRt.fastEvalUs;
    result.gpuFastEvalSkipReason = gpuRt.fastEvalSkipReason;
    result.cancelled = cancelledByUser;
    result.complete = !cancelledByUser && !outOfTime && converged && anySmall;
    result.scoreStats = merger.stats();   // v3.15.2（sim-upper）：最终逐采样位置得分统计
    if (gpuRt.strict && result.complete && !gpuRt.weightUsed) {
        return failStrict("biome-weight failed: strict run completed without full GPU weight coverage");
    }
    if (result.best.empty()) {
        if (gpuRt.strict) return failStrict("run ended before any feasible plan was found");
        return fail("no feasible plan");
    }
    result.ok = true;
    result.elapsedMs = nowMs() - startMs;
    if (profile) {
        int64_t tCandidateUs = 0;
        int64_t tMaskUs = 0;
        int64_t tScoreUs = 0;
        for (const WorkerStats& st : workerStats) {
            tCandidateUs += st.candidateUs;
            tMaskUs += st.maskUs;
            tScoreUs += st.scoreUs;
        }
        std::fprintf(stderr,
                     "[multi-fast-profile] total=%lldms global_build=%lldms build=%lldms "
                     "batch_wall=%lldms eval_wall=%lldms cand=%lldms masks=%lldms score=%lldms "
                     "merge=%lldms samples=%lld gens=%d refine_levels=%d polish=%d final=%d cap=%d "
                     "global=%d step0=%d threads=%d batch=%d planned=%lld est=%.3fs "
                     "pred=%lld pred_s=%.1f main_score=%lld final_score=%lld tail_regions=%d "
                     "tail_spread=%lld gpu_nonempty=%d gpu=%d gpu_score=%d gpu_wait_us=%lld "
                     "gpu_table_us=%lld gpu_cands=%lld gpu_cells=%lld gpu_tile_batches=%lld "
                     "gpu_tile_pos=%lld gpu_score_calls=%lld strict=%d fast_eval=%d "
                     "fast_eval_pos=%lld fast_eval_us=%lld fast_eval_cpu_pos=%lld "
                     "fast_eval_skip=%s\n",
                     static_cast<long long>(result.elapsedMs),
                     static_cast<long long>(globalBuildUs / 1000),
                     static_cast<long long>(rasterBuildUs / 1000),
                     static_cast<long long>(batchWallUs / 1000),
                     static_cast<long long>(evalWallUs / 1000),
                     static_cast<long long>(tCandidateUs / 1000),
                     static_cast<long long>(tMaskUs / 1000),
                     static_cast<long long>(tScoreUs / 1000),
                     static_cast<long long>(mergeUs / 1000),
                     static_cast<long long>(processed), gensRun, refineLevels, polishRounds,
                     finalRounds, wp.candidateCap, useGlobal ? 1 : 0, wp.step0, threads,
                     batchTarget, static_cast<long long>(wp.plannedSamples), wp.estimatedSeconds,
                     static_cast<long long>(wp.predictedSamples), wp.predictedSeconds,
                     static_cast<long long>(mainScoreScaled),
                     static_cast<long long>(result.best.front().scoreScaled), tailRegions,
                     static_cast<long long>(tailSpread), gpuRt.requested ? 1 : 0,
                     gpuRt.bitmapUsed ? 1 : 0, gpuRt.scoreUsed ? 1 : 0,
                     static_cast<long long>(gpuRt.gpuWaitUs),
                     static_cast<long long>(gpuRt.scoreBuildUs),
                     static_cast<long long>(gpuRt.scoreCandidates),
                     static_cast<long long>(gpuRt.bitmapCells),
                     static_cast<long long>(gpuRt.tileBatches),
                     static_cast<long long>(gpuRt.tilePositions),
                     static_cast<long long>(gpuRt.scoreCalls), gpuRt.strict ? 1 : 0,
                     gpuRt.fastEvalUsed ? 1 : 0,
                     static_cast<long long>(gpuRt.fastEvalPositions),
                     static_cast<long long>(gpuRt.fastEvalUs),
                     static_cast<long long>(gpuRt.fastEvalCpuPositions),
                     gpuRt.fastEvalSkipReason.empty() ? "-" : gpuRt.fastEvalSkipReason.c_str());
    }
    return result;
}

// ---------------------------------------------------------------- 对外：GPU 一致性探针

bool fastGpuScoreTableParity(const MultiFarmOptions& opts, std::string* err)
{
    auto setErr = [&](const std::string& why) {
        if (err) *err = why;
        return false;
    };
    if (!opts.gpu) return setErr("gpu not provided");
    if (!opts.gpu->available()) return setErr("gpu unavailable");
    if (!opts.isSlimeChunk || !opts.chunkWeight) return setErr("missing callbacks");
    if (opts.version != Version::Java) return setErr("java only");
    if (opts.searchHalf <= 0 || opts.scatterHalf <= 0 || opts.scatterHalf > opts.searchHalf)
        return setErr("invalid square sizes");
    // 全局栅格可行性（与 planFastWork 的判定同口径，但这里只做一致性探针）。
    const int64_t dim = (2LL * (opts.searchHalf - opts.scatterHalf) + 2LL * opts.scatterHalf +
                         2LL * kWindowHalf) /
                            kChunk +
                        3;
    const int64_t cells = dim * dim;
    if (cells <= 0 || cells > kGlobalGridMaxCells ||
        cells * static_cast<int64_t>(sizeof(uint8_t) + sizeof(int64_t)) > kGlobalGridMaxBytes)
        return setErr("global grid not feasible for this range (test with a medium range)");

    FastAbort abortState;
    abortState.opts = &opts;
    GlobalGrid grid;
    FastGlobalGridGpu gridGpu;
    gridGpu.wantBitmap = true;
    gridGpu.wantWeights = true;
    if (!buildGlobalGrid(opts, abortState, grid, &gridGpu))
        return setErr("global grid build failed/cancelled");

    const int scoreNxMin = ceilDiv(static_cast<int64_t>(opts.centerX) - opts.searchHalf, 8);
    const int scoreNxMax = floorDiv(static_cast<int64_t>(opts.centerX) + opts.searchHalf, 8);
    const int scoreNzMin = ceilDiv(static_cast<int64_t>(opts.centerZ) - opts.searchHalf, 8);
    const int scoreNzMax = floorDiv(static_cast<int64_t>(opts.centerZ) + opts.searchHalf, 8);
    if (scoreNxMax < scoreNxMin || scoreNzMax < scoreNzMin) return setErr("no score candidates");
    const int64_t nxCount = scoreNxMax - scoreNxMin + 1;
    const int64_t nzCount = scoreNzMax - scoreNzMin + 1;
    const int64_t count = nxCount * nzCount;
    const int wpr = (grid.w + 63) / 64;
    if (gridGpu.words.size() < static_cast<size_t>(wpr) * static_cast<size_t>(grid.h) ||
        gridGpu.weights.size() != static_cast<size_t>(grid.w) * static_cast<size_t>(grid.h))
        return setErr("gpu score-table input buffers unavailable");

    WindowScoreParams wsp;
    wsp.regionMinCX = grid.minCX;
    wsp.regionMinCZ = grid.minCZ;
    wsp.regionW = grid.w;
    wsp.regionH = grid.h;
    wsp.wpr = wpr;
    wsp.slimeWords = gridGpu.words.data();
    wsp.chunkWeights = gridGpu.weights.data();
    wsp.nxMin = scoreNxMin;
    wsp.nxMax = scoreNxMax;
    wsp.nzMin = scoreNzMin;
    wsp.nzMax = scoreNzMax;
    wsp.windowHalf = kWindowHalf;
    std::vector<int64_t> table;
    std::string scoreErr;
    if (!opts.gpu->windowScores(wsp, table, &scoreErr))
        return setErr("gpu windowScores failed: " + scoreErr);
    if (static_cast<int64_t>(table.size()) != count)
        return setErr("gpu windowScores size mismatch (" + std::to_string(table.size()) + " != " +
                      std::to_string(count) + ")");

    // CPU 参考：逐区块整数求和（与 window_scores 内核同语义：史莱姆区块 × 1e9 定点权重 × 面积）。
    const int64_t* weights = gridGpu.weights.data();
    int64_t checked = 0;
    for (int nz = scoreNzMin; nz <= scoreNzMax; ++nz) {
        for (int nx = scoreNxMin; nx <= scoreNxMax; ++nx) {
            const int cx = nx * 8;
            const int cz = nz * 8;
            const int minX = cx - kWindowHalf;
            const int maxX = cx + kWindowHalf - 1;
            const int minZ = cz - kWindowHalf;
            const int maxZ = cz + kWindowHalf - 1;
            int64_t ref = 0;
            for (int ccz = floorDiv(minZ, kChunk); ccz <= floorDiv(maxZ, kChunk); ++ccz) {
                const int lz = ccz - grid.minCZ;
                if (lz < 0 || lz >= grid.h) continue;
                const int z0 = (std::max)(minZ, ccz * kChunk);
                const int z1 = (std::min)(maxZ, ccz * kChunk + kChunk - 1);
                for (int ccx = floorDiv(minX, kChunk); ccx <= floorDiv(maxX, kChunk); ++ccx) {
                    const int lx = ccx - grid.minCX;
                    if (lx < 0 || lx >= grid.w) continue;
                    const int64_t wv = weights[static_cast<size_t>(lz) * grid.w + lx];
                    if (wv <= 0) continue;
                    const int x0 = (std::max)(minX, ccx * kChunk);
                    const int x1 = (std::min)(maxX, ccx * kChunk + kChunk - 1);
                    ref += static_cast<int64_t>(x1 - x0 + 1) * (z1 - z0 + 1) * wv;
                }
            }
            const size_t at = static_cast<size_t>(nz - scoreNzMin) * static_cast<size_t>(nxCount) +
                              static_cast<size_t>(nx - scoreNxMin);
            if (table[at] != ref) {
                return setErr("window score mismatch at n=(" + std::to_string(nx) + "," +
                              std::to_string(nz) + "): gpu=" + std::to_string(table[at]) +
                              " cpu=" + std::to_string(ref));
            }
            ++checked;
        }
    }
    if (checked != count) return setErr("internal check count mismatch");
    return true;
}

bool fastGpuTileRasterParity(const MultiFarmOptions& opts, int batchPositions, std::string* err)
{
    auto setErr = [&](const std::string& why) {
        if (err) *err = why;
        return false;
    };
    if (!opts.gpu) return setErr("gpu not provided");
    if (!opts.gpu->available()) return setErr("gpu unavailable");
    if (!opts.isSlimeChunk || !opts.chunkWeight) return setErr("missing callbacks");
    if (batchPositions < 2) return setErr("batchPositions must be >= 2");
    // 中心附近、8 格点阵上相距 8 的一排小方形（模拟尾段/细化的稠密批次）。
    std::vector<SmallRect> tasks;
    tasks.reserve(static_cast<size_t>(batchPositions));
    for (int i = 0; i < batchPositions; ++i) {
        const int cx = opts.centerX + (i - batchPositions / 2) * 8;
        const int cz = opts.centerZ;
        tasks.push_back(SmallRect{ cx - opts.scatterHalf, cz - opts.scatterHalf,
                                   cx + opts.scatterHalf, cz + opts.scatterHalf });
    }
    std::vector<std::pair<int, int>> clusters;
    clusterDenseTileTasks(tasks.data(), static_cast<int>(tasks.size()), clusters);
    if (clusters.empty()) return setErr("dense tile clustering produced no cluster");
    FastAbort abortState;
    abortState.opts = &opts;
    FastGpuRuntime gpuRt;
    gpuRt.requested = true;
    gpuRt.available = true;
    GpuTileRaster tile;
    std::string tileErr;
    const auto status = buildGpuDenseTile(opts, tasks.data(), clusters.front().first,
                                          clusters.front().second, abortState, gpuRt, tile, &tileErr);
    if (status != GpuTileBuildStatus::Ok)
        return setErr("gpu dense tile build failed: " + tileErr);
    int compared = 0;
    for (int i = clusters.front().first; i < clusters.front().second; ++i) {
        RasterStorage cpu;
        cpu.build(opts, tasks[static_cast<size_t>(i)]);
        RasterStorage gpu;
        gpu.buildFromTile(opts, tasks[static_cast<size_t>(i)], tile);
        if (cpu.minCX != gpu.minCX || cpu.minCZ != gpu.minCZ || cpu.w != gpu.w || cpu.h != gpu.h)
            return setErr("tile raster geometry mismatch at position " + std::to_string(i));
        if (cpu.slime != gpu.slime)
            return setErr("tile slime bitmap mismatch at position " + std::to_string(i));
        if (cpu.prefix != gpu.prefix)
            return setErr("tile weight prefix mismatch at position " + std::to_string(i));
        ++compared;
    }
    if (compared < 2) return setErr("tile parity compared fewer than 2 positions");
    return true;
}

// v3.19.0（strict-backend）测试/诊断探针：严格模式的分块 GPU 窗口得分表 vs CPU 逐窗口求和。
// chunkCandidates 可传入较小值以强制分块（0 = 严格模式默认 1M 候选/块）；验证分块切片
// 逻辑（nz 带 / x 切分、子区域重打包、结果拼回）与 CPU 逐位一致。
bool fastGpuStrictScoreTableParity(const MultiFarmOptions& opts, int64_t chunkCandidates,
                                   std::string* err)
{
    auto setErr = [&](const std::string& why) {
        if (err) *err = why;
        return false;
    };
    if (!opts.gpu) return setErr("gpu not provided");
    if (!opts.gpu->available()) return setErr("gpu unavailable");
    if (!opts.isSlimeChunk || !opts.chunkWeight) return setErr("missing callbacks");
    if (opts.version != Version::Java) return setErr("java only");
    if (opts.searchHalf <= 0 || opts.scatterHalf <= 0 || opts.scatterHalf > opts.searchHalf)
        return setErr("invalid square sizes");
    const int64_t dim = (2LL * (opts.searchHalf - opts.scatterHalf) + 2LL * opts.scatterHalf +
                         2LL * kWindowHalf) /
                            kChunk +
                        3;
    const int64_t cells = dim * dim;
    if (cells <= 0 || cells > kGlobalGridMaxCells ||
        cells * static_cast<int64_t>(sizeof(uint8_t) + sizeof(int64_t)) > kGlobalGridMaxBytes)
        return setErr("global grid not feasible for this range (test with a medium range)");

    FastAbort abortState;
    abortState.opts = &opts;
    GlobalGrid grid;
    FastGlobalGridGpu gridGpu;
    gridGpu.wantBitmap = true;
    gridGpu.wantWeights = true;
    std::string gridErr;
    if (!buildGlobalGrid(opts, abortState, grid, &gridGpu, true, &gridErr))
        return setErr("strict global grid build failed: " +
                      (gridErr.empty() ? std::string("cancelled/aborted") : gridErr));
    if (!gridGpu.bitmapUsed ||
        gridGpu.weights.size() != static_cast<size_t>(grid.w) * static_cast<size_t>(grid.h))
        return setErr("strict GPU bitmap/weights unavailable");

    const int scoreNxMin = ceilDiv(static_cast<int64_t>(opts.centerX) - opts.searchHalf, 8);
    const int scoreNxMax = floorDiv(static_cast<int64_t>(opts.centerX) + opts.searchHalf, 8);
    const int scoreNzMin = ceilDiv(static_cast<int64_t>(opts.centerZ) - opts.searchHalf, 8);
    const int scoreNzMax = floorDiv(static_cast<int64_t>(opts.centerZ) + opts.searchHalf, 8);
    if (scoreNxMax < scoreNxMin || scoreNzMax < scoreNzMin) return setErr("no score candidates");
    const int64_t nxCount = scoreNxMax - scoreNxMin + 1;
    const int64_t nzCount = scoreNzMax - scoreNzMin + 1;
    const int64_t count = nxCount * nzCount;

    GpuScoreSource src;
    src.minCX = grid.minCX;
    src.minCZ = grid.minCZ;
    src.w = grid.w;
    src.h = grid.h;
    src.words = gridGpu.words.data();
    src.weights = gridGpu.weights.data();
    FastGpuRuntime gpuRt;
    gpuRt.requested = true;
    gpuRt.available = true;
    gpuRt.strict = true;
    std::vector<int64_t> table;
    std::string scoreErr;
    const GpuScoreBuildStatus st = buildGpuScoreTableStrict(
        opts, src, scoreNxMin, scoreNxMax, scoreNzMin, scoreNzMax, chunkCandidates, abortState,
        gpuRt, table, &scoreErr);
    if (st != GpuScoreBuildStatus::Ok)
        return setErr("strict chunked window score build failed: " + scoreErr);
    if (static_cast<int64_t>(table.size()) != count)
        return setErr("strict chunked window score size mismatch");

    const int64_t* weights = gridGpu.weights.data();
    int64_t checked = 0;
    for (int nz = scoreNzMin; nz <= scoreNzMax; ++nz) {
        for (int nx = scoreNxMin; nx <= scoreNxMax; ++nx) {
            const int cx = nx * 8;
            const int cz = nz * 8;
            const int minX = cx - kWindowHalf;
            const int maxX = cx + kWindowHalf - 1;
            const int minZ = cz - kWindowHalf;
            const int maxZ = cz + kWindowHalf - 1;
            int64_t ref = 0;
            for (int ccz = floorDiv(minZ, kChunk); ccz <= floorDiv(maxZ, kChunk); ++ccz) {
                const int lz = ccz - grid.minCZ;
                if (lz < 0 || lz >= grid.h) continue;
                const int z0 = (std::max)(minZ, ccz * kChunk);
                const int z1 = (std::min)(maxZ, ccz * kChunk + kChunk - 1);
                for (int ccx = floorDiv(minX, kChunk); ccx <= floorDiv(maxX, kChunk); ++ccx) {
                    const int lx = ccx - grid.minCX;
                    if (lx < 0 || lx >= grid.w) continue;
                    const int64_t wv = weights[static_cast<size_t>(lz) * grid.w + lx];
                    if (wv <= 0) continue;
                    const int x0 = (std::max)(minX, ccx * kChunk);
                    const int x1 = (std::min)(maxX, ccx * kChunk + kChunk - 1);
                    ref += static_cast<int64_t>(x1 - x0 + 1) * (z1 - z0 + 1) * wv;
                }
            }
            const size_t at = static_cast<size_t>(nz - scoreNzMin) * static_cast<size_t>(nxCount) +
                              static_cast<size_t>(nx - scoreNxMin);
            if (table[at] != ref) {
                return setErr("strict chunked window score mismatch at n=(" + std::to_string(nx) +
                              "," + std::to_string(nz) + "): gpu=" + std::to_string(table[at]) +
                              " cpu=" + std::to_string(ref));
            }
            ++checked;
        }
    }
    if (checked != count) return setErr("internal strict check count mismatch");
    return true;
}

// v3.19.0（strict-backend）测试/诊断探针：严格局部路径的逐位置 GPU 位图 + 分块窗口得分表。
// 对中心附近 positions 个 8 格点阵位置：
//  - GPU 单点瓦片栅格 == CPU 回调构建的栅格（slime / 权重前缀和逐位一致）；
//  - 严格分块 GPU 窗口得分表 == CPU 前缀和 singleWindowScore（候选矩形逐项一致）；
//  - 同一位置 evaluateFastPosition（CPU 评分 vs GPU 表评分，同候选集/局部搜索）逐位一致。
bool fastGpuStrictLocalParity(const MultiFarmOptions& opts, int positions, int64_t chunkCandidates,
                              std::string* err)
{
    auto setErr = [&](const std::string& why) {
        if (err) *err = why;
        return false;
    };
    if (!opts.gpu) return setErr("gpu not provided");
    if (!opts.gpu->available()) return setErr("gpu unavailable");
    if (!opts.isSlimeChunk || !opts.chunkWeight) return setErr("missing callbacks");
    if (opts.version != Version::Java) return setErr("java only");
    if (opts.searchHalf <= 0 || opts.scatterHalf <= 0 || opts.scatterHalf > opts.searchHalf)
        return setErr("invalid square sizes");
    if (positions < 1 || positions > 64) return setErr("positions must be in 1..64");

    const std::array<std::vector<MaskTemplate>, 4> templates = buildMaskTemplates();
    FastAbort abortState;
    abortState.opts = &opts;
    FastGpuRuntime gpuRt;
    gpuRt.requested = true;
    gpuRt.available = true;
    gpuRt.strict = true;
    int compared = 0;
    int64_t comparedScores = 0;
    std::vector<SmallRect> tasks;
    tasks.reserve(static_cast<size_t>(positions));
    for (int i = 0; i < positions; ++i) {
        const int cx = opts.centerX + (i - positions / 2) * 8;
        const int cz = opts.centerZ;
        tasks.push_back(SmallRect{ cx - opts.scatterHalf, cz - opts.scatterHalf,
                                   cx + opts.scatterHalf, cz + opts.scatterHalf });
    }
    // v3.19.x（strict-fast-local-wire）：per-position 前缀模式 fast_eval_positions 对拍数据。
    std::vector<SmallRect> evalTasks;
    std::vector<RasterStorage> evalStorages;
    std::vector<std::vector<int64_t>> evalScoreData;
    std::vector<int64_t> evalRefScore;
    std::vector<int> evalRefPickCount;
    std::vector<std::vector<PickedCenter>> evalRefPicks;
    for (int i = 0; i < positions; ++i) {
        const SmallRect& task = tasks[static_cast<size_t>(i)];
        RasterStorage cpu;
        cpu.build(opts, task);
        GpuTileRaster tile;
        std::string tileErr;
        const GpuTileBuildStatus tst =
            buildGpuSingleTile(opts, task, abortState, gpuRt, tile, &tileErr);
        if (tst != GpuTileBuildStatus::Ok)
            return setErr("strict local single GPU tile failed: " +
                          (tileErr.empty() ? std::string("unknown GPU error") : tileErr));
        RasterStorage gpu;
        gpu.keepWeight = true;  // v3.19.x：保留权重网格用于 fast-eval 前缀对拍
        gpu.buildFromTile(opts, task, tile);
        if (cpu.minCX != gpu.minCX || cpu.minCZ != gpu.minCZ || cpu.w != gpu.w || cpu.h != gpu.h)
            return setErr("strict local raster geometry mismatch at position " + std::to_string(i));
        if (cpu.slime != gpu.slime)
            return setErr("strict local raster slime mismatch at position " + std::to_string(i));
        if (cpu.prefix != gpu.prefix)
            return setErr("strict local raster weight prefix mismatch at position " +
                          std::to_string(i));

        const Raster cpuRaster = cpu.view(&opts);
        const Raster gpuRaster = gpu.view(&opts);
        int nMinX = 0, nMaxX = 0, nMinZ = 0, nMaxZ = 0;
        if (candidateBounds(task, nMinX, nMaxX, nMinZ, nMaxZ)) {
            std::vector<int64_t> tableData;
            FastGpuScoreTable table;
            std::string scoreErr;
            const GpuScoreBuildStatus sst = buildGpuPositionScoreTableStrict(
                opts, task, tile, abortState, gpuRt, chunkCandidates, tableData, table, &scoreErr);
            if (sst != GpuScoreBuildStatus::Ok)
                return setErr("strict local GPU window-score table failed: " + scoreErr);
            for (int nz = nMinZ; nz <= nMaxZ; ++nz) {
                for (int nx = nMinX; nx <= nMaxX; ++nx) {
                    const int64_t cpuScore = cpuRaster.singleWindowScore(nx * 8, nz * 8);
                    if (!table.contains(nx, nz)) return setErr("strict local table missing candidate");
                    const int64_t gpuScore = table.at(nx, nz);
                    if (cpuScore != gpuScore) {
                        return setErr("strict local window score mismatch at n=(" +
                                      std::to_string(nx) + "," + std::to_string(nz) +
                                      "): gpu=" + std::to_string(gpuScore) +
                                      " cpu=" + std::to_string(cpuScore));
                    }
                    ++comparedScores;
                }
            }
            // 单位置评估一致性（同候选集/同局部交换；CPU 用前缀和评分，GPU 用 GPU 表评分）。
            FastWorkspace wsCpu;
            FastWorkspace wsGpu;
            WorkerStats statsCpu;
            WorkerStats statsGpu;
            std::vector<PickedCenter> picksCpu(static_cast<size_t>(opts.portalCount));
            std::vector<PickedCenter> picksGpu(static_cast<size_t>(opts.portalCount));
            FastResult rCpu;
            FastResult rGpu;
            const int cap = 1024;
            const bool okCpu = evaluateFastPosition(opts, templates, cpuRaster, nullptr, abortState,
                                                    false, false, task, wsCpu, rCpu, picksCpu.data(),
                                                    statsCpu, cap);
            const bool okGpu = evaluateFastPosition(opts, templates, gpuRaster, &table, abortState,
                                                    false, true, task, wsGpu, rGpu, picksGpu.data(),
                                                    statsGpu, cap);
            if (okCpu != okGpu)
                return setErr("strict local evaluate validity mismatch at position " +
                              std::to_string(i));
            if (okCpu) {
                if (rCpu.score != rGpu.score || rCpu.pickCount != rGpu.pickCount)
                    return setErr("strict local evaluate score/pickCount mismatch at position " +
                                  std::to_string(i));
                for (int k = 0; k < rCpu.pickCount; ++k) {
                    if (picksCpu[static_cast<size_t>(k)].nx !=
                            picksGpu[static_cast<size_t>(k)].nx ||
                        picksCpu[static_cast<size_t>(k)].nz !=
                            picksGpu[static_cast<size_t>(k)].nz) {
                        return setErr("strict local evaluate pick mismatch at position " +
                                      std::to_string(i));
                    }
                }
                // 记录 CPU 参考结果 + 该位置权重/得分表，稍后统一做 per-position 前缀模式对拍。
                evalTasks.push_back(task);
                evalStorages.push_back(std::move(gpu));
                evalScoreData.push_back(std::move(tableData));
                evalRefScore.push_back(rCpu.score);
                evalRefPickCount.push_back(rCpu.pickCount);
                evalRefPicks.emplace_back(picksCpu.begin(),
                                          picksCpu.begin() + rCpu.pickCount);
            }
        }
        ++compared;
    }
    // v3.19.x（strict-fast-local-wire）：per-position 前缀模式 fast_eval_positions 对拍。
    // 用 RasterStorage.weight 构建各位置子格前缀并拼得分表 → GPU 结果必须与 CPU
    // evaluateFastPosition（候选池 + 2 轮局域交换 + 并集）逐位一致（同 cap=1024 几何）。
    if (!evalTasks.empty()) {
        FastEvalLocalBatch batch;
        std::string batchErr;
        if (!buildFastEvalLocalBatch(evalTasks.data(), static_cast<int>(evalTasks.size()),
                                     evalStorages, evalScoreData, opts.portalCount, 1024, batch,
                                     &batchErr)) {
            return setErr("strict local fast-eval prep failed: " + batchErr);
        }
        if (!batch.eligible)
            return setErr("strict local fast-eval ineligible (pick/poolN exceeds limit)");
        FastEvalRequest freq;
        freq.meta = batch.metas.data();
        freq.positionCount = static_cast<int>(evalTasks.size());
        freq.pickStride = opts.portalCount;
        freq.scores = batch.scoreBuf.empty() ? nullptr : batch.scoreBuf.data();
        freq.scoreCount = static_cast<int64_t>(batch.scoreBuf.size());
        freq.prefix = batch.prefixBuf.empty() ? nullptr : batch.prefixBuf.data();
        freq.prefixCount = static_cast<int64_t>(batch.prefixBuf.size());
        freq.sharedPrefix = false;
        std::vector<int64_t> outScores;
        std::vector<int32_t> outPicks;
        std::vector<int32_t> outValid;
        std::string fe;
        if (!opts.gpu->fastEvalPositions(freq, outScores, outPicks, outValid, &fe))
            return setErr("strict local fast_eval_positions failed: " +
                          (fe.empty() ? std::string("unknown GPU error") : fe));
        const int n = static_cast<int>(evalTasks.size());
        if (outScores.size() != static_cast<size_t>(n) ||
            outValid.size() != static_cast<size_t>(n) ||
            outPicks.size() !=
                static_cast<size_t>(n) * static_cast<size_t>(opts.portalCount) * 2) {
            return setErr("strict local fast_eval_positions output size mismatch");
        }
        for (int i = 0; i < n; ++i) {
            const size_t at = static_cast<size_t>(i);
            if (!outValid[at])
                return setErr("strict local fast-eval marked valid position invalid: " +
                              std::to_string(i));
            if (outScores[at] != evalRefScore[at])
                return setErr("strict local fast-eval score mismatch at position " +
                              std::to_string(i) + " gpu=" + std::to_string(outScores[at]) +
                              " cpu=" + std::to_string(evalRefScore[at]));
            const int pick = evalRefPickCount[at];
            for (int k = 0; k < pick; ++k) {
                const size_t po = (at * static_cast<size_t>(opts.portalCount) +
                                   static_cast<size_t>(k)) * 2;
                const PickedCenter& want = evalRefPicks[at][static_cast<size_t>(k)];
                if (outPicks[po] != want.nx || outPicks[po + 1] != want.nz)
                    return setErr("strict local fast-eval picks mismatch at position " +
                                  std::to_string(i) + " slot " + std::to_string(k) + " gpu=(" +
                                  std::to_string(outPicks[po]) + "," +
                                  std::to_string(outPicks[po + 1]) + ") cpu=(" +
                                  std::to_string(want.nx) + "," + std::to_string(want.nz) + ")");
            }
        }
    }
    // 稠密簇瓦片（superset source）路径：严格局部模式让簇内位置复用更大的 union GPU 瓦片，
    // 得分表由 buildGpuScoreTableStrict 从 superset 瓦片按候选窗口切片。验证该切片路径
    // 的窗口得分同样与 CPU 逐位一致（覆盖单点瓦片 probe 未走到的偏移切片分支）。
    {
        std::vector<std::pair<int, int>> clusters;
        clusterDenseTileTasks(tasks.data(), static_cast<int>(tasks.size()), clusters);
        if (!clusters.empty()) {
            const auto& cl = clusters.front();
            GpuTileRaster denseTile;
            std::string tileErr;
            const GpuTileBuildStatus dst = buildGpuDenseTile(
                opts, tasks.data(), cl.first, cl.second, abortState, gpuRt, denseTile, &tileErr);
            if (dst != GpuTileBuildStatus::Ok)
                return setErr("strict local dense GPU tile failed: " +
                              (tileErr.empty() ? std::string("unknown GPU error") : tileErr));
            int denseScores = 0;
            for (int i = cl.first; i < cl.second; ++i) {
                const SmallRect& task = tasks[static_cast<size_t>(i)];
                RasterStorage cpu;
                cpu.build(opts, task);
                RasterStorage gpu;
                gpu.buildFromTile(opts, task, denseTile);
                if (cpu.minCX != gpu.minCX || cpu.minCZ != gpu.minCZ || cpu.w != gpu.w ||
                    cpu.h != gpu.h)
                    return setErr("strict local dense raster geometry mismatch at position " +
                                  std::to_string(i));
                if (cpu.slime != gpu.slime || cpu.prefix != gpu.prefix)
                    return setErr("strict local dense raster mismatch at position " +
                                  std::to_string(i));
                int nMinX = 0, nMaxX = 0, nMinZ = 0, nMaxZ = 0;
                if (!candidateBounds(task, nMinX, nMaxX, nMinZ, nMaxZ)) continue;
                std::vector<int64_t> tableData;
                FastGpuScoreTable table;
                std::string scoreErr;
                const GpuScoreBuildStatus sst = buildGpuPositionScoreTableStrict(
                    opts, task, denseTile, abortState, gpuRt, chunkCandidates, tableData, table,
                    &scoreErr);
                if (sst != GpuScoreBuildStatus::Ok)
                    return setErr("strict local dense window-score table failed: " + scoreErr);
                const Raster cpuRaster = cpu.view(&opts);
                for (int nz = nMinZ; nz <= nMaxZ; ++nz) {
                    for (int nx = nMinX; nx <= nMaxX; ++nx) {
                        const int64_t cpuScore = cpuRaster.singleWindowScore(nx * 8, nz * 8);
                        if (!table.contains(nx, nz))
                            return setErr("strict local dense table missing candidate");
                        if (table.at(nx, nz) != cpuScore) {
                            return setErr(
                                "strict local dense window score mismatch at n=(" +
                                std::to_string(nx) + "," + std::to_string(nz) + ")");
                        }
                        ++denseScores;
                    }
                }
            }
            if (denseScores <= 0) return setErr("strict local dense parity compared no scores");
        }
    }
    if (compared != positions) return setErr("strict local parity compared fewer positions");
    if (comparedScores <= 0) return setErr("strict local parity compared no scores");
    return true;
}

} // namespace slime
