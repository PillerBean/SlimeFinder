// SlimeEngine.h - 史莱姆区块查找核心计算引擎（Qt 无关，可在任意线程运行）
//
// 职责：
//   1. Java 版 / 基岩版区块判定（精确模拟游戏算法）
//   2. 并行扫描区域并生成区块位图（OpenMP，可取消、带进度）
//   3. 严格图案匹配（位掩码优化，支持方向锁定/旋转）
//   4. 查询起点按距离排序、目标数量截断、提前停止（数学上可证明的最优结果）
//   6. 智能范围限定（优先靠近查询起点扫描与匹配）
//   7. 基岩版缓存加速（CacheManager）
//
// 线程模型：run() 内部自行并行；外部通过 std::atomic<bool> 取消，
// 通过进度回调（std::function）汇报。所有成员仅由单个调用者线程使用。
#pragma once

#include <atomic>
#include <mutex> // v3.4.13：SearchOptions::cacheReadMu（并发写缓存时的读锁）
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/GpuBiomeWeight.h"

namespace slime {

class CacheManager;

// ---------- 基础类型 ----------

enum class Version : uint8_t { Java = 0, Bedrock = 1 };

// v3.2.0：GPU 扫描提供者最小接口（引擎不依赖具体实现；实现位于 slime_gpu 模块，
// 通过 SearchOptions::gpuScan 注入。引擎在“可用 + 超过阈值”时自动使用，
// 运行失败自动回退 CPU 扫描路径——两种路径的位图/结果逐位一致）。
// v3.7.6：环形覆盖请求（占用图 + 候选中心网格）
struct AnnulusCoverageRequest {
    const int* pref2d = nullptr;    // (w+1)*(h+1) 的二维前缀和（占用图的史莱姆格数）
    int w = 0, h = 0;               // 占用图尺寸（格）
    int originX = 0, originZ = 0;   // 占用图原点（方块坐标）
    int step = 4;                   // 候选中心步长（格）
    int nx = 0, nz = 0;             // 候选中心网格尺寸
    int firstX = 0, firstZ = 0;     // 第一个候选中心（方块坐标）
    int innerRadius = 0, outerRadius = 128;
};

struct PrescanSeed {
    int cx = 0;       // 正方形窗口中心（区块坐标）
    int cz = 0;
    int count = 0;    // 窗口内史莱姆区块数
};

// v3.15.1：多人农场窗口加权得分批量计算请求。
// slimeWords 为区块行主序位图；chunkWeights 为同样行主序的 1e9 定点权重。
// 候选中心落在 8 格点阵（cx=nx*8, cz=nz*8），窗口 [cx-half, cx+half-1]。
struct WindowScoreParams {
    int regionMinCX = 0;
    int regionMinCZ = 0;
    int regionW = 0;
    int regionH = 0;
    int wpr = 0;
    const uint64_t* slimeWords = nullptr;
    const int64_t* chunkWeights = nullptr;
    int nxMin = 0;
    int nxMax = 0;
    int nzMin = 0;
    int nzMax = 0;
    int windowHalf = 128;
};

// v3.16.x: 直接按任意采样中心计算环形覆盖分数（不建整张位图，支持超大范围）。
struct SampleRingRequest {
    Version version = Version::Java;
    int64_t worldSeed = 0;
    const int32_t* centers = nullptr; // x,z 交错，count*2 个 int
    int count = 0;
    int k = 0;                        // 核半径（区块）
    int kk = 0;                       // 2k+1
    const int32_t* kernel = nullptr;  // kk*kk；kernSum 行主序
};

// v3.19.0（strict-ring-weighted）：带逐区块/粗网格权重的环形采样请求（加权流式/精确粗扫）。
//   weightMilli: int32 千分比权重表（0..4000），按 weightStepBlocks 方块步长映射：
//     weight(chunk x,z) = weightMilli[(floorDiv(z*16+8, step)-originGZ)*weightW
//                                    + (floorDiv(x*16+8, step)-originGX)]
//   越界取 defaultWeightMilli（与 CPU weightAt 越界返回 1.0 ⇒ 1000 一致）。
//   weightStepBlocks=16 表示逐区块表；>16 表示 GUI 粗粒度群系权重网格（gs）。
//   outBlocks = Σ kern（未加权覆盖）；outWsum = Σ kern×weightMilli（加权排序分），
//   两者与 CPU planChunkCoarse 的 int32 sc 口径一致（加/乘顺序不同但整数模 2^32 结果相同）。
struct WeightedSampleRingRequest {
    Version version = Version::Java;
    int64_t worldSeed = 0;
    const int32_t* centers = nullptr;
    int count = 0;
    int k = 0;
    int kk = 0;
    const int32_t* kernel = nullptr;
    const int32_t* weightMilli = nullptr;
    int weightStepBlocks = 16;
    int weightOriginGX = 0;
    int weightOriginGZ = 0;
    int weightW = 0;
    int weightH = 0;
    int defaultWeightMilli = 1000;
};

// v3.19.x（strict-ring-gpu）：单玩家环形严格 1 格统计（GPU ring_strict_stats）。
//   与 AfkPlanner::measureStrictForCandidates 的逐格口径一致：
//     coveredBlocks = 环带 [inner, outer] 内史莱姆区块覆盖的整格数
//                     （整数格点：inner² <= dx²+dz² <= R²，含边界）；
//     coveredWeight = 同格点逐格权重之和（useBiome=false 时等于格数）；
//     coveredChunks = 区块矩形与环带相交的史莱姆区块数（含 coveredChunks 的质心不计入此接口）。
//   逐格权重 = 1:4 群系网格 weightAt(cell=(floorDiv(bx,4), floorDiv(bz,4)))，采样点
//   (cell*4, biomeSampleY, cell*4, scale=4)；GpuSession 按候选窗口调用 chunkWeights 生成
//   int64 1e9 定点网格，kernel 内按与 CPU 完全相同的 dz 升序 / dx 升序以 double 累加
//   （CPU 权重先转 float 再累加 double，kernel 同样先量化到 1e9 再转 float→double）。
struct RingStrictStatsRequest {
    Version version = Version::Java;
    int64_t worldSeed = 0;
    const int32_t* centers = nullptr; // x,z 交错（方块坐标），count*2 个 int
    int count = 0;
    int innerRadius = 0;
    int outerRadius = 128;
    bool useBiome = false;
    int javaVersionId = -1;   // GPU 群系权重仅 Java 1.18+（chunkWeights）
    int worldGenType = 0;     // 0=default/amplified, 1=large, 2=single
    int singleBiomeId = 1;
    int weightPlatform = 0;   // 0=Java, 1=Bedrock
    int biomeSampleY = 39;
    int statBands = 4;        // CPU measureStrictForCandidates 的行带数（复刻分带 double 求和顺序）
};
struct RingStrictStatsResult {
    std::vector<int64_t> coveredBlocks;
    std::vector<double> coveredWeight;
    std::vector<int32_t> coveredChunks;
};

// v3.19.x（strict-ring-gpu）：GPU 高度精修（单候选，HeightRefiner::refine 同口径）。
//   窗口 = [blockX ± (outer+neighborhood)], H=0..24；粗步长 4 → ±4 细步长 1（相邻整数格），
//   输出 bestHeight / 等高带 bandLo..bandHi / effectiveArea / coveredBlocks（与 CPU 相同 tie 规则）。
//   权重为 1:4 群系网格（biomeSampleY 可为主层 39 或 farmLayer 的 baseY+bestHeight）。
struct RingHeightGpuRequest {
    Version version = Version::Java;
    int64_t worldSeed = 0;
    int blockX = 0, blockZ = 0;
    int innerRadius = 0, outerRadius = 128, neighborhoodRadius = 0;
    bool useBiome = false;
    int javaVersionId = -1;
    int worldGenType = 0;
    int singleBiomeId = 1;
    int weightPlatform = 0;
    int biomeSampleY = 39;
    int fixedHeight = -1;   // >=0: 只在该固定高度求 2D 环带最优（= refineFixedHeightWeighted）
};
struct RingHeightGpuResult {
    bool valid = false;
    int x = 0, z = 0, bestHeight = 0, bandLo = 0, bandHi = 0;
    double effectiveArea = 0.0;
    int64_t coveredBlocks = 0;
};
// v3.19.x（strict-ring-gpu）：高度精修批处理（同一几何/邻域/固定高度；群系采样 Y 可按候选不同，
//   例如 farmLayer 的 baseY+bestHeight）。一次提交 N 个候选，权重窗口/区块/紧凑块表/评估
//   各一次 GPU launch（批量消除单候选调用的 launch 延迟）。
struct RingHeightBatchRequest {
    Version version = Version::Java;
    int64_t worldSeed = 0;
    const int32_t* centers = nullptr; // x,z 交错（方块坐标），count*2
    int count = 0;
    int innerRadius = 0, outerRadius = 128, neighborhoodRadius = 0;
    bool useBiome = false;
    int javaVersionId = -1;
    int worldGenType = 0;
    int singleBiomeId = 1;
    int weightPlatform = 0;
    int biomeSampleY = 39;                // 默认群系采样 Y
    const int* biomeSampleYByIndex = nullptr; // 可选：每候选覆盖 biomeSampleY
    int fixedHeight = -1;                 // >=0: 固定高度 2D 环带最优（refineFixedHeightWeighted）
};

// v3.18.5: exhaustive multi-farm candidate-pool top-K precomputation (GPU).
struct MultiFarmTopKRequest {
    const int64_t* scores = nullptr; // row-major [nzCount][nxCount], scores[iz*nxCount+ix]
    int nxMin = 0;                   // table x origin in 8-lattice nx units
    int nzMin = 0;
    int nxCount = 0;
    int nzCount = 0;
    const int32_t* bounds = nullptr; // 4 ints per position: minNx,maxNx,minNz,maxNz inclusive
    int positionCount = 0;
    int poolN = 0;                   // 1..32; each position must have >= poolN candidates
};

class GpuScan {
public:
    virtual ~GpuScan() = default;
    virtual bool available() const noexcept = 0;

    // v3.19.0（strict-backend）：GPU 自检。真实 GpuScanAdapter 会执行设备类型/内核/parity
    // 检查并在失败时返回 false；测试 fake 可覆盖。GUI 在把 GpuScan 注入任何搜索前调用；
    // 自检失败 = 唯一允许整次转 CPU 的入口；自检通过后运行期不再回退 CPU。
    virtual bool selfCheck(std::string* report, std::string* err) const
    {
        (void)report; (void)err;
        return true;
    }
    // 是否真实物理 GPU 设备（OpenCL CPU 设备必须为 false；由自检拒绝）。
    virtual bool isGpuDevice() const noexcept { return true; }

    // v3.16.x：任意采样中心批量算环形覆盖分数；默认不支持 → 调用方回退。
    virtual bool sampleRingScores(const struct SampleRingRequest& req, std::vector<int32_t>& out,
                                  std::string* err) const
    {
        (void)req; (void)out; (void)err;
        return false;
    }

    // v3.19.0（strict-ring-weighted）：加权环形采样（内核×逐区块/粗网格权重）。
    // 默认不支持 → 调用方回退 CPU；严格 GPU 模式下调用失败必须中止。
    virtual bool sampleRingScoresWeighted(const struct WeightedSampleRingRequest& req,
                                          std::vector<int32_t>& outBlocks,
                                          std::vector<int32_t>& outWsum, std::string* err) const
    {
        (void)req; (void)outBlocks; (void)outWsum; (void)err;
        return false;
    }

    // v3.19.x（strict-ring-gpu）：严格 1 格统计 / 高度精修（GPU，无 CPU 回退；严格模式失败即中止）。
    // 默认不支持（返回 false）⇒ 非严格模式下调用方保持 CPU 路径；严格模式必须报错。
    virtual bool ringStrictStats(const struct RingStrictStatsRequest& req,
                                 struct RingStrictStatsResult& out, std::string* err) const
    {
        (void)req; (void)out; (void)err;
        return false;
    }
    virtual bool refineRingHeight(const struct RingHeightGpuRequest& req,
                                  struct RingHeightGpuResult& out, std::string* err) const
    {
        (void)req; (void)out; (void)err;
        return false;
    }
    // 批量高度精修（同一几何/邻域/fixedHeight；per-candidate sampleY 可选）。默认不支持。
    virtual bool refineRingHeights(const struct RingHeightBatchRequest& req,
                                   std::vector<struct RingHeightGpuResult>& out,
                                   std::string* err) const
    {
        (void)req; (void)out; (void)err;
        return false;
    }

    // v3.7.6：批量计算候选中心的环带覆盖（结果写入 out，尺寸 nx*nz，行主序）。
    // 默认不支持（返回 false）⇒ 调用方回退 CPU 路径。
    virtual bool annulusCoverage(const struct AnnulusCoverageRequest& req, std::vector<int>& out,
                                 std::string* err) const
    {
        (void)req; (void)out; (void)err;
        return false;
    }
    // 扫描 w×h 矩形区域（区块坐标含边界；w,h>0），行主序、x 最快。
    // out 尺寸恰为 w*h，每字节 0/1（1=史莱姆）。与 CPU 判定逐位一致。
    // const：引擎只读使用；实现内部缓冲为可变细节。
    virtual bool scanRect(Version version, int64_t worldSeed, int minX, int minZ, int w, int h,
                          std::vector<uint8_t>& out, std::string* err) const = 0;

    // v3.7.3：Java 版打包字扫描（每 64 区块一个 64 位字，行主序，wpr = ceil(w/64)）。
    // 默认不支持（返回 false）⇒ 引擎回退 scanRect 的字节路径。回读量只有字节版的 1/8。
    virtual bool scanRectWords(Version version, int64_t worldSeed, int minX, int minZ, int w, int h,
                               std::vector<uint64_t>& out, std::string* err) const
    {
        (void)version; (void)worldSeed; (void)minX; (void)minZ; (void)w; (void)h; (void)out; (void)err;
        return false;
    }

    // v3.15.1：批量计算 8 格点阵上 256×256 加权窗口得分（多人农场 GPU 主路径）。
    // 默认不支持 → 调用方回退 CPU 逐窗口扫描。
    virtual bool windowScores(const struct WindowScoreParams& p, std::vector<int64_t>& out,
                              std::string* err) const
    {
        (void)p; (void)out; (void)err;
        return false;
    }

    // v3.19.x（strict-biome）：整网格群系权重在 GPU 上生成（Java 1.18+ multi-noise）。
    // 输出 w*h 个 int64，单位 1e9 定点；逐格等于
    //   llround(spawnWeight(biomeAtY(bx, weightY, bz, scale), platform) * 1e9)
    // 且与 MultiFarmPlanner 的 chunkWeight 回调网格逐位一致（负 biome id → 0；
    // 非正/非有限权重 → 0）。默认不支持（返回 false）；严格模式不得回退 CPU。
    virtual bool chunkWeights(const struct ChunkWeightRequest& req, std::vector<int64_t>& out,
                              std::string* err) const
    {
        (void)req; (void)out; (void)err;
        return false;
    }

    // v3.18.5：多人农场穷举候选池 top-K 预计算（GPU）。
    // 对每个位置在 bounds 给出的 8 格点阵矩形内按 score 降序、nz 升序、nx 升序
    // 取前 poolN 个候选；outIndices 为得分表 flat 索引。默认不支持 → 调用方回退 CPU。
    virtual bool multiFarmTopK(const struct MultiFarmTopKRequest& req,
                               std::vector<int64_t>& outScores,
                               std::vector<int32_t>& outIndices,
                               std::string* err) const
    {
        (void)req; (void)outScores; (void)outIndices; (void)err;
        return false;
    }


    // v3.8.4：严格图案流式匹配（默认不支持 ⇒ 引擎回退 CPU 位图路径）
    virtual bool matchPattern(const struct PatternMatchParams& p, const std::atomic<bool>& cancel,
                              std::vector<struct MatchResult>& out, std::string* err) const
    {
        (void)p; (void)cancel; (void)out; (void)err;
        return false;
    }

    // v3.10.12.11：正方形窗口预筛（按窗口覆盖率取种子，而不是按距离取最近 N 个）。
    //   默认不支持；GPU 实现按 z 带流式扫描，返回全图分散的种子。
    virtual bool prescanSeeds(const struct PrescanParams& p, const std::atomic<bool>& cancel,
                                     std::vector<PrescanSeed>& out, std::string* err) const
    {
        (void)p; (void)cancel; (void)out; (void)err;
        return false;
    }

    // H2 research: return ALL threshold windows (no per-band topK / seed separation cap).
    // Used only by the H2 certification probe; normal production keeps prescanSeeds.
    virtual bool prescanHits(const struct PrescanParams& p, const std::atomic<bool>& cancel,
                                    std::vector<PrescanSeed>& out, std::string* err) const
    {
        (void)p; (void)cancel; (void)out; (void)err;
        return false;
    }

    // ---- v3.3.3（任务书 3.1）：设备信息（供 GUI 静态预判 GPU 加速临界值） ----
    // 均为只读查询，默认实现返回空/0（未实现该接口的提供者不影响任何既有行为）。
    virtual std::string deviceName() const { return {}; }        // 如 "gfx1031 / AMD Radeon RX 6750 GRE"
    virtual uint64_t globalMemBytes() const noexcept { return 0; } // CL_DEVICE_GLOBAL_MEM_SIZE
    virtual uint32_t computeUnits() const noexcept { return 0; }   // CL_DEVICE_MAX_COMPUTE_UNITS
};

// 图案格子状态（UI 颜色）：
//   Ignore  灰色 - 不参与匹配
//   White   白色 - 要求该格不是史莱姆区块
//   Green   绿色 - 要求该格是史莱姆区块
enum class CellState : uint8_t { Ignore = 0, White = 1, Green = 2 };

// 矩形区域（含边界）
struct Rect {
    int minX = 0;
    int maxX = 0;
    int minZ = 0;
    int maxZ = 0;

    bool valid() const noexcept { return minX <= maxX && minZ <= maxZ; }
    bool contains(int x, int z) const noexcept { return x >= minX && x <= maxX && z >= minZ && z <= maxZ; }
    bool contains(const Rect& o) const noexcept
    {
        return o.valid() && minX <= o.minX && maxX >= o.maxX && minZ <= o.minZ && maxZ >= o.maxZ;
    }
    int64_t area() const noexcept { return (static_cast<int64_t>(maxX) - minX + 1) * (static_cast<int64_t>(maxZ) - minZ + 1); }
};

// 可编辑图案：rows x cols 的格子矩阵
class Pattern {
public:
    Pattern() = default;
    Pattern(int rows, int cols) : m_rows(rows), m_cols(cols), m_cells(static_cast<size_t>(rows) * cols, 0) {}

    int rows() const noexcept { return m_rows; }
    int cols() const noexcept { return m_cols; }
    bool empty() const noexcept { return m_rows <= 0 || m_cols <= 0; }

    CellState at(int r, int c) const noexcept { return static_cast<CellState>(m_cells[static_cast<size_t>(r) * m_cols + c]); }
    void set(int r, int c, CellState v) noexcept { m_cells[static_cast<size_t>(r) * m_cols + c] = static_cast<uint8_t>(v); }

    // 非灰色格数量
    int activeCount() const noexcept
    {
        int n = 0;
        for (uint8_t v : m_cells) {
            if (v != 0) ++n;
        }
        return n;
    }

    // 顺时针旋转 90 度
    Pattern rotated() const noexcept
    {
        Pattern p(m_cols, m_rows);
        for (int r = 0; r < m_rows; ++r) {
            for (int c = 0; c < m_cols; ++c) {
                // (r,c) -> (c, rows-1-r)
                p.set(c, m_rows - 1 - r, at(r, c));
            }
        }
        return p;
    }

private:
    int m_rows = 0;
    int m_cols = 0;
    std::vector<uint8_t> m_cells;
};

// 单个匹配结果（覆盖的区块范围）
struct MatchResult {
    int minX = 0; // 窗口左边界（区块坐标）
    int maxX = 0; // 窗口右边界（含）
    int minZ = 0;
    int maxZ = 0;
};


// v3.8.4：严格图案的 GPU 流式匹配参数（每个变体一次调用；行掩码长度 = cols）
// v3.10.12.11：正方形窗口预筛参数（环形/k3 预筛）
struct PrescanParams {
    Version version = Version::Java;
    int64_t worldSeed = 0;
    int minX = 0, maxX = 0, minZ = 0, maxZ = 0;   // 区块范围
    int windowSize = 15;         // 正方形窗口边长（区块）
    double minCoverage = 0.18;   // 窗口覆盖率下限（窗口内史莱姆区块数 / windowSize²）
    int bandRows = 4096;         // 每批 z 行数
    int topPerBand = 512;        // 每带最多保留多少条（用于分散到全图）
    int maxSeeds = 4000;         // 最终种子数
    int minSeparation = 16;      // 种子最小间距（区块）
    // Java-only world generation key for score-affecting biome weighting
    // (empty = default; large_biomes / single_biome:<id> isolate caches).
    std::string worldGenKey;
};

struct PatternMatchParams {
    Version version = Version::Java;
    int64_t worldSeed = 0;
    int64_t axMin = 0, axMax = -1, azMin = 0, azMax = -1;
    int rows = 0, cols = 0;
    const uint32_t* enableMasks = nullptr;   // rows 个：该行参与匹配的列
    const uint32_t* greenMasks = nullptr;    // rows 个：该行要求为史莱姆的列
    int64_t maxResults = 0;                  // 0 = 不限
    bool* outTruncated = nullptr;            // v3.14.2: GPU cap exceeded
    bool countOnly = false;                  // v3.17.1: count hits without recording positions
    uint32_t* outTotalHits = nullptr;        // countOnly: exact total hit count
};


// ---------- 搜索配置与结果 ----------

struct SearchOptions {
    Version version = Version::Java;
    int64_t worldSeed = 0; // 仅 Java 版使用

    // 搜索范围（区块坐标，含边界）
    int minX = 0, maxX = 0, minZ = 0, maxZ = 0;

    // v3.2.0：GPU 加速（可选）。非空且 available() 且区域超过阈值时，
    // 引擎用 GPU 完成判定扫描（位图结果与 CPU 完全一致）；失败自动回退 CPU。
    // 生命周期由调用者保证（搜索期间保持有效）。GUI 默认按配置自动启用/回退。
    const GpuScan* gpuScan = nullptr;
    // v3.18.x: GPU 模式必须真正使用 GPU；非空表示 GPU 已启用，任何 GPU 路径失败都终止本次搜索，
    // 不再静默回退 CPU。CPU 模式保持 gpuRequired=false，可自由使用大范围。
    bool gpuRequired = false;

    // 严格图案匹配参数
    Pattern pattern;             // 0 度朝向（UI 编辑结果）
    bool directionLocked = true; // 方向锁定：不旋转


    // 查询起点（区块坐标）
    int64_t startX = 0;
    int64_t startZ = 0;

    // v3.3.6（任务书 三/调整 3）：实时命中计数，供 GUI 进度流水显示「找到 N 个」。
    // 引擎在记录每个命中时以 relaxed 原子自增；为空表示不统计。
    // 语义：至今记录到的命中数（TopN 容量截断时可能略多于最终显示条数）——
    // 只做展示，**不参与任何判定**，因此不影响结果集合与性能基准。
    std::atomic<int64_t>* liveMatches = nullptr;

    // v3.3.7（任务书 P0-3）：真实已扫描区块计数（累计值）。
    // 扫描填充循环按行累加（分块路径下跨块累计），GUI 用它显示「扫描 N/M 区块（xx%）」，
    // 与进度百分比同源 —— 为空表示不统计。**只做展示，不参与任何判定**。
    std::atomic<int64_t>* liveScanned = nullptr;

    // v3.3.7.2（任务书 1.2）：本次搜索的**引擎口径总扫描量**（与 liveScanned 同单位）。
    // 经典路径 = W×H；分块路径 = plan.totalDataEvals × W（含块间重叠行）。
    // GUI 必须用它当分母，否则「已扫描/总量」会因分母口径不同而算出 >100%。
    // 引擎在计划确定后立刻写入（早于第一次进度回调）；为空表示不公开。
    std::atomic<int64_t>* liveTotal = nullptr;


    // 结果筛选
    int64_t targetCount = 50;    // 显示最近 N 个
    bool stopAtTarget = false;   // 达到目标数量即停止（数学保证为全局最近 N）
    bool smartRange = false;     // 智能范围限定：以查询起点为中心由近及远扫描/匹配

    // 并行与缓存
    int threads = 0;                 // 0 = 自动（全部核心）
    bool useCache = false;           // 使用基岩版缓存（仅 Bedrock 有效）
    // v3.4.13（任务书第 2/3 步的连锁反应修复）：**工作线程读缓存时必须持有这把锁**。
    //   构建模式下归并线程在写缓存（ensureRange 会重分配 ranges/bitmaps，m_outliers 会被 swap），
    //   而 runImpl 的「缓存命中填充」会在工作线程里读这些结构 ⇒ 数据竞争：
    //   块数 2 → 47 后窗口被放大，实测 6 次里 2 次 0xC0000005 崩溃；
    //   更隐蔽的是「声明已登记、位图尚未置位」的中间态会被读到（会写坏缓存结论）。
    //   分块路径把 cacheMu 传进来（仅构建模式，此时确实存在并发写者）；
    //   读到的行数据会**拷贝**到工作线程自己的缓冲，避免持锁外使用指针。
    //   为 nullptr 时（普通搜索 / 经典路径）不产生任何锁开销。
    std::mutex* cacheReadMu = nullptr;
    // v3.4.13（第 3 步几何改小的配套）：构建模式下**本块不负责收集**的尾部行区间（z 闭区间）。
    //   块的数据域末尾 hMax-1 行属于**下一块**的锚点行域；若本块也收集，同一个史莱姆区块会被
    //   两份条目分别计入（先到的找不到 range ⇒ 进 outliers，后到的置位）⇒ entryCount 虚高且
    //   随归并顺序波动（实测 ±224 条）。末块没有「下一块」⇒ 区间留空（skipZ0 > skipZ1），
    //   其尾部行照旧收集（成为 outliers，与旧行为一致）。
    int collectSkipZ0 = 0;
    int collectSkipZ1 = -1;
    const CacheManager* cache = nullptr; // 缓存只读句柄（生命周期由调用者保证）
    // v3.12.3：基岩版搜索的分带缓存加载器。非空时引擎按 band 调用、
    // 每次返回只包含该 band 相交 pack 的 CacheManager；band 结束即释放。
    using CacheBandLoader = std::function<std::shared_ptr<CacheManager>(const Rect& band)>;
    CacheBandLoader cacheBandLoader;
    // 仅读元数据的快速提示：band 是否可能与缓存相交（用于缓存优先排序）。
    std::function<bool(const Rect& band)> cacheBandMayCover;
    int cacheBandSize = 8192; // 每个核心 band 的边长（区块，与固定 pack 覆盖一致）
    // v3.1.2：分块路径的增量缓存写入（每块完成即合并，避免整图收集导致缓存为空/内存爆炸）
    CacheManager* cacheWrite = nullptr; // 可与 cache 为同一对象；仅分块路径使用
    int64_t cacheBudgetBytes = 0;       // >0：每次合并后按此预算丢弃最旧分块覆盖声明
    // v3.3.7.2（任务书步骤 3 / P0-C）：缓存写入**准入控制**。
    // 分块路径按「已收集条目 vs 预算条目」判断本次范围是否值得写缓存；一旦超限，
    // 后续分块只读缓存、不再收集条目，也不再登记其范围（覆盖声明因此保持正确）。
    bool cacheWriteDisabled = false;

    // v3.3.9（任务书 1.1）：**缓存构建模式** —— 只做史莱姆判定 + 写缓存，不做匹配（唯一可写缓存的模式）。
    //   调用方需设置：version=Bedrock、useCache=true、cache=cacheWrite=目标缓存、cacheBudgetBytes=容量上限。
    //   引擎行为：强制走分块路径（内存有界）；整块已被缓存覆盖 ⇒ 跳过（中断续传）；
    //             达到容量上限 ⇒ 立即停止（out.hitCacheBudget=true），不做「边写边丢」。
    bool buildMode = false;
    std::atomic<int64_t>* liveRecorded = nullptr;       // 本次新判定并写入的区块数（构建模式进度用）
    std::atomic<int64_t>* liveSkippedCovered = nullptr; // 因缓存已覆盖而跳过的区块数（续传进度用）
    // v3.3.9（任务书 1.4）：进度区分「缓存扫描」与「新扩展扫描」——0 = 正在判定新区块，1 = 正在从缓存直取
    std::atomic<int>* livePhase = nullptr;
    // v3.3.9（任务书 2.1）：内存上限（字节；0 = 自动。设置栏 → 分块位图预算/并发收敛）
    int64_t memBudgetBytes = 0;
    // v3.14.3: host RAM reserved for GPU hit/readback staging (0 = engine default).
    int64_t gpuHostBudgetBytes = 0;
    // v3.3.9（任务书 2.2）：CPU 占用率上限（10~100；100 = 不限。GUI 据此收敛生效线程数）
    int cpuLimitPercent = 100;

    Rect region() const noexcept { return Rect{ minX, maxX, minZ, maxZ }; }
};

struct SearchStats {
    int64_t scannedChunks = 0;      // 扫描（含缓存命中/计算）区块总数
    int64_t windowsEvaluated = 0;   // 匹配窗口数
    double scanMs = 0.0;            // 扫描耗时（毫秒）
    double matchMs = 0.0;           // 匹配耗时（毫秒）
    double totalMs = 0.0;           // 总耗时（毫秒，分带缓存时包含缓存准备）
    double cacheLoadMs = 0.0;       // 分带缓存准备耗时（毫秒）
    // v3.3.8（任务 6 / E3）：填充阶段独立计时（扫描/史莱姆判定 + 置位）
    double fillMs = 0.0;
    int threadsUsed = 1;
};

// v3.1.1：整图级搜索的耗时估算（基于当前机器实测速率与分块计划）
struct SearchEstimate {
    bool ok = false;         // 估算是否可用（样本区域过小时失败）
    int64_t areaChunks = 0;  // 请求区域区块总数
    int64_t evalChunks = 0;  // 实际需判定的区块数（含分块重叠，≥ areaChunks）
    int64_t windows = 0;     // 匹配窗口总数
    double scanRate = 0.0;   // 实测扫描速率（区块/秒，单线程基准）
    double matchRate = 0.0;  // 实测匹配速率（窗口/秒）
    double scanWallSec = 0.0;   // 预计扫描耗时（并行分块）
    double matchWallSec = 0.0;  // 预计匹配耗时（并行分块）
    double totalSec = 0.0;      // 预计总耗时
    int chunkConcurrency = 1;   // 分块并行数
    int chunkRows = 0;          // 每块数据行数（含重叠）
    bool calibrated = false;    // 是否使用了本机同配置实测校准
    int sampleCount = 0;        // 估算使用的样本区域数
};

// v3.14.4: approximate hit count before a run, for the high-hit warning.
struct HitEstimate {
    bool ok = false;
    int64_t candidateWindows = 0;
    int64_t sampledWindows = 0;
    int64_t sampleHits = 0;
    int64_t estimatedHits = 0;
    double hitRate = 0.0;
};

struct SearchOutcome {
    bool ok = false;                 // 是否成功（失败时 error 有内容）
    bool cancelled = false;          // 是否被取消
    bool stoppedEarly = false;       // 是否因达到目标数量提前结束匹配
    // v3.3.7（任务书 P0-1，B 方案）：分块路径中因「不可能更优」而被跳过的分块数
    // （>0 表示跨块剪枝生效；结果仍为全局最近 N）
    int64_t chunksPruned = 0;
    // v3.9.10（过程可视化）：GPU 实际使用情况与回退原因（只做展示，不参与判定）
    bool gpuScanUsed = false;        // 扫描阶段是否真的用了 GPU
    bool gpuMatchUsed = false;       // 匹配阶段是否真的用了 GPU 流式
    std::string gpuFallbackReason;   // 非空 = GPU 尝试失败并回退 CPU 的原因
    bool cacheHandledIncrementally = false; // v3.1.2：分块路径已在引擎内按块合并缓存
    bool chunkedPath = false;               // v3.3.7.2：本次是否走了分块路径（性能汇总/日志用）
    // v3.3.8（任务 3+5 第 3 步）：整区命中缓存位图 ⇒ 填充阶段整段跳过（不再逐区块判定）
    bool cacheFillSkipped = false;
    int64_t cacheHitPoints = 0;             // 因缓存位图而省掉的填充点数（W×H 累计）
    // v3.3.8（任务 4：缓存优先 + 命中即停）：启用提前停止时是否改为「缓存覆盖块优先」的处理顺序，
    // 以及被归入优先组的块数（>0 表示缓存优先排序生效）
    bool cacheFirstOrder = false;
    int64_t cacheFirstChunks = 0;
    // v3.3.8.1（任务书 1.1）：缓存优先阶段凑够目标数后「立即停」（不再扫描未覆盖区）是否触发
    bool cacheFirstStopped = false;
    // v3.3.9（任务书 1.1）：缓存构建模式 —— 是否因达到缓存容量上限而停止、以及跳过了多少「已缓存」区块
    bool hitCacheBudget = false;
    bool truncated = false;          // GPU 命中上限被触发（当前仍会回退 CPU 保证完整）
    int64_t gpuRowsResumed = 0;      // GPU 扫描失败后，CPU 回退沿用的完整行数
    int64_t buildSkippedChunks = 0;
    std::string error;               // 校验/运行错误信息（中文，可直接展示）

    std::vector<MatchResult> results; // 按距离升序、最近 targetCount 个
    int64_t totalFound = 0;           // 匹配到的总窗口数（early stop 时为已确认数量）
    std::vector<std::pair<int, int>> newCacheChunks; // 本次新计算出的史莱姆区块（Bedrock + 缓存模式）
    SearchStats stats;
};

// 进度回调（在工作线程内被调用，须线程安全）
// fraction: 0~1（扫描约占 0~0.75，匹配 0.75~1）
// scanning: 当前是否处于扫描阶段（匹配阶段无速度概念）
// chunksPerSec/etaSec 仅在扫描阶段有效
using ProgressFn = std::function<void(double fraction, bool scanning, double chunksPerSec, double etaSec)>;

// ---------- 引擎 ----------

class SlimeEngine {
public:
    // ---- 单区块判定（公开，便于单元测试/复用） ----
    // v3.10.10.1：基岩版整行批量判定（复用 AVX2 批量 MT19937）
    static void fillSlimeRowBedrock(int cz, int cx0, int n, uint8_t* out) noexcept;

    static bool isSlimeChunk(Version v, int64_t worldSeed, int chunkX, int chunkZ) noexcept;
    static bool isSlimeChunkJava(int64_t worldSeed, int chunkX, int chunkZ) noexcept;
    static bool isSlimeChunkBedrockMT(int chunkX, int chunkZ) noexcept;

    // v3.5.15：整行批量判定（Java）—— out[i] = isSlimeChunkJava(seed, cx0 + i, cz)，i ∈ [0, n)。
    //   行基座只算一次、循环体内没有 std::function 间接调用，规划器的占用图快数倍。
    static void fillSlimeRowJava(int64_t worldSeed, int cz, int cx0, int n, uint8_t* out) noexcept;

    // v3.15.5（单人农场 CPU 精确性能研究）：整行批量判定的 64 位打包版本。
    //   outWords[w] 的 bit i = isSlimeChunkJava(seed, cx0 + w*64 + i, cz)；尾字高位清零。
    //   AVX2 可用时复用 fastjava 16-lane 内核（与标量逐位一致），一次 16 区块；
    //   不可用时逐区块标量填充，结果相同。调用方只需 words = ceil(n/64) 个 64 位字。
    static void fillSlimeRowJavaWords(int64_t worldSeed, int cz, int cx0, int n,
                                      uint64_t* outWords) noexcept;

    // ---- 主入口：执行一次完整搜索 ----
    // cancel：取消标志（外部置 true 后尽快退出，不保存部分结果）
    // progress：进度回调，可为空
    // 内部将 omp_set_num_threads(options.threads)
    void run(const SearchOptions& options,
             const std::atomic<bool>& cancel,
             const ProgressFn& progress,
             SearchOutcome& out) const noexcept;

    // v3.12.3：分带缓存搜索。按 cacheBandSize 切分区域，每带临时加载缓存，
    // 用 halo 保证边界结果不丢，合并后按原排序/目标数截断。
    void runBanded(const SearchOptions& options,
                   const std::atomic<bool>& cancel,
                   const ProgressFn& progress,
                   SearchOutcome& out) const noexcept;

    // v3.1.1：估算一次搜索的耗时（含整图分块模式），不修改任何状态
    static bool estimateSearch(const SearchOptions& options, int threads, SearchEstimate& out) noexcept;
    // v3.15.x：记录一次已完成搜索的实测速率，供同配置后续估算校准。
    static void recordActualTiming(const SearchOptions& options, const SearchStats& stats,
                                   bool gpuScanUsed = false) noexcept;
    // v3.15.x：跨进程保存/恢复同配置校准表（TSV；由 GUI 写入 app 数据目录）。
    static std::string exportTimingCalibration();
    static void importTimingCalibration(const std::string& text);
    // v3.15.x：耗时模型键（也用于预测/实际误差遥测）。
    static std::string timingFeatureKey(const SearchOptions& options, int threads, bool gpuScanUsed);
    // v3.14.4: deterministic stratified sampling estimate of the total hit count.
    static HitEstimate estimateHits(const SearchOptions& options, int maxSamples = 256) noexcept;


    // ---- 引擎级校验（返回空串表示通过）----
    static std::string validate(const SearchOptions& o) noexcept;

private:
    // allowChunk=false 时强制单次完整位图（分块内部的子调用）
    void runImpl(const SearchOptions& options,
                 const std::atomic<bool>& cancel,
                 const ProgressFn& progress,
                 SearchOutcome& out,
                 bool allowChunk) const noexcept;
    // 整图/超大区域：按 z 分块（有界内存），块内走经典路径，并行执行
    void runChunked(const SearchOptions& options,
                    const std::atomic<bool>& cancel,
                    const ProgressFn& progress,
                    SearchOutcome& out) const noexcept;
};
} // namespace slime
