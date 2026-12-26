// v3.15.0：多人农场核心（近似/anytime）实现。
//
// 说明：
// - Java 现代版：主世界入口 → 下界单方块传送门，下界 16 格搜索半径；
//   因此一个传送门对应主世界约 256×256 窗口。这里按 [center-128, center+127] 的半开窗口建模。
// - 所有候选中心必须落在 8 格点阵上（Nether 整数坐标 ×8）。
// - 得分按 1×1 方块：窗口并集 ∩ 史莱姆区块 ∩ 权重>0；权重先量化到 1e9 定点，
//   保证同分比较是精确整数。
// - 小方形按方形海螺轨迹从搜索中心向外移动；用户只给大小，位置由本模块选择。
// - 时间预算内做启发式搜索；取消/超时返回当前已知最优。工具人数量为近似最优。
//
// v3.15.x（perf-multi-farm）：多核加速
// - 启动阶段把史莱姆位图、区块权重网格、GPU 窗口得分全部物化为只读数组，搜索期间不再
//   触碰任何回调/缓存/哈希表；
// - 每个小方形位置的评估（候选枚举、单窗口预筛、K 点局域交换、并集评分）抽成只读输入的
//   纯任务；原先在循环里反复分配的 gridCellWeight/掩码/并集缓冲搬进每线程复用的
//   PositionWorkspace，互不共享；
// - 逐环（方形海螺的每一圈）把位置静态分配给有界线程池（std::thread）并发计算，主线程
//   按海螺顺序归并结果并串行触发 progress/onBest 回调 —— 因此不限时搜索结果与单线程
//   逐位一致（同一最优分、同分方案顺序一致）；
// - 取消/时间预算通过原子停止位向所有工作线程传播；超时/取消只丢弃未完成位置，已完成的
//   位置仍按顺序归并，最终至少保留中心初始解，结果永不为空；
// - threads=1 或位置总数很小时走原始串行路径；SLIME_MULTI_SERIAL=1 可强制串行，
//   用于对照测试。
//
// v3.15.2（brute 研究）：保最优性（结果逐位不变）的精确加速 + 可证明上界剪枝。
// 理论/实验/全图投影见 docs/research/3.15.2/brute_pruning.md；实现件在 MultiFarmPrune.h。
// - 无 GPU 窗口得分时，启动阶段用二维可分离前缀和一次算出同一张 8 格点阵 256×256 窗口
//   得分表（整数运算，与 GPU/逐窗口 CPU 逐位同值），搜索期单窗口得分 O(1)；
// - K ≤ 8 时局部交换的并集评分改为「8 格微格前缀和 + 容斥」精确 O(2^K) 矩形查询，
//   与掩码 OR 路径逐位同值；同时跳过掩码/网格物化；
// - 可证明上界剪枝：满覆盖区域上界（候选扫描前、O(1)）+ top-K 单窗口和上界（池构建后），
//   仅当上界严格小于当前已接受最优分时跳过该位置 ⇒ 不改变最优分与同分方案集合；
// - 受控开关 SLIME_MULTI_PRUNE：0=旧路径，1=全部（默认），2=仅窗口表，3=窗口表+容斥。
//
// v3.19.0（strict-backend，gpuRequired=true）：
// - 严格单后端：必须提供已通过自检的 GPU 后端；GPU 位图、GPU 群系权重网格
//   （v3.19.x strict-biome）、GPU 窗口得分表、GPU 候选池 top-K、GPU 局域交换（v3.19.y
//   strict-mf-local）五个阶段必须全部成功并覆盖全部位置。任何阶段门禁/失败 → ok=false，
//   error 形如 "strict GPU mode: <stage> failed: <reason>"（stage = backend / bitmap /
//   biome-weight / window-score / candidate-pool / local-search），绝不回退 CPU 候选扫描/
//   前缀和评分/位图/权重回调。
// - 消除的门禁：GPU 候选池不再限制位置数（旧 400000）与池条目数（旧 6000000），按环/按批
//   （chunk）调用 multiFarmTopK；SLIME_MULTI_NO_GPU_TOPK 与 SLIME_MULTI_PRUNE 在严格模式被
//   忽略；低显存/大范围不再跳过位图或窗口得分：位图按行带、窗口得分表按 2D 块在 GPU 上分块
//   计算并拼回（仅用现有 scanRectWords / windowScores 接口）；候选池 top-K 覆盖全部位置时
//   跳过 CPU frame/RMQ 构建（省掉 8B/候选复制与 RMQ 建树）。
// - v3.19.y（strict-mf-local）：池上限由 32 扩到 64（K<=16 可用），并新增
//   multi_farm_micro_prefix_rows/_cols + multi_farm_local_search：严格模式下微格前缀由 GPU
//   从位图/权重构建，每位置的贪心交换（两趟、si/ci 升序、仅 v>best 提交）与精确并集评分
//   （扫描线分解为互不相交矩形 + 前缀查询；K<=8 与 K>8 同一算法、逐位精确）全部在 GPU 上
//   完成。CPU 不再构建 microPrefix；严格模式仍保留：fullCoverPrefix 构建 + 上界剪枝判定
//   （必须与 CPU 串行逐位同计数）、初始固定解的 buildScoreMap、候选池/局域结果的轻量校验与
//   offer 合并、史莱姆位图展开、最终 plan 的 buildScoreMap + 挂机点覆盖率后处理。
// - 仍是 CPU 的阶段（没有对应 GPU 内核；不属于失败回退）：上界剪枝、史莱姆位图展开 /
//   位图行带拼装、初始固定解与最终 buildScoreMap、挂机点覆盖后处理（工具人贪心）。
//   群系权重不再属于 CPU 阶段：严格模式由 GpuScan::chunkWeights（Java 1.18+ multi-noise）生成。
// - 仍保留的已知门禁（现有 GPU 内核无法表达，严格模式直接报 candidate-pool 错误并给原因，
//   不回退 CPU）：候选点阵 > kMaxCandidates=20000（CPU 距离预筛；top-K 内核只接受每个位置
//   一个矩形 bounds，无法表达圆盘候选集）与 poolN > 64（K>16）。需要 per-position candidate
//   mask / 距离阈值内核才能让大 scatter 也全 GPU。
// - 测试/调优钩子：SLIME_MULTI_GPU_TOPK_BATCH = 单次 multiFarmTopK 调用的池条目上限
//   （默认 1<<18；只影响分批，不改变后端/语义）。

#include "core/MultiFarmPlanner.h"

#include "core/BiomeMap.h"
#include "core/MultiFarmGpuWeights.h"
#include "core/MultiFarmFastPlanner.h"
#include "core/MultiFarmGpuLimits.h"
#include "core/MultiFarmPrune.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <limits>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// windows.h 传统上把 small 定义成 char；本文件的 SmallRect 等标识符会因此被宏破坏。
#ifdef small
#undef small
#endif
#endif

namespace slime {

// v3.15.2（sim-upper）：Welford 流式统计（O(1) 内存，无样本向量）。
void MultiFarmScoreStats::add(double x)
{
    if (!std::isfinite(x)) return;
    ++sampleCount;
    const double delta = x - mean;
    mean += delta / static_cast<double>(sampleCount);
    m2 += delta * (x - mean);
}

double MultiFarmScoreStats::variance() const
{
    if (sampleCount < 2) return 0.0;
    const double v = m2 / static_cast<double>(sampleCount - 1);
    return (std::isfinite(v) && v > 0.0) ? v : 0.0;
}

double MultiFarmScoreStats::stddev() const
{
    return std::sqrt(variance());
}

namespace {

constexpr int kWindowHalf = 128;       // 主世界窗口半边长（block）
constexpr int kWindowSide = kWindowHalf * 2;
constexpr int kChunk = 16;
constexpr int64_t kWeightScale = 1000000000LL;
constexpr int kMaxTiePlans = 20;
constexpr int kMaxCandidates = 20000;  // 候选过多时的预筛上限（与原实现一致）
constexpr int kMaxWorkerThreads = 256;
constexpr int64_t kPositionWavePickBudget = 1LL << 20;  // 每批最多缓存约 8MB 选中点
constexpr int64_t kWorkspaceMemoryBudget = 512LL * 1024 * 1024;  // 所有工作线程暂存上限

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

int64_t chunkKey(int cx, int cz)
{
    return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
}

struct ChunkMask {
    std::array<uint64_t, 4> w{ 0, 0, 0, 0 };
};

struct ScoreMap {
    std::unordered_map<int64_t, ChunkMask> masks;
    int64_t score = 0;
};

struct SlimeBits {
    bool valid = false;
    bool gpu = false;
    int minCX = 0;
    int minCZ = 0;
    int w = 0;
    int h = 0;
    int wpr = 0;
    std::vector<uint64_t> words;

    bool at(int cx, int cz) const
    {
        if (!valid) return false;
        const int lx = cx - minCX;
        const int lz = cz - minCZ;
        if (lx < 0 || lz < 0 || lx >= w || lz >= h) return false;
        return ((words[static_cast<size_t>(lz) * wpr + (lx >> 6)] >> (lx & 63)) & 1ULL) != 0;
    }
};

struct SmallRect {
    int minX = 0, minZ = 0, maxX = 0, maxZ = 0;
};

struct Candidate {
    int nx = 0, nz = 0;
    int cx = 0, cz = 0;
    int64_t singleScore = 0;
};

// 只保存“下界整数坐标”的选中候选点：cx/cz 恒等于 nx*8/nz*8，可在归并时重建。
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

// 每个工作线程独占的位置级临时缓冲。原实现每个小方形都重新分配这些容器
// （unionMasks 可达数百 KB），并发时既慢又会争抢堆；这里改为线程内复用。
struct PositionWorkspace {
    std::vector<Candidate> candidates;      // 当前小方形的所有候选中心
    std::vector<int> selection;             // 现行 K 点选择
    std::vector<int> trial;                 // 交换试算缓冲（复用分配）
    std::vector<char> inSelection;          // 候选是否已被选中
    std::vector<int64_t> gridCellWeight;    // 小方形固定网格上的史莱姆权重
    std::vector<CandidateMaskRef> maskRefs; // 候选 → 窗口掩码模板引用
    std::vector<ChunkMask> unionMasks;      // 并集临时掩码
    std::vector<uint32_t> unionStamp;       // 并集临时掩码的 generation 标记
    std::vector<int> unionTouched;          // 本轮写过的格点下标
    uint32_t unionGeneration = 0;
    std::vector<int64_t> rowMaxScore;       // v3.17.1: per-row max score scratch
    std::vector<int> rowOrder;              // v3.17.1: rows sorted by max score
    std::vector<int> candRowLo;             // v3.17.2: selected candidate x interval low
    std::vector<int> candRowHi;             // v3.17.2: selected candidate x interval high
    std::vector<Candidate> boundaryScratch; // v3.17.2: distance-threshold boundary
    std::vector<PickedCenter> serialPicks;  // 串行路径的选中点暂存
};

// 一个位置的全部结果；valid=false 表示该位置被跳过/被取消/超时中断。
struct PositionResult {
    bool valid = false;
    bool pruned = false;   // v3.15.2（brute）：被可证明上界剪枝（必然进不了最优/同分集合）
    SmallRect small{};
    int64_t score = 0;
    int32_t pickCount = 0;
};

// 仅在开启 SLIME_MULTI_PROFILE 时累计；按工作线程分别累加，最后求和。
struct WorkerStats {
    int64_t candidateUs = 0;
    int64_t maskUs = 0;
    int64_t scoreUs = 0;
};

// 跨线程的取消/超时停止信号。所有字段为原子量，读多写少。
struct SearchAbort {
    const MultiFarmOptions* opts = nullptr;
    int64_t startMs = 0;
    std::atomic<bool> cancelSeen{ false };
    std::atomic<bool> timeSeen{ false };
    std::atomic<bool> stop{ false };

    bool check()
    {
        if (stop.load(std::memory_order_relaxed)) return true;
        if (opts->cancel && opts->cancel->load(std::memory_order_relaxed)) {
            cancelSeen.store(true, std::memory_order_relaxed);
            stop.store(true, std::memory_order_relaxed);
            return true;
        }
        if (opts->timeBudgetMs > 0 && nowMs() - startMs >= opts->timeBudgetMs) {
            timeSeen.store(true, std::memory_order_relaxed);
            stop.store(true, std::memory_order_relaxed);
            return true;
        }
        return false;
    }
};

// 线程池与主线程之间的一圈（或一批）位置任务。
struct WaveShared {
    std::mutex mutex;
    std::condition_variable cvWork;
    std::condition_variable cvDone;
    uint64_t generation = 0;
    bool stop = false;
    int pending = 0;
    std::atomic<int> nextIndex{ 0 };
    const SmallRect* positions = nullptr;
    int positionCount = 0;
    std::vector<PositionResult>* results = nullptr;
    PickedCenter* picks = nullptr;
    // v3.18.5：GPU 预计算的每位置候选池（[gpuPoolN] 个，已按 betterSingle 排序）；nullptr = CPU 扫描。
    const Candidate* gpuPools = nullptr;
    int gpuPoolN = 0;
    // v3.19.y（strict-mf-local）：GPU 预计算的每位置局域交换结果（nullptr = CPU 局域交换）。
    // gpuLocalScores[i] = 位置 i 的最终并集得分；gpuLocalPickSlots[i*gpuLocalPick + j] = 选中池槽。
    const int64_t* gpuLocalScores = nullptr;
    const int32_t* gpuLocalPickSlots = nullptr;
    int gpuLocalPick = 0;
    std::exception_ptr workerException;
    bool hasException = false;
};

bool cancelled(const MultiFarmOptions& o)
{
    return o.cancel && o.cancel->load(std::memory_order_relaxed);
}

// 线程数解析：opts.threads（0=自动）→ 环境变量覆盖（测试/基准用）。
int resolveMultiFarmThreads(const MultiFarmOptions& opts)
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

} // namespace

MultiFarmEstimate estimateMultiFarmTime(int searchHalf, int scatterHalf, int portalCount)
{
    MultiFarmEstimate e;
    if (searchHalf <= 0 || scatterHalf <= 0 || scatterHalf > searchHalf || portalCount <= 0) return e;
    const int freeHalf = searchHalf - scatterHalf;
    const int rings = freeHalf / 8;
    e.smallSquareCount = 1 + 4LL * rings * (rings + 1LL);
    const double candPerSmall = static_cast<double>((scatterHalf / 4 + 1));
    const double candidates = candPerSmall * candPerSmall;
    const int pick = portalCount;
    const int pool = (std::max)(pick + 8, pick * 4);
    const double kPool = static_cast<double>(pick) * pool;
    // 回归自本机 4 组实测（K=2/4/6/8，scatter=64/128/192/256），单位为微秒/小方形。
    const double perSmallUs = 38.39 + 0.005 * candidates + 0.8326 * kPool - 0.0273 * kPool * pick;
    const double sec = static_cast<double>(e.smallSquareCount) * (std::max)(35.0, perSmallUs) / 1e6;
    e.ok = true;
    e.seconds = sec;
    e.lowSeconds = sec * 0.75;
    e.highSeconds = sec * 1.35;
    return e;
}

MultiFarmEstimate estimateMultiFarmTime(int searchHalf, int scatterHalf, int portalCount,
                                        MultiFarmSearchMode mode)
{
    // v3.15.x：快速全图档使用「粗采样 + 细化」的样本数模型；精确档沿用原回归公式。
    if (mode == MultiFarmSearchMode::FastFullMap)
        return estimateMultiFarmFastTime(searchHalf, scatterHalf, portalCount);
    return estimateMultiFarmTime(searchHalf, scatterHalf, portalCount);
}

MultiFarmEstimate estimateMultiFarmTime(int searchHalf, int scatterHalf, int portalCount,
                                        MultiFarmSearchMode mode, int threads,
                                        int64_t timeBudgetMs)
{
    // v3.15.2：展示用估计。快速档直接使用本轮小时预算规划；精确档以串行回归为基线，
    // 按线程数折算并行收益并加固定启动成本。该函数只影响 UI 文案，不参与规划决策。
    if (mode == MultiFarmSearchMode::FastFullMap)
        return estimateMultiFarmFastTime(searchHalf, scatterHalf, portalCount, timeBudgetMs);
    MultiFarmEstimate e = estimateMultiFarmTime(searchHalf, scatterHalf, portalCount);
    if (!e.ok) return e;
    int n = threads > 0 ? threads : 8;
    if (n < 1) n = 1;
    if (n > 64) n = 64;
    // 12 线程实测 3.15.1 精确档约 5.4x；brute 档还会进一步加速。保守取 1+0.55*(n-1)，上限 6.5。
    double speedup = 1.0 + static_cast<double>(n - 1) * 0.55;
    if (speedup > 6.5) speedup = 6.5;
    const double fixed = 0.15;
    e.seconds = e.seconds / speedup + fixed;
    e.lowSeconds = e.lowSeconds / speedup + fixed * 0.5;
    e.highSeconds = e.highSeconds / speedup + fixed * 1.5;
    if (e.lowSeconds > e.seconds) e.lowSeconds = e.seconds * 0.75;
    if (e.highSeconds < e.seconds) e.highSeconds = e.seconds * 1.35;
    return e;
}

MultiFarmResult planMultiFarm(const MultiFarmOptions& opts)
{
    // v3.15.x：算法档位分派。快速全图档完全独立实现（不预计算全范围栅格）。
    if (opts.mode == MultiFarmSearchMode::FastFullMap) return planMultiFarmFast(opts);

    const int64_t startMs = nowMs();
    MultiFarmResult result;
    result.error.clear();
    result.cancelled = false;
    result.complete = false;
    result.gpuRequested = opts.gpu != nullptr;
    result.gpuUsed = false;
    result.gpuScoreUsed = false;
    result.gpuStrict = opts.gpuRequired;

    auto fail = [&](const char* why) {
        result.ok = false;
        result.error = why ? why : "multi farm planning failed";
        result.elapsedMs = nowMs() - startMs;
        return result;
    };
    // v3.19.0（strict-backend）：严格模式失败统一入口 —— error 必须带 stage 与原因，
    // 便于 GUI/日志直接展示；此时不会产出任何 CPU 回退的 ok 结果。
    auto failStage = [&](const char* stage, const std::string& why) {
        result.ok = false;
        result.error = std::string("strict GPU mode: ") + stage + " failed: " + why;
        result.elapsedMs = nowMs() - startMs;
        return result;
    };

    if (opts.version != Version::Java) return fail("multi farm is Java-only");
    // v3.15.5（AFK 最小玩家数覆盖）：锁定 Java 1.18+ 几何（平台 Y=-63、假人 Y=-38、圆盘
    // 半径 sqrt(128²-25²)）。更早版本世界最低层不是 -64，锁定几何不成立 ⇒ 直接拒绝，
    // 不启动工作线程、不消耗时间预算。GUI 入口另行提示（此处仅兜底）。
    if (opts.javaVersionId >= 0 && !isJavaVersion118OrLater(opts.javaVersionId))
        return fail("multi farm requires Java 1.18+ (selected map version is too old)");
    if (!opts.isSlimeChunk || !opts.chunkWeight) return fail("missing callbacks");
    if (opts.searchHalf <= 0 || opts.scatterHalf <= 0 || opts.scatterHalf > opts.searchHalf)
        return fail("invalid square sizes");
    if (opts.portalCount <= 0) return fail("invalid portal count");
    const int freeHalf = opts.searchHalf - opts.scatterHalf;
    if (freeHalf < 0) return fail("small square cannot fit in big square");
    // v3.15.2（审计修复）：lattice² 在大 scatterHalf 下超过 32 位（有符号溢出 UB），
    // 会让合法输入被误判为「too many portal points」；点阵总数按 64 位计算。
    {
        const int64_t lattice = (2 * static_cast<int64_t>(opts.scatterHalf)) / 8 + 1;
        if (static_cast<int64_t>(opts.portalCount) > lattice * lattice)
            return fail("too many portal points");
    }

    // v3.19.0（strict-backend）：严格模式下 GPU 自检已通过，运行期任何 GPU 阶段都不得回退
    // CPU。这里先拦下「没有 GPU / GPU 不可用」；后续位图、窗口得分、候选池 top-K 三个
    // 阶段各自失败时同样直接返回带 stage 的错误。
    const bool gpuStrict = opts.gpuRequired;
    if (gpuStrict && !opts.gpu)
        return failStage("backend", "no GPU backend provided (gpuRequired=true)");
    if (gpuStrict && !opts.gpu->available())
        return failStage("backend", "GpuScan::available() returned false");

    // 区块范围：大方形 + 窗口外扩，供可选 GPU 位图与权重缓存使用。
    const int64_t rawMinX = static_cast<int64_t>(opts.centerX) - opts.searchHalf - kWindowHalf;
    const int64_t rawMaxX = static_cast<int64_t>(opts.centerX) + opts.searchHalf + kWindowHalf;
    const int64_t rawMinZ = static_cast<int64_t>(opts.centerZ) - opts.searchHalf - kWindowHalf;
    const int64_t rawMaxZ = static_cast<int64_t>(opts.centerZ) + opts.searchHalf + kWindowHalf;
    if (rawMinX < std::numeric_limits<int>::min() / 2 || rawMaxX > std::numeric_limits<int>::max() / 2 ||
        rawMinZ < std::numeric_limits<int>::min() / 2 || rawMaxZ > std::numeric_limits<int>::max() / 2)
        return fail("search range too large");

    const int minCX = floorDiv(static_cast<int>(rawMinX), kChunk);
    const int maxCX = floorDiv(static_cast<int>(rawMaxX), kChunk);
    const int minCZ = floorDiv(static_cast<int>(rawMinZ), kChunk);
    const int maxCZ = floorDiv(static_cast<int>(rawMaxZ), kChunk);
    const int64_t cw = static_cast<int64_t>(maxCX) - minCX + 1;
    const int64_t ch = static_cast<int64_t>(maxCZ) - minCZ + 1;
    if (cw <= 0 || ch <= 0) return fail("empty chunk range");
    // v3.15.2（audit）：精确档需要全范围 chunk 位图/权重/前缀表，O(range²) 内存。
    // 超大范围（例如 Java 全图）不是“算得慢”，而是启动即不可分配；在触碰大数组前
    // 给出明确错误并建议 FastFullMap，避免 OOM/卡死。流式精确档属于后续研究路径。
    {
        constexpr int64_t kMaxExactChunkCells = 32LL * 1024 * 1024;  // 约 32M chunk 格
        const long double cells = static_cast<long double>(cw) * static_cast<long double>(ch);
        if (cells > static_cast<long double>(kMaxExactChunkCells)) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "exhaustive search range too large: %lld x %lld chunks; use FastFullMap tier or reduce range",
                          static_cast<long long>(cw), static_cast<long long>(ch));
            return fail(buf);
        }
    }

    const int64_t chunkCells = cw * ch;
    SlimeBits bits;
    // v3.15.3：GPU 位图预取上限改为按设备显存自适应。原实现硬编码 16M 区块格，而精确档
    // 本身允许到 32M 区块格 ⇒ 16M~32M 范围会静默退回 CPU（用户反馈「GPU 开了没用上」）。
    // 跳过的原因写入 result.gpuBitmapSkipReason，供 GUI 结果文本 / 探针 / 日志展示。
    // v3.19.0（strict-backend）：gpuRequired 时不再允许「跳过」：超限则按行带分块扫描
    // （scanRectWords 任意 w×h，现有 API 即可），任一块失败直接返回 bitmap 阶段错误。
    if (opts.gpu) {
        result.gpuBitmapCells = chunkCells;
        const int64_t bitmapCellLimit = multiFarmGpuBitmapCellLimit(opts.gpu->globalMemBytes());
        const int w = static_cast<int>(cw);
        const int h = static_cast<int>(ch);
        const int wpr = (w + 63) / 64;
        auto adoptBitmap = [&](std::vector<uint64_t>&& words) {
            bits.valid = true;
            bits.gpu = true;
            bits.minCX = minCX;
            bits.minCZ = minCZ;
            bits.w = w;
            bits.h = h;
            bits.wpr = wpr;
            bits.words = std::move(words);
            result.gpuUsed = true;
        };
        bool tiledBitmap = false;
        if (chunkCells <= bitmapCellLimit) {
            std::vector<uint64_t> words;
            std::string err;
            if (opts.gpu->scanRectWords(Version::Java, opts.seed, minCX, minCZ, w, h, words, &err) &&
                words.size() >= static_cast<size_t>(wpr) * static_cast<size_t>(h)) {
                adoptBitmap(std::move(words));
            } else {
                const std::string why =
                    "GPU bitmap prefetch failed" + (err.empty() ? std::string() : ": " + err);
                if (gpuStrict) return failStage("bitmap", why);
                result.gpuBitmapSkipReason = why;
            }
        } else if (gpuStrict) {
            if (bitmapCellLimit < cw) {
                return failStage("bitmap",
                                 "chunk range " + std::to_string(chunkCells) +
                                     " cells exceeds GPU bitmap limit " +
                                     std::to_string(bitmapCellLimit) +
                                     " and VRAM cannot hold even one chunk row");
            }
            // 行带高度按显存自适应上限切分；带内宽度仍为 cw，wpr 与整张位图一致，直接按行拷贝。
            const int64_t rowsPerBand =
                (std::min)(int64_t{ h }, (std::max)(int64_t{ 1 }, bitmapCellLimit / (std::max)(int64_t{ 1 }, cw)));
            const int bandRows = static_cast<int>(rowsPerBand);
            std::vector<uint64_t> words(static_cast<size_t>(wpr) * static_cast<size_t>(h), 0ULL);
            for (int z0 = 0; z0 < h; z0 += bandRows) {
                const int bh = (std::min)(bandRows, h - z0);
                std::vector<uint64_t> band;
                std::string err;
                if (!opts.gpu->scanRectWords(Version::Java, opts.seed, minCX, minCZ + z0, w, bh, band,
                                             &err) ||
                    band.size() < static_cast<size_t>(wpr) * static_cast<size_t>(bh)) {
                    return failStage("bitmap",
                                     "tiled GPU bitmap prefetch failed at band z=" + std::to_string(z0) +
                                         " (" + std::to_string(bh) + " rows)" +
                                         (err.empty() ? std::string() : ": " + err));
                }
                std::copy(band.begin(), band.begin() + static_cast<size_t>(wpr) * bh,
                          words.begin() + static_cast<size_t>(z0) * static_cast<size_t>(wpr));
            }
            adoptBitmap(std::move(words));
            tiledBitmap = true;
            std::fprintf(stderr,
                         "[multi-farm][gpu] bitmap prefetch used (%lld cells, tiled rows=%d)\n",
                         static_cast<long long>(chunkCells), bandRows);
        } else {
            result.gpuBitmapSkipReason =
                "chunk range " + std::to_string(chunkCells) + " cells exceeds GPU bitmap limit " +
                std::to_string(bitmapCellLimit) + " (vram-aware cap)";
        }
        if (result.gpuUsed && !tiledBitmap) {
            std::fprintf(stderr, "[multi-farm][gpu] bitmap prefetch used (%lld cells)\n",
                         static_cast<long long>(chunkCells));
        } else if (!result.gpuUsed) {
            std::fprintf(stderr, "[multi-farm][gpu] bitmap not used: %s\n",
                         result.gpuBitmapSkipReason.c_str());
        }
    }

    // v3.15.x（perf-multi-farm）：权重网格在启动阶段一次算好，之后所有线程只读。
    // v3.19.x（strict-biome）：严格模式下整张权重网格由 GPU 生成（Java 1.18+
    // multi-noise）；不再调用 CPU chunkWeight 回调。非严格/CPU 模式保持原路径不变。
    std::vector<int64_t> chunkWeightGrid(static_cast<size_t>(cw) * static_cast<size_t>(ch), 0);
    if (gpuStrict) {
        int64_t gpuCells = 0;
        std::string weightErr;
        if (!computeGpuChunkWeightGrid(*opts.gpu, opts, minCX, minCZ, static_cast<int>(cw),
                                       static_cast<int>(ch), chunkWeightGrid, &weightErr,
                                       &gpuCells)) {
            result.gpuWeightSkipReason = "strict GPU mode: " + weightErr;
            return failStage("biome-weight", weightErr);
        }
        result.gpuWeightUsed = true;
        result.gpuWeightCells = gpuCells;
        std::fprintf(stderr, "[multi-farm][gpu] biome weight grid used (%lld cells, on GPU)\n",
                     static_cast<long long>(gpuCells));
    } else {
        for (int lz = 0; lz < static_cast<int>(ch); ++lz) {
            for (int lx = 0; lx < static_cast<int>(cw); ++lx) {
                double w = opts.chunkWeight(minCX + lx, minCZ + lz);
                if (!(w > 0.0) || !std::isfinite(w)) w = 0.0;
                chunkWeightGrid[static_cast<size_t>(lz) * static_cast<size_t>(cw) +
                                static_cast<size_t>(lx)] =
                    static_cast<int64_t>(std::llround(w * static_cast<double>(kWeightScale)));
            }
        }
    }

    // v3.15.1：一次性用 GPU 计算全搜索范围的 256×256 窗口得分。
    // 候选中心都在 8 格点阵上，后续单窗口得分变成 O(1) 查表，GPU 承担主要计算量。
    bool gpuScoreUsed = false;
    std::vector<int64_t> windowScoreCache;
    // v3.15.2（brute）：候选窗口中心的点阵范围与 GPU 无关，先无条件算好；无 GPU 时
    // CPU 精确窗口得分表（见下）也要用同一范围。
    const int scoreNxMin = ceilDiv(static_cast<int64_t>(opts.centerX) - opts.searchHalf, 8);
    const int scoreNxMax = floorDiv(static_cast<int64_t>(opts.centerX) + opts.searchHalf, 8);
    const int scoreNzMin = ceilDiv(static_cast<int64_t>(opts.centerZ) - opts.searchHalf, 8);
    const int scoreNzMax = floorDiv(static_cast<int64_t>(opts.centerZ) + opts.searchHalf, 8);
    // v3.15.3：GPU 窗口评分上限同样改为显存自适应（原硬编码 8M 候选，大范围会静默
    // 退回 CPU 前缀和评分）。跳过原因写入 result.gpuScoreSkipReason。
    // v3.19.0（strict-backend）：gpuRequired 时不再允许跳过或回退 CPU。整表超出显存上限时，
    // 规划器把候选得分表切成 2D 块，逐块带上该块所需的 chunk 子区域位图/权重调用现有
    // windowScores，再拼回整表；低显存只影响块数，不影响后端。任一块失败 → window-score 错误。
    if (opts.gpu) {
        const int64_t nxCount = static_cast<int64_t>(scoreNxMax) - scoreNxMin + 1;
        const int64_t nzCount = static_cast<int64_t>(scoreNzMax) - scoreNzMin + 1;
        const int64_t scoreCandidates =
            (nxCount > 0 && nzCount > 0) ? nxCount * nzCount : 0;
        result.gpuScoreCandidates = scoreCandidates;
        if (!result.gpuUsed) {
            if (gpuStrict) return failStage("window-score", "GPU bitmap unavailable");
            result.gpuScoreSkipReason =
                result.gpuBitmapSkipReason.empty()
                    ? "GPU bitmap unavailable"
                    : "GPU bitmap unavailable: " + result.gpuBitmapSkipReason;
        } else if (scoreCandidates <= 0) {
            if (gpuStrict) return failStage("window-score", "no window-score candidates");
            result.gpuScoreSkipReason = "no window-score candidates";
        } else {
            const int64_t candidateLimit =
                multiFarmGpuScoreCandidateLimit(opts.gpu->globalMemBytes(), chunkCells);
            bool tiledScores = false;
            if (scoreCandidates > candidateLimit && gpuStrict) {
                // ---- 严格模式：2D 分块 GPU 窗口评分（仍全部由 GPU 计算）----
                const int fullNx = static_cast<int>(nxCount);
                const int fullNz = static_cast<int>(nzCount);
                const int64_t vram = opts.gpu->globalMemBytes();
                auto tileRegion = [&](int a, int b, int c, int d, int& rx, int& rz, int& rw, int& rh) {
                    rx = floorDiv(a * 8 - kWindowHalf, kChunk);
                    rz = floorDiv(c * 8 - kWindowHalf, kChunk);
                    const int rx1 = floorDiv(b * 8 + kWindowHalf - 1, kChunk);
                    const int rz1 = floorDiv(d * 8 + kWindowHalf - 1, kChunk);
                    rw = rx1 - rx + 1;
                    rh = rz1 - rz + 1;
                };
                auto blockFits = [&](int bx, int bz) -> bool {
                    for (int a = scoreNxMin; a <= scoreNxMax; a += bx) {
                        const int b = (std::min)(a + bx - 1, scoreNxMax);
                        for (int c = scoreNzMin; c <= scoreNzMax; c += bz) {
                            const int d = (std::min)(c + bz - 1, scoreNzMax);
                            int rx = 0, rz = 0, rw = 0, rh = 0;
                            tileRegion(a, b, c, d, rx, rz, rw, rh);
                            const int64_t blockCells =
                                static_cast<int64_t>(rw) * static_cast<int64_t>(rh);
                            const int64_t blockCand =
                                static_cast<int64_t>(b - a + 1) * static_cast<int64_t>(d - c + 1);
                            const int64_t lim = multiFarmGpuScoreCandidateLimit(vram, blockCells);
                            if (lim <= 0 || blockCand > lim) return false;
                        }
                    }
                    return true;
                };
                int blockX = fullNx;
                int blockZ = fullNz;
                while (!blockFits(blockX, blockZ) && (blockX > 1 || blockZ > 1)) {
                    if (blockX >= blockZ && blockX > 1)
                        blockX = (blockX + 1) / 2;
                    else
                        blockZ = (blockZ + 1) / 2;
                }
                if (!blockFits(blockX, blockZ)) {
                    return failStage("window-score",
                                     "VRAM cannot fit a single window-score candidate tile (" +
                                         std::to_string(scoreCandidates) + " candidates)");
                }
                windowScoreCache.assign(static_cast<size_t>(scoreCandidates), 0);
                int tiles = 0;
                for (int a = scoreNxMin; a <= scoreNxMax; a += blockX) {
                    const int b = (std::min)(a + blockX - 1, scoreNxMax);
                    for (int c = scoreNzMin; c <= scoreNzMax; c += blockZ) {
                        const int d = (std::min)(c + blockZ - 1, scoreNzMax);
                        int rx = 0, rz = 0, rw = 0, rh = 0;
                        tileRegion(a, b, c, d, rx, rz, rw, rh);
                        if (rx < minCX || rz < minCZ || rx + rw - 1 > maxCX ||
                            rz + rh - 1 > maxCZ) {
                            return failStage("window-score",
                                             "internal window-score tile region outside GPU bitmap");
                        }
                        const int tw = rw;
                        const int th = rh;
                        const int twpr = (tw + 63) / 64;
                        std::vector<uint64_t> tileWords(
                            static_cast<size_t>(twpr) * static_cast<size_t>(th), 0ULL);
                        for (int lz = 0; lz < th; ++lz) {
                            for (int lx = 0; lx < tw; ++lx) {
                                if (bits.at(rx + lx, rz + lz))
                                    tileWords[static_cast<size_t>(lz) * twpr +
                                              static_cast<size_t>(lx >> 6)] |= 1ULL << (lx & 63);
                            }
                        }
                        std::vector<int64_t> tileWeights(
                            static_cast<size_t>(tw) * static_cast<size_t>(th), 0);
                        for (int lz = 0; lz < th; ++lz) {
                            const size_t srcRow =
                                static_cast<size_t>(rz + lz - minCZ) * static_cast<size_t>(cw);
                            for (int lx = 0; lx < tw; ++lx) {
                                tileWeights[static_cast<size_t>(lz) * tw + lx] =
                                    chunkWeightGrid[srcRow +
                                                    static_cast<size_t>(rx + lx - minCX)];
                            }
                        }
                        WindowScoreParams tileParams;
                        tileParams.regionMinCX = rx;
                        tileParams.regionMinCZ = rz;
                        tileParams.regionW = tw;
                        tileParams.regionH = th;
                        tileParams.wpr = twpr;
                        tileParams.slimeWords = tileWords.data();
                        tileParams.chunkWeights = tileWeights.data();
                        tileParams.nxMin = a;
                        tileParams.nxMax = b;
                        tileParams.nzMin = c;
                        tileParams.nzMax = d;
                        tileParams.windowHalf = kWindowHalf;
                        std::vector<int64_t> tileScores;
                        std::string tileErr;
                        const size_t tileExpect =
                            static_cast<size_t>((b - a + 1) * (d - c + 1));
                        if (!opts.gpu->windowScores(tileParams, tileScores, &tileErr) ||
                            tileScores.size() != tileExpect) {
                            return failStage(
                                "window-score",
                                "tiled GPU window scoring failed at nx=[" + std::to_string(a) + "," +
                                    std::to_string(b) + "] nz=[" + std::to_string(c) + "," +
                                    std::to_string(d) + "]" +
                                    (tileErr.empty() ? std::string() : ": " + tileErr));
                        }
                        const int tileW = b - a + 1;
                        const int tileH = d - c + 1;
                        for (int iz = 0; iz < tileH; ++iz) {
                            for (int ix = 0; ix < tileW; ++ix) {
                                windowScoreCache[static_cast<size_t>(c + iz - scoreNzMin) *
                                                         static_cast<size_t>(nxCount) +
                                                     static_cast<size_t>(a + ix - scoreNxMin)] =
                                    tileScores[static_cast<size_t>(iz) * tileW + ix];
                            }
                        }
                        ++tiles;
                    }
                }
                gpuScoreUsed = true;
                result.gpuScoreUsed = true;
                tiledScores = true;
                std::fprintf(stderr,
                             "[multi-farm][gpu] window scores used (%lld candidates, %d tiles)\n",
                             static_cast<long long>(scoreCandidates), tiles);
            } else if (scoreCandidates > candidateLimit) {
                result.gpuScoreSkipReason =
                    "window-score candidates " + std::to_string(scoreCandidates) +
                    " exceed GPU limit " + std::to_string(candidateLimit) + " (vram-aware cap)";
            } else {
                WindowScoreParams wsp;
                wsp.regionMinCX = minCX;
                wsp.regionMinCZ = minCZ;
                wsp.regionW = static_cast<int>(cw);
                wsp.regionH = static_cast<int>(ch);
                wsp.wpr = bits.wpr;
                wsp.slimeWords = bits.words.data();
                wsp.chunkWeights = chunkWeightGrid.data();
                wsp.nxMin = scoreNxMin;
                wsp.nxMax = scoreNxMax;
                wsp.nzMin = scoreNzMin;
                wsp.nzMax = scoreNzMax;
                wsp.windowHalf = kWindowHalf;
                std::vector<int64_t> gpuScores;
                std::string scoreErr;
                if (opts.gpu->windowScores(wsp, gpuScores, &scoreErr)) {
                    const size_t expect = static_cast<size_t>(nxCount) * static_cast<size_t>(nzCount);
                    if (gpuScores.size() == expect) {
                        windowScoreCache = std::move(gpuScores);
                        gpuScoreUsed = true;
                        result.gpuScoreUsed = true;
                    } else {
                        const std::string why =
                            "GPU window scores size mismatch (" + std::to_string(gpuScores.size()) +
                            " != " + std::to_string(expect) + ")";
                        if (gpuStrict) return failStage("window-score", why);
                        result.gpuScoreSkipReason = why;
                    }
                } else {
                    const std::string why =
                        "GPU window scoring failed" +
                        (scoreErr.empty() ? std::string() : ": " + scoreErr);
                    if (gpuStrict) return failStage("window-score", why);
                    result.gpuScoreSkipReason = why;
                }
            }
            if (!tiledScores) {
                if (result.gpuScoreUsed) {
                    std::fprintf(stderr,
                                 "[multi-farm][gpu] window scores used (%lld candidates)\n",
                                 static_cast<long long>(scoreCandidates));
                } else {
                    std::fprintf(stderr, "[multi-farm][gpu] window scores not used: %s\n",
                                 result.gpuScoreSkipReason.c_str());
                }
            }
        }
    }

    // ======================= v3.19.0（strict-backend）启动期判定 =======================
    // 候选池 top-K 的资格在这里一次判定（位置数 / pool 条目数不再是门禁：搜索循环按环、
    // 按批调用 multiFarmTopK）。严格模式资格不满足 ⇒ 直接 candidate-pool 错误；
    // 非严格模式保持旧行为：记录 gpuTopKSkipReason 并回退 CPU 候选扫描。
    const int maxRing = freeHalf;
    const int step = 8;
    const int64_t ringCountEst = maxRing / step;
    const int64_t totalPosEst = 1 + 4 * ringCountEst * (ringCountEst + 1);
    const int totalSmallSquares = static_cast<int>((std::min)(totalPosEst, int64_t{ INT_MAX }));
    const SmallRect centerEst{ opts.centerX - opts.scatterHalf,
                               opts.centerZ - opts.scatterHalf,
                               opts.centerX + opts.scatterHalf,
                               opts.centerZ + opts.scatterHalf };
    // 候选点阵范围（8 格点阵）：min/max nether 坐标。
    auto candidateBounds = [](const SmallRect& small, int& nMinX, int& nMaxX, int& nMinZ,
                              int& nMaxZ) -> bool {
        nMinX = ceilDiv(small.minX, 8);
        nMaxX = floorDiv(small.maxX, 8);
        nMinZ = ceilDiv(small.minZ, 8);
        nMaxZ = floorDiv(small.maxZ, 8);
        return nMaxX >= nMinX && nMaxZ >= nMinZ;
    };
    int estMinX = 0, estMaxX = 0, estMinZ = 0, estMaxZ = 0;
    const bool estBoundsOk = candidateBounds(centerEst, estMinX, estMaxX, estMinZ, estMaxZ);
    const int64_t estSideX = estBoundsOk ? static_cast<int64_t>(estMaxX) - estMinX + 1 : 0;
    const int64_t estSideZ = estBoundsOk ? static_cast<int64_t>(estMaxZ) - estMinZ + 1 : 0;
    const int64_t estCandCount = estBoundsOk ? estSideX * estSideZ : 0;
    const int estPick =
        estBoundsOk ? (std::min)(opts.portalCount, static_cast<int>(estCandCount)) : 0;
    const int estPoolN = estBoundsOk ? (std::min)(static_cast<int>(estCandCount),
                                                  (std::max)(estPick + 8, estPick * 4))
                                     : 0;

    // v3.15.2（brute）：研究用受控开关（A/B 对照与回退）。
    //   SLIME_MULTI_PRUNE 未设置或 =1：精确窗口表 + 容斥局部评分 + 可证明上界剪枝（默认）；
    //   =2：只启用精确窗口得分表；=3：精确窗口表 + 容斥局部评分（不剪枝）；
    //   =0：完全回退旧路径（不建表、不剪枝），用于逐位对照与问题二分。
    // v3.19.0（strict-backend）：严格模式一律按默认档（1）运行，忽略该环境变量，
    // 避免外部开关在严格模式下改变后端行为（例如关掉 micro/prune 后落到其它 CPU 路径）。
    const char* pruneModeEnv = std::getenv("SLIME_MULTI_PRUNE");
    int pruneMode = (pruneModeEnv && *pruneModeEnv) ? std::atoi(pruneModeEnv) : 1;
    if (gpuStrict) pruneMode = 1;
    const bool scoreFrameEnabled = pruneMode != 0;
    const bool microScoreEnabled = pruneMode == 1 || pruneMode == 3;
    const bool pruneEnabled = pruneMode == 1;

    // v3.19.0（strict-backend）：GPU 候选池 top-K 状态。严格模式必须全程 GPU 产出候选池；
    // 非严格模式允许在资格不足或中途失败时回退 CPU（保持 3.18.5 之前的行为与诊断字段）。
    const bool gpuTopKRequested = opts.gpu != nullptr;
    const bool gpuTopKEnvEnabled = std::getenv("SLIME_MULTI_NO_GPU_TOPK") == nullptr;
    bool gpuTopKActive = false;
    bool gpuTopKUsedAny = false;
    int64_t gpuTopKPositions = 0;
    int64_t gpuTopKPoolEntries = 0;
    int64_t gpuTopKUs = 0;
    std::string gpuTopKSkipReason;
    auto disableGpuTopK = [&](const std::string& why) {
        if (gpuTopKSkipReason.empty()) gpuTopKSkipReason = why;
        gpuTopKActive = false;
    };
    if (gpuTopKRequested) {
        std::string why;
        if (!gpuStrict && !gpuTopKEnvEnabled) {
            why = "disabled by SLIME_MULTI_NO_GPU_TOPK";
        } else if (!gpuScoreUsed || windowScoreCache.empty() ||
                   windowScoreCache.size() !=
                       static_cast<size_t>(scoreNxMax - scoreNxMin + 1) *
                           static_cast<size_t>(scoreNzMax - scoreNzMin + 1)) {
            why = "GPU window-score table unavailable";
        } else if (!estBoundsOk || estCandCount <= 0) {
            why = "empty candidate bounds";
        } else if (estCandCount > kMaxCandidates) {
            why = "candidate lattice " + std::to_string(estCandCount) +
                  " exceeds kMaxCandidates " + std::to_string(kMaxCandidates) +
                  " (distance prefilter; GPU top-K accepts one rectangle per position and has no "
                  "disc mask)";
        } else if (estPoolN <= 0 || estPoolN > 64) {
            why = "candidate poolN " + std::to_string(estPoolN) +
                  " exceeds GPU top-K limit 64 (kernel max poolN; K>16 requires a wider-pool kernel)";
        }
        if (!why.empty()) {
            if (gpuStrict) return failStage("candidate-pool", why);
            disableGpuTopK(why);
        } else {
            gpuTopKActive = true;
        }
    }

    // v3.19.y（strict-mf-local）：严格模式下局部交换 + 并集评分也必须由 GPU 完成
    // （multi_farm_local_search + GPU 微格前缀，K<=16 / poolN<=64）。
    // 微格前缀显存 = (2*cw+1)*(2*ch+1)*8B；与 CPU 容斥前缀同口径，超过 256MiB 或整卡显存
    // 时严格模式直接报 local-search 阶段错误（绝不回退 CPU 容斥/掩码路径）。
    // 非严格模式保持原有 CPU 容斥/掩码评分路径不变。
    const bool gpuLocalSearchActive = gpuStrict;
    bool gpuLocalSearchUsedAny = false;
    int64_t gpuLocalSearchPositions = 0;
    int64_t gpuLocalSearchUs = 0;
    std::string gpuLocalSearchSkipReason;
    {
        const int64_t microCells = (2LL * cw + 1) * (2LL * ch + 1);
        if (gpuLocalSearchActive) {
            if (estPick > 16) {
                return failStage("candidate-pool",
                                 "local-search: pick " + std::to_string(estPick) +
                                     " exceeds GPU local-search limit 16");
            }
            const int64_t microBytes = microCells * static_cast<int64_t>(sizeof(int64_t));
            const int64_t vram = opts.gpu->globalMemBytes();
            if (microBytes > 256LL * 1024 * 1024) {
                return failStage("local-search",
                                 "microcell prefix needs " + std::to_string(microBytes) +
                                     " bytes (" + std::to_string(microCells) +
                                     " cells), exceeds 256MiB strict GPU local-search budget");
            }
            if (vram > 0 && microBytes > vram) {
                return failStage("local-search",
                                 "microcell prefix needs " + std::to_string(microBytes) +
                                     " bytes, exceeds GPU VRAM " + std::to_string(vram));
            }
        }
    }

    // v3.15.x（perf-multi-farm）：史莱姆判定也物化成只读位图。GPU 位图直接展开；
    // 否则在启动阶段（单线程）把回调结果全部取好 —— 搜索期间不再访问可变缓存，
    // 位置评估可以安全地并发执行。总量与旧实现的惰性缓存最终访问量相同。
    std::vector<uint8_t> slimeGrid(static_cast<size_t>(cw) * static_cast<size_t>(ch), 0);
    for (int lz = 0; lz < static_cast<int>(ch); ++lz) {
        for (int lx = 0; lx < static_cast<int>(cw); ++lx) {
            const int cx = minCX + lx;
            const int cz = minCZ + lz;
            const bool s = bits.valid ? bits.at(cx, cz) : opts.isSlimeChunk(cx, cz);
            slimeGrid[static_cast<size_t>(lz) * static_cast<size_t>(cw) + static_cast<size_t>(lx)] =
                s ? 1 : 0;
        }
    }

    // v3.15.2（brute）：无 GPU 窗口得分时，用 CPU 二维可分离前缀和一次算出同一张
    // 8 格点阵 256×256 窗口得分表。整数运算与逐窗口 CPU 实现（以及 GPU windowScores）
    // 逐位一致；之后搜索期每个候选的单窗口得分从 O(窗口 chunk 数) 降为 O(1)。
    // 只改变速度、不改变任何得分/方案。
    // v3.19.0（strict-backend）：GPU top-K 已覆盖全部位置时不再需要 frame/RMQ（候选池直接
    // 来自 GPU）；跳过 8B/候选 的整表复制与 RMQ 建树，是严格模式减少 CPU 工作的主要一项。
    // 非严格模式若中途 top-K 失败改走 CPU 候选扫描，cachedWindowScore 仍可直接读 GPU 分数表。
    multifarm::WindowScoreFrame cpuScoreFrame;
    bool cpuScoreFrameUsed = false;
    if (scoreFrameEnabled && !gpuTopKActive && scoreNxMax >= scoreNxMin &&
        scoreNzMax >= scoreNzMin) {
        const int64_t scoreNxCount = static_cast<int64_t>(scoreNxMax) - scoreNxMin + 1;
        const int64_t scoreNzCount = static_cast<int64_t>(scoreNzMax) - scoreNzMin + 1;
        if (gpuScoreUsed &&
            scoreNxCount * scoreNzCount == static_cast<int64_t>(windowScoreCache.size())) {
            // v3.18.5：GPU 窗口得分表也要装进 WindowScoreFrame。此前 GPU 路径不建 frame，
            // 导致行 RMQ / 行剪枝完全失效（candidate scan 只能全量逐格扫描）；GPU 表反而
            // 比 CPU 前缀和慢一个数量级，出现「开了 GPU 主要还在烧 CPU」。
            // 这里直接复用同一张逐位一致的 GPU 表，只补上 RMQ 所需的数据结构，不改语义。
            cpuScoreFrame.minNx = scoreNxMin;
            cpuScoreFrame.maxNx = scoreNxMax;
            cpuScoreFrame.minNz = scoreNzMin;
            cpuScoreFrame.maxNz = scoreNzMax;
            cpuScoreFrame.nxCount = static_cast<int>(scoreNxCount);
            cpuScoreFrame.nzCount = static_cast<int>(scoreNzCount);
            cpuScoreFrame.scores = windowScoreCache;
            cpuScoreFrameUsed = cpuScoreFrame.valid();
        } else if (!gpuScoreUsed) {
            multifarm::GridView scoreGridView;
            scoreGridView.minCX = minCX;
            scoreGridView.minCZ = minCZ;
            scoreGridView.w = static_cast<int>(cw);
            scoreGridView.h = static_cast<int>(ch);
            scoreGridView.slime = slimeGrid.data();
            scoreGridView.weight = chunkWeightGrid.data();
            // 预算：结果表 + 行前缀；表本身约 8B/候选窗口中心。超限自动放弃（回退逐窗口）。
            constexpr int64_t kScoreFrameBudget = 512LL * 1024 * 1024;
            cpuScoreFrameUsed = multifarm::buildWindowScoreFrame(
                scoreGridView, scoreNxMin, scoreNxMax, scoreNzMin, scoreNzMax, kScoreFrameBudget,
                cpuScoreFrame);
        }
    }

    // v3.15.2（brute）：满覆盖区域上界前缀和（剪枝用）。任意位置的 K 个窗口并集 ⊆ 小方形
    // 外扩 128 的区域 R，故并集得分 ≤ 256·Σ_{chunk∈R} v_chunk；v_chunk 用与搜索一致的
    // 「史莱姆区块 × 1e9 定点权重」。二维前缀和让每个位置 O(1) 得到该上界。

    // Exact 1D range-max over every score-table row. The candidate selector
    // needs each row's max on an arbitrary x interval; an RMQ avoids scanning
    // the whole interval for every candidate row.
    int scoreSegN = 0;
    std::vector<int64_t> scoreRowSeg;
    if (cpuScoreFrameUsed) {
        scoreSegN = 1;
        while (scoreSegN < cpuScoreFrame.nxCount) scoreSegN <<= 1;
        scoreRowSeg.assign(static_cast<size_t>(cpuScoreFrame.nzCount) *
                               static_cast<size_t>(scoreSegN * 2),
                           std::numeric_limits<int64_t>::min());
        for (int iz = 0; iz < cpuScoreFrame.nzCount; ++iz) {
            int64_t* tree = scoreRowSeg.data() +
                            static_cast<size_t>(iz) * static_cast<size_t>(scoreSegN * 2);
            const int64_t* row = cpuScoreFrame.scores.data() +
                                 static_cast<size_t>(iz) * static_cast<size_t>(cpuScoreFrame.nxCount);
            for (int ix = 0; ix < cpuScoreFrame.nxCount; ++ix)
                tree[scoreSegN + ix] = row[ix];
            for (int i = scoreSegN - 1; i >= 1; --i)
                tree[i] = (std::max)(tree[i * 2], tree[i * 2 + 1]);
        }
    }
    auto scoreRowMax = [&](int frameRow, int lx, int rx) -> int64_t {
        if (scoreRowSeg.empty() || lx > rx) return std::numeric_limits<int64_t>::min();
        const int64_t* tree = scoreRowSeg.data() +
                              static_cast<size_t>(frameRow) * static_cast<size_t>(scoreSegN * 2);
        int64_t m = std::numeric_limits<int64_t>::min();
        int l = lx + scoreSegN;
        int r = rx + scoreSegN;
        while (l <= r) {
            if (l & 1) m = (std::max)(m, tree[l++]);
            if (!(r & 1)) m = (std::max)(m, tree[r--]);
            l >>= 1;
            r >>= 1;
        }
        return m;
    };
    multifarm::ChunkWeightPrefix fullCoverPrefix;
    bool fullCoverBoundEnabled = false;
    if (pruneEnabled) {
        multifarm::GridView prefixGridView;
        prefixGridView.minCX = minCX;
        prefixGridView.minCZ = minCZ;
        prefixGridView.w = static_cast<int>(cw);
        prefixGridView.h = static_cast<int>(ch);
        prefixGridView.slime = slimeGrid.data();
        prefixGridView.weight = chunkWeightGrid.data();
        fullCoverBoundEnabled = multifarm::buildChunkWeightPrefix(prefixGridView, fullCoverPrefix);
    }

    // v3.15.2（brute）：8 格微格权重前缀和 —— K ≤ 8 时局部交换用容斥 O(2^K) 次 O(1) 矩形
    // 查询精确求并集得分（与掩码 OR 逐位同值）。额外内存约 (2·chunks+1)²·8B，超预算放弃。
    multifarm::MicrocellWeightPrefix microPrefix;
    bool microScoreUsed = false;
    // v3.19.y（strict-mf-local）：严格模式不再构建 CPU 微格前缀（改用 GPU 前缀 + GPU 局域交换）。
    if (microScoreEnabled && !gpuStrict && scoreNxMax >= scoreNxMin && scoreNzMax >= scoreNzMin) {
        multifarm::GridView microGridView;
        microGridView.minCX = minCX;
        microGridView.minCZ = minCZ;
        microGridView.w = static_cast<int>(cw);
        microGridView.h = static_cast<int>(ch);
        microGridView.slime = slimeGrid.data();
        microGridView.weight = chunkWeightGrid.data();
        constexpr int64_t kMicroPrefixBudget = 256LL * 1024 * 1024;
        const int64_t microBytes =
            (2LL * cw + 1) * (2LL * ch + 1) * static_cast<int64_t>(sizeof(int64_t));
        if (microBytes <= kMicroPrefixBudget)
            microScoreUsed = multifarm::buildMicrocellWeightPrefix(microGridView, microPrefix);
    }

    // ---- 以下均为只读查询，供串行/并行路径共用；搜索期间不再修改任何共享状态 ----

    auto slimeAt = [&](int cx, int cz) -> bool {
        const int lx = cx - minCX;
        const int lz = cz - minCZ;
        if (lx >= 0 && lz >= 0 && lx < cw && lz < ch)
            return slimeGrid[static_cast<size_t>(lz) * static_cast<size_t>(cw) +
                             static_cast<size_t>(lx)] != 0;
        // 几何上不会发生（窗口永远落在网格范围内）；保留回调兜底。
        if (bits.valid) return bits.at(cx, cz);
        return opts.isSlimeChunk(cx, cz);
    };
    auto weightAt = [&](int cx, int cz) -> int64_t {
        const int lx = cx - minCX;
        const int lz = cz - minCZ;
        if (lx >= 0 && lz >= 0 && lx < cw && lz < ch)
            return chunkWeightGrid[static_cast<size_t>(lz) * static_cast<size_t>(cw) +
                                   static_cast<size_t>(lx)];
        double w = opts.chunkWeight(cx, cz);
        if (!(w > 0.0) || !std::isfinite(w)) return 0;
        return static_cast<int64_t>(std::llround(w * static_cast<double>(kWeightScale)));
    };

    auto cachedWindowScore = [&](int cx, int cz, bool* found) -> int64_t {
        *found = false;
        if ((cx % 8) != 0 || (cz % 8) != 0) return 0;
        const int nx = cx / 8;
        const int nz = cz / 8;
        // v3.15.2（brute）：无 GPU 时命中 CPU 精确窗口得分表（与 GPU 表逐位同值）。
        if (cpuScoreFrameUsed) {
            if (cpuScoreFrame.contains(nx, nz)) {
                *found = true;
                return cpuScoreFrame.at(nx, nz);
            }
            return 0;
        }
        if (!gpuScoreUsed) return 0;
        if (nx < scoreNxMin || nx > scoreNxMax || nz < scoreNzMin || nz > scoreNzMax) return 0;
        const size_t ix = static_cast<size_t>(nx - scoreNxMin);
        const size_t iz = static_cast<size_t>(nz - scoreNzMin);
        const size_t nzCount = static_cast<size_t>(scoreNzMax - scoreNzMin + 1);
        const size_t nxCount = static_cast<size_t>(scoreNxMax - scoreNxMin + 1);
        if (ix >= nxCount || iz >= nzCount) return 0;
        *found = true;
        return windowScoreCache[iz * nxCount + ix];
    };

    auto candidateCenters = [&](const SmallRect& small, std::vector<Candidate>& out) {
        out.clear();
        int nMinX = 0, nMaxX = 0, nMinZ = 0, nMaxZ = 0;
        if (!candidateBounds(small, nMinX, nMaxX, nMinZ, nMaxZ)) return false;
        out.reserve(static_cast<size_t>(nMaxX - nMinX + 1) * static_cast<size_t>(nMaxZ - nMinZ + 1));
        for (int nz = nMinZ; nz <= nMaxZ; ++nz) {
            for (int nx = nMinX; nx <= nMaxX; ++nx) {
                Candidate c;
                c.nx = nx;
                c.nz = nz;
                c.cx = nx * 8;
                c.cz = nz * 8;
                out.push_back(c);
            }
        }
        return !out.empty();
    };

    auto singleWindowScore = [&](int cx, int cz) -> int64_t {
        bool found = false;
        const int64_t cached = cachedWindowScore(cx, cz, &found);
        if (found) return cached;
        const int minX = cx - kWindowHalf;
        const int maxX = cx + kWindowHalf - 1;
        const int minZ = cz - kWindowHalf;
        const int maxZ = cz + kWindowHalf - 1;
        int64_t score = 0;
        for (int ccz = floorDiv(minZ, kChunk); ccz <= floorDiv(maxZ, kChunk); ++ccz) {
            for (int ccx = floorDiv(minX, kChunk); ccx <= floorDiv(maxX, kChunk); ++ccx) {
                if (!slimeAt(ccx, ccz)) continue;
                const int64_t w = weightAt(ccx, ccz);
                if (w <= 0) continue;
                const int x0 = (std::max)(minX, ccx * kChunk);
                const int x1 = (std::min)(maxX, ccx * kChunk + kChunk - 1);
                const int z0 = (std::max)(minZ, ccz * kChunk);
                const int z1 = (std::min)(maxZ, ccz * kChunk + kChunk - 1);
                if (x1 < x0 || z1 < z0) continue;
                score += static_cast<int64_t>(x1 - x0 + 1) * static_cast<int64_t>(z1 - z0 + 1) * w;
            }
        }
        return score;
    };

    auto buildScoreMap = [&](const std::vector<Candidate>& cs, ScoreMap& sm) {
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
            if (!slimeAt(cx, cz)) continue;
            const int64_t w = weightAt(cx, cz);
            if (w <= 0) continue;
            int blocks = 0;
            for (uint64_t v : kv.second.w) blocks += std::popcount(v);
            sm.score += static_cast<int64_t>(blocks) * w;
        }
    };

    // v3.15.2：窗口中心在 8 格点阵，chunk 对齐只有 4 种余数；预生成 4 套掩码模板，
    // 局部交换时直接按模板合并到小方形固定网格，避免为每个候选/每次 trial 重建掩码。
    auto buildMaskTemplates = [](int parityX, int parityZ) {
        std::vector<MaskTemplate> out;
        const int cx = parityX ? 8 : 0;
        const int cz = parityZ ? 8 : 0;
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
                out.push_back(MaskTemplate{ ccx - baseCX, ccz - baseCZ, mask });
            }
        }
        return out;
    };
    std::array<std::vector<MaskTemplate>, 4> maskTemplates;
    for (int pz = 0; pz < 2; ++pz)
        for (int px = 0; px < 2; ++px)
            maskTemplates[static_cast<size_t>(pz * 2 + px)] = buildMaskTemplates(px, pz);

    auto maskRefFor = [&](const Candidate& c) {
        const int parityX = (((c.cx % 16) + 16) % 16 == 8) ? 1 : 0;
        const int parityZ = (((c.cz % 16) + 16) % 16 == 8) ? 1 : 0;
        CandidateMaskRef r;
        r.tmpl = &maskTemplates[static_cast<size_t>(parityZ * 2 + parityX)];
        r.baseCX = floorDiv(c.cx - kWindowHalf, kChunk);
        r.baseCZ = floorDiv(c.cz - kWindowHalf, kChunk);
        return r;
    };

    // v3.15.5：挂机点（假人）后处理（core/MultiFarmTools，Java 1.18+ 锁定几何）。
    // - 农场平台层 Y0=-63（世界最低层 -64 +1）；全部假人固定 Y=-38（平台上方 Δ=25）；
    // - 目标 = 窗口并集中所有「史莱姆区块 ∩ 权重>0」的 1×1 格（区块级 16×16 掩码）；
    // - 硬约束 = 完整覆盖（未覆盖目标格 = 0 且 24 禁刷违规 = 0），主目标 = 最少假人数；
    // - MultiFarmPlan::scoreScaled 保持窗口并集原始口径；假人覆盖结果写入 plan.coverage。
    const bool profile = std::getenv("SLIME_MULTI_PROFILE") != nullptr;
    int acceptedPlans = 0;
    int64_t toolBuildUs = 0;
    auto buildTools = [&](const ScoreMap& sm, MultiFarmPlan& plan) {
        const int64_t tBuild = profile ? nowUs() : 0;
        std::vector<MultiFarmToolChunk> targets;
        targets.reserve(sm.masks.size());
        for (const auto& kv : sm.masks) {
            const int cx = static_cast<int>(kv.first >> 32);
            const int cz = static_cast<int>(static_cast<int32_t>(kv.first & 0xffffffffULL));
            if (!slimeAt(cx, cz)) continue;
            const int64_t w = weightAt(cx, cz);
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
        ++acceptedPlans;
        if (profile) toolBuildUs += nowUs() - tBuild;
    };

    // v3.17.2: build tool/coverage data only for the final kept plans.
    // Intermediate best notifications still carry portals/windows (enough for
    // score/overlay progress); rebuilding tools for every transient best was
    // pure duplicate work.
    auto materializeTools = [&](MultiFarmPlan& plan) {
        std::vector<Candidate> cs;
        cs.reserve(plan.portals.size());
        for (const MultiFarmPortal& port : plan.portals) {
            Candidate c;
            c.nx = port.netherX;
            c.nz = port.netherZ;
            c.cx = port.overX;
            c.cz = port.overZ;
            cs.push_back(c);
        }
        ScoreMap sm;
        buildScoreMap(cs, sm);
        buildTools(sm, plan);
    };

    // ---- 结果归并（只在调用线程/主线程执行，回调天然串行） ----

    // v3.15.2（sim-upper）：逐评估位置最优分的流式统计。只在归并线程写入，因此无需加锁。
    // 口径：只含 evaluatePosition 成功返回的位置；被上界剪枝的位置没有得分，不统计。
    MultiFarmScoreStats scoreStats;

    // v3.15.2（brute）：当前已接受的最优分（只增不减），供工作线程做上界剪枝。
    // 写方只有主线程；读方读到偏小的旧值只会让剪枝更保守，不会破坏正确性。
    std::atomic<int64_t> bestSeenScore{ std::numeric_limits<int64_t>::min() };
    std::atomic<int64_t> prunedPositions{ 0 };
    auto noteAcceptedScore = [&](int64_t score) {
        int64_t prev = bestSeenScore.load(std::memory_order_relaxed);
        while (score > prev &&
               !bestSeenScore.compare_exchange_weak(prev, score, std::memory_order_relaxed)) {
        }
    };

    int64_t lastBestMs = startMs;
    int64_t lastBestNotifyMs = 0;
    auto notifyBest = [&](const MultiFarmPlan& p) {
        const int64_t now = nowMs();
        lastBestMs = now;
        // GUI 刷新限速约 10Hz；实际“最近一次最优更新”时间仍按每次最优精确记录。
        if (opts.onBest && (lastBestNotifyMs == 0 || now - lastBestNotifyMs >= 100)) {
            lastBestNotifyMs = now;
            opts.onBest(p, now - startMs);
        }
    };

    auto makePlanFromCandidates = [&](const SmallRect& small, const std::vector<Candidate>& cs,
                                      int64_t score) {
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
    };

    // 只做接受判定：与旧 offer 的“最优/同分”规则逐条一致，但不构造昂贵的工具人列表。
    auto acceptScore = [&](int64_t score, const PickedCenter* picks, int count,
                           bool* newBest) -> bool {
        *newBest = false;
        if (result.best.empty()) {
            *newBest = true;
            return true;
        }
        if (score > result.best.front().scoreScaled) {
            result.best.clear();
            *newBest = true;
            return true;
        }
        if (score != result.best.front().scoreScaled) return false;
        for (const MultiFarmPlan& kept : result.best) {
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
        return static_cast<int>(result.best.size()) < kMaxTiePlans;
    };

    auto offerPicks = [&](const SmallRect& small, int64_t score, const PickedCenter* picks,
                          int count) {
        bool newBest = false;
        if (!acceptScore(score, picks, count, &newBest)) return;
        noteAcceptedScore(score); // v3.15.2（brute）：剪枝下界（只增不减）
        // 只有真正进入候选集的方案才构造昂贵的挂机点覆盖列表；绝大多数位置不需要。
        std::vector<Candidate> cs;
        cs.reserve(static_cast<size_t>(count));
        MultiFarmPlan plan;
        plan.smallMinX = small.minX;
        plan.smallMinZ = small.minZ;
        plan.smallMaxX = small.maxX;
        plan.smallMaxZ = small.maxZ;
        plan.scoreScaled = score;
        plan.score = static_cast<double>(score) / static_cast<double>(kWeightScale);
        plan.portals.reserve(static_cast<size_t>(count));
        plan.windows.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            Candidate c;
            c.nx = picks[i].nx;
            c.nz = picks[i].nz;
            c.cx = c.nx * 8;
            c.cz = c.nz * 8;
            cs.push_back(c);
            MultiFarmPortal port;
            port.netherX = c.nx;
            port.netherZ = c.nz;
            port.overX = c.cx;
            port.overZ = c.cz;
            plan.portals.push_back(port);
            MultiFarmWindow w;
            w.minX = c.cx - kWindowHalf;
            w.maxX = c.cx + kWindowHalf - 1;
            w.minZ = c.cz - kWindowHalf;
            w.maxZ = c.cz + kWindowHalf - 1;
            plan.windows.push_back(w);
        }
        result.best.push_back(std::move(plan));
        if (newBest) notifyBest(result.best.back());
    };

    // 中心初始解（构造于搜索开始前，保证任何取消/超时路径都至少有一个可行结果）。
    auto offerInitial = [&](MultiFarmPlan& plan, const std::vector<Candidate>& cs) {
        std::vector<PickedCenter> picks;
        picks.reserve(cs.size());
        for (const Candidate& c : cs) picks.push_back(PickedCenter{ c.nx, c.nz });
        bool newBest = false;
        if (!acceptScore(plan.scoreScaled, picks.data(), static_cast<int>(picks.size()), &newBest))
            return;
        noteAcceptedScore(plan.scoreScaled); // v3.15.2（brute）：初始可行解即剪枝下界
        result.best.push_back(plan);
        if (newBest) notifyBest(result.best.back());
    };

    auto progressNow = [&](double value) {
        if (!opts.progress) return;
        MultiFarmProgress mp;
        mp.fraction = value;
        mp.bestScore = result.best.empty() ? 0 : result.best.front().scoreScaled;
        const int64_t now = nowMs();
        mp.elapsedMs = now - startMs;
        mp.sinceBestMs = now - lastBestMs;
        mp.sampleCount = scoreStats.sampleCount;
        mp.sampleMean = scoreStats.mean;
        mp.sampleStddev = scoreStats.stddev();
        opts.progress(mp);
    };

    // 以搜索中心为起点，生成小方形中心的海螺（方形螺旋）轨迹。步长 8：只有 8 格点阵有实际意义。
    auto spiralCenter = [&](int ring, int idx, int step, int& ox, int& oz) {
        if (ring == 0) {
            ox = 0;
            oz = 0;
            return;
        }
        const int per = (2 * ring) / step;
        const int side = (std::max)(1, per);
        int k = idx;
        const int total = 4 * side;
        k %= total;
        const int r = ring;
        if (k < side) { ox = -r + k * step; oz = -r; }
        else if (k < 2 * side) { ox = r; oz = -r + (k - side) * step; }
        else if (k < 3 * side) { ox = r - (k - 2 * side) * step; oz = r; }
        else { ox = -r; oz = r - (k - 3 * side) * step; }
    };

    int64_t lastProgressMs = startMs;
    int64_t tPlanUs = 0;
    int processed = 0;

    // 初始可行解：中心处小方形 + 按与中心距离最近的 K 个点阵中心
    {
        SmallRect small{ opts.centerX - opts.scatterHalf, opts.centerZ - opts.scatterHalf,
                         opts.centerX + opts.scatterHalf, opts.centerZ + opts.scatterHalf };
        std::vector<Candidate> cs;
        if (candidateCenters(small, cs) && static_cast<int>(cs.size()) >= opts.portalCount) {
            std::sort(cs.begin(), cs.end(), [&](const Candidate& a, const Candidate& b) {
                const int64_t da = (int64_t)(a.cx - opts.centerX) * (a.cx - opts.centerX) +
                                   (int64_t)(a.cz - opts.centerZ) * (a.cz - opts.centerZ);
                const int64_t db = (int64_t)(b.cx - opts.centerX) * (b.cx - opts.centerX) +
                                   (int64_t)(b.cz - opts.centerZ) * (b.cz - opts.centerZ);
                if (da != db) return da < db;
                if (a.nz != b.nz) return a.nz < b.nz;
                return a.nx < b.nx;
            });
            cs.resize(static_cast<size_t>(opts.portalCount));
            ScoreMap sm;
            buildScoreMap(cs, sm);
            MultiFarmPlan initial = makePlanFromCandidates(small, cs, sm.score);
            offerInitial(initial, cs);
            progressNow(0.01);
        }
    }

    // ---- 并发/串行搜索 ----

    bool anySmall = false;

    // 每个位置最多保存 min(K, 20000) 个选中点（候选过多时原实现同样截断到 20000）。
    const int pickAlloc = (std::min)(opts.portalCount, kMaxCandidates);
    int resolvedThreads = resolveMultiFarmThreads(opts);
    // 每个线程的暂存内存估算：网格掩码/权重 + 候选/掩码引用。极端参数下限制线程数，
    // 避免相对原单线程实现成倍放大内存。
    int64_t perWorkerBytes = 0;
    {
        const int64_t gridSpan = 2LL * opts.scatterHalf + 2LL * kWindowHalf;
        const int64_t gridDim = gridSpan / kChunk + 3;
        const int64_t gridCells = gridDim * gridDim;
        const int64_t candPerDim = 2LL * opts.scatterHalf / 8 + 2;
        const int64_t candidates = candPerDim * candPerDim;
        perWorkerBytes = gridCells * static_cast<int64_t>(sizeof(ChunkMask) + sizeof(int64_t) +
                                                          sizeof(uint32_t))
                       + candidates * static_cast<int64_t>(sizeof(Candidate) + 1)
                       + candidates * static_cast<int64_t>(sizeof(CandidateMaskRef))
                       + 64 * 1024;
    }
    int workerCount = resolvedThreads;
    if (workerCount > 1 && perWorkerBytes > 0 &&
        perWorkerBytes * static_cast<int64_t>(workerCount) > kWorkspaceMemoryBudget) {
        const int64_t allowed = kWorkspaceMemoryBudget / perWorkerBytes;
        workerCount = static_cast<int>((std::max)(int64_t(2), allowed));
        if (workerCount > resolvedThreads) workerCount = resolvedThreads;
    }
    if (static_cast<int64_t>(totalSmallSquares) <= static_cast<int64_t>(workerCount))
        workerCount = 1;

    std::vector<PositionWorkspace> workspaces(static_cast<size_t>(workerCount));
    std::vector<WorkerStats> workerStats(static_cast<size_t>(workerCount));

    SearchAbort abortState;
    abortState.opts = &opts;
    abortState.startMs = startMs;

    // v3.19.y（strict-mf-local）：GPU 局域交换输出在归并时再次校验；非法结果计数后报错。
    std::atomic<int64_t> invalidLocalResults{ 0 };

    // 单位置评估：只读取上面的只读数据 + 本线程 workspace；返回结果写入 out/picks。
    auto evaluatePosition = [&](const SmallRect& small, PositionWorkspace& ws, PositionResult& out,
                                const Candidate* gpuPool, PickedCenter* picks,
                                WorkerStats& stats, const int64_t* gpuLocalScore,
                                const int32_t* gpuLocalPickSlots, int gpuLocalPick) -> bool {
        out = PositionResult{};
        out.small = small;
        if (abortState.check()) return false;
        const int64_t tStage0 = profile ? nowUs() : 0;
        int nMinX = 0, nMaxX = 0, nMinZ = 0, nMaxZ = 0;
        if (!candidateBounds(small, nMinX, nMaxX, nMinZ, nMaxZ)) return false;
        const int64_t totalCandidates = static_cast<int64_t>(nMaxX - nMinX + 1) *
                                        static_cast<int64_t>(nMaxZ - nMinZ + 1);
        if (totalCandidates < opts.portalCount) return false;
        // v3.15.2（brute）：满覆盖上界是 O(1) 的，可在候选扫描之前直接剪枝。
        // 任意位置 K 窗口并集 ⊆ 小方形外扩 128 的区域 R ⇒ score ≤ 256·Σ_{chunk∈R} v。
        // （严格不等式：同分方案不可能被丢，理由见文件各处注释与研究文档的证明。）
        if (pruneEnabled && fullCoverBoundEnabled) {
            const int rMinCX = floorDiv(small.minX - kWindowHalf, kChunk);
            const int rMaxCX = floorDiv(small.maxX + kWindowHalf - 1, kChunk);
            const int rMinCZ = floorDiv(small.minZ - kWindowHalf, kChunk);
            const int rMaxCZ = floorDiv(small.maxZ + kWindowHalf - 1, kChunk);
            const int64_t fullUb =
                multifarm::fullCoverUpperBound(fullCoverPrefix, rMinCX, rMaxCX, rMinCZ, rMaxCZ);
            if (fullUb < bestSeenScore.load(std::memory_order_relaxed)) {
                out.pruned = true;
                prunedPositions.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
        }
        const auto betterSingle = [](const Candidate& a, const Candidate& b) {
            if (a.singleScore != b.singleScore) return a.singleScore > b.singleScore;
            if (a.nz != b.nz) return a.nz < b.nz;
            return a.nx < b.nx;
        };
        int pick = 0;
        int poolN = 0;
        if (gpuPool != nullptr) {
            // v3.18.5：GPU 已按 (score desc, nz asc, nx asc) 产出本位置 top poolN；直接使用，
            // 不再由 CPU 扫描 score table。poolN 必须与 GPU 预计算时一致。
            pick = (std::min)(opts.portalCount, static_cast<int>(totalCandidates));
            poolN = (std::min)(static_cast<int>(totalCandidates),
                               (std::max)(pick + 8, pick * 4));
            ws.candidates.assign(gpuPool, gpuPool + poolN);
        } else if (totalCandidates > kMaxCandidates) {
            // 候选很多时按与搜索中心的距离预筛（与原实现一致），再对窗口分数排序。
            // v3.17.2: totalCandidates > kMaxCandidates. The old path materialized
            // and sorted the whole candidate lattice, then kept the kMax nearest
            // centers. Select those kMax centers by distance without sorting the
            // lattice: binary-search the k-th squared distance, enumerate the
            // < threshold rows as intervals, and take only the boundary ties in
            // (nz asc, nx asc) order. Then the top-pool score selection reuses the
            // row RMQ (exact max per interval) and stops early.
            const int rows = nMaxZ - nMinZ + 1;
            const int cols = nMaxX - nMinX + 1;
            const int64_t kWant = (std::min<int64_t>)(kMaxCandidates,
                                                      static_cast<int64_t>(rows) * cols);
            const int64_t cxCenter = opts.centerX;
            const int64_t czCenter = opts.centerZ;
            const auto dist2For = [&](int nx, int nz) {
                const int64_t dx = static_cast<int64_t>(nx) * 8 - cxCenter;
                const int64_t dz = static_cast<int64_t>(nz) * 8 - czCenter;
                return dx * dx + dz * dz;
            };
            int64_t maxD2 = 0;
            for (int nz : { nMinZ, nMaxZ })
                for (int nx : { nMinX, nMaxX }) maxD2 = (std::max)(maxD2, dist2For(nx, nz));
            const auto countWithin = [&](int64_t d2Limit) -> int64_t {
                if (d2Limit < 0) return 0;
                int64_t count = 0;
                for (int nz = nMinZ; nz <= nMaxZ; ++nz) {
                    const int64_t dz = static_cast<int64_t>(nz) * 8 - czCenter;
                    const int64_t rem = d2Limit - dz * dz;
                    if (rem < 0) continue;
                    int64_t dxMax = static_cast<int64_t>(std::sqrt(static_cast<double>(rem)));
                    while ((dxMax + 1) * (dxMax + 1) <= rem) ++dxMax;
                    while (dxMax > 0 && dxMax * dxMax > rem) --dxMax;
                    int nxLo = static_cast<int>(ceilDiv(cxCenter - dxMax, 8));
                    int nxHi = static_cast<int>(floorDiv(cxCenter + dxMax, 8));
                    nxLo = (std::max)(nxLo, nMinX);
                    nxHi = (std::min)(nxHi, nMaxX);
                    if (nxHi >= nxLo) count += nxHi - nxLo + 1;
                }
                return count;
            };
            int64_t loD = -1;
            int64_t hiD = maxD2;
            while (loD + 1 < hiD) {
                const int64_t mid = loD + (hiD - loD) / 2;
                if (countWithin(mid) >= kWant) hiD = mid;
                else loD = mid;
            }
            const int64_t threshold = hiD;
            const int64_t countLess = countWithin(threshold - 1);
            int64_t boundaryNeed = kWant - countLess;
            ws.candRowLo.assign(static_cast<size_t>(rows), 0);
            ws.candRowHi.assign(static_cast<size_t>(rows), -1);
            ws.boundaryScratch.clear();
            int64_t interiorCount = 0;
            for (int rz = 0; rz < rows; ++rz) {
                const int nz = nMinZ + rz;
                const int64_t dz = static_cast<int64_t>(nz) * 8 - czCenter;
                const int64_t rem = (threshold - 1) - dz * dz;
                if (rem < 0) continue;
                int64_t dxMax = static_cast<int64_t>(std::sqrt(static_cast<double>(rem)));
                while ((dxMax + 1) * (dxMax + 1) <= rem) ++dxMax;
                while (dxMax > 0 && dxMax * dxMax > rem) --dxMax;
                int nxLo = static_cast<int>(ceilDiv(cxCenter - dxMax, 8));
                int nxHi = static_cast<int>(floorDiv(cxCenter + dxMax, 8));
                nxLo = (std::max)(nxLo, nMinX);
                nxHi = (std::min)(nxHi, nMaxX);
                if (nxHi >= nxLo) {
                    ws.candRowLo[static_cast<size_t>(rz)] = nxLo;
                    ws.candRowHi[static_cast<size_t>(rz)] = nxHi;
                    interiorCount += nxHi - nxLo + 1;
                }
            }
            (void)interiorCount;
            if (boundaryNeed > 0) {
                for (int rz = 0; rz < rows; ++rz) {
                    const int nz = nMinZ + rz;
                    const int64_t dz = static_cast<int64_t>(nz) * 8 - czCenter;
                    const int64_t rem = threshold - dz * dz;
                    if (rem < 0) continue;
                    int64_t dxMax = static_cast<int64_t>(std::sqrt(static_cast<double>(rem)));
                    while ((dxMax + 1) * (dxMax + 1) <= rem) ++dxMax;
                    while (dxMax > 0 && dxMax * dxMax > rem) --dxMax;
                    for (int side = -1; side <= 1; side += 2) {
                        const int64_t target = (side < 0) ? cxCenter - dxMax : cxCenter + dxMax;
                        int nx = (side < 0) ? static_cast<int>(ceilDiv(target, 8))
                                            : static_cast<int>(floorDiv(target, 8));
                        if (nx < nMinX || nx > nMaxX) continue;
                        if (dist2For(nx, nz) != threshold) continue;
                        Candidate c;
                        c.nx = nx;
                        c.nz = nz;
                        c.cx = nx * 8;
                        c.cz = nz * 8;
                        ws.boundaryScratch.push_back(c);
                    }
                }
                std::sort(ws.boundaryScratch.begin(), ws.boundaryScratch.end(),
                          [](const Candidate& a, const Candidate& b) {
                              if (a.nz != b.nz) return a.nz < b.nz;
                              return a.nx < b.nx;
                          });
                if (static_cast<int64_t>(ws.boundaryScratch.size()) > boundaryNeed)
                    ws.boundaryScratch.resize(static_cast<size_t>(boundaryNeed));
                for (const Candidate& c : ws.boundaryScratch) {
                    const int rz = c.nz - nMinZ;
                    if (ws.candRowHi[static_cast<size_t>(rz)] < ws.candRowLo[static_cast<size_t>(rz)]) {
                        ws.candRowLo[static_cast<size_t>(rz)] = c.nx;
                        ws.candRowHi[static_cast<size_t>(rz)] = c.nx;
                    } else {
                        ws.candRowLo[static_cast<size_t>(rz)] =
                            (std::min)(ws.candRowLo[static_cast<size_t>(rz)], c.nx);
                        ws.candRowHi[static_cast<size_t>(rz)] =
                            (std::max)(ws.candRowHi[static_cast<size_t>(rz)], c.nx);
                    }
                }
            }
            pick = (std::min)(opts.portalCount, static_cast<int>(kWant));
            poolN = (std::min)(static_cast<int>(kWant),
                               (std::max)(pick + 8, pick * 4));
            ws.candidates.clear();
            ws.candidates.reserve(static_cast<size_t>(poolN) + 1);
            if (cpuScoreFrameUsed) {
                ws.rowMaxScore.resize(static_cast<size_t>(rows));
                ws.rowOrder.clear();
                ws.rowOrder.reserve(static_cast<size_t>(rows));
                for (int rz = 0; rz < rows; ++rz) {
                    if (ws.candRowHi[static_cast<size_t>(rz)] <
                        ws.candRowLo[static_cast<size_t>(rz)])
                        continue;
                    ws.rowMaxScore[static_cast<size_t>(rz)] = scoreRowMax(
                        nMinZ - cpuScoreFrame.minNz + rz,
                        ws.candRowLo[static_cast<size_t>(rz)] - cpuScoreFrame.minNx,
                        ws.candRowHi[static_cast<size_t>(rz)] - cpuScoreFrame.minNx);
                    ws.rowOrder.push_back(rz);
                }
                std::sort(ws.rowOrder.begin(), ws.rowOrder.end(), [&](int a, int b) {
                    const int64_t va = ws.rowMaxScore[static_cast<size_t>(a)];
                    const int64_t vb = ws.rowMaxScore[static_cast<size_t>(b)];
                    if (va != vb) return va > vb;
                    return a < b;
                });
                bool sorted = false;
                for (int rz : ws.rowOrder) {
                    if (static_cast<int>(ws.candidates.size()) == poolN &&
                        ws.rowMaxScore[static_cast<size_t>(rz)] <
                            ws.candidates.back().singleScore)
                        break;
                    const int nz = nMinZ + rz;
                    const int64_t* row =
                        cpuScoreFrame.scores.data() +
                        static_cast<size_t>(nz - cpuScoreFrame.minNz) *
                            static_cast<size_t>(cpuScoreFrame.nxCount) +
                        static_cast<size_t>(ws.candRowLo[static_cast<size_t>(rz)] -
                                            cpuScoreFrame.minNx);
                    const int rowW = ws.candRowHi[static_cast<size_t>(rz)] -
                                     ws.candRowLo[static_cast<size_t>(rz)] + 1;
                    for (int rx = 0; rx < rowW; ++rx) {
                        Candidate c;
                        c.nx = ws.candRowLo[static_cast<size_t>(rz)] + rx;
                        c.nz = nz;
                        c.cx = c.nx * 8;
                        c.cz = c.nz * 8;
                        c.singleScore = row[rx];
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
            } else {
                // No exact frame: fall back to the old selected-candidate materialization.
                ws.boundaryScratch.clear();
                for (int rz = 0; rz < rows; ++rz) {
                    if (ws.candRowHi[static_cast<size_t>(rz)] <
                        ws.candRowLo[static_cast<size_t>(rz)])
                        continue;
                    for (int nx = ws.candRowLo[static_cast<size_t>(rz)];
                         nx <= ws.candRowHi[static_cast<size_t>(rz)]; ++nx) {
                        Candidate c;
                        c.nx = nx;
                        c.nz = nMinZ + rz;
                        c.cx = nx * 8;
                        c.cz = c.nz * 8;
                        c.singleScore = singleWindowScore(c.cx, c.cz);
                        ws.candidates.push_back(c);
                    }
                }
                std::sort(ws.candidates.begin(), ws.candidates.end(), betterSingle);
                if (static_cast<int>(ws.candidates.size()) > poolN)
                    ws.candidates.resize(static_cast<size_t>(poolN));
            }
        } else {
            // v3.15.x（perf-multi-farm）：直接在点阵上在线筛选单窗口分数最高的 poolN 个候选，
            // 不再先物化全部候选再 partial_sort —— 每个位置省掉数百 KB 的内存写，
            // 多线程下也显著降低 L3/内存带宽压力。筛选排序结果与原 partial_sort 逐位一致。
            pick = (std::min)(opts.portalCount, static_cast<int>(totalCandidates));
            poolN = (std::min)(static_cast<int>(totalCandidates),
                               (std::max)(pick + 8, pick * 4));
            ws.candidates.clear();
            ws.candidates.reserve(static_cast<size_t>(poolN) + 1);
            bool sorted = false;
            const bool rowPrune = cpuScoreFrameUsed &&
                                  nMinX >= cpuScoreFrame.minNx && nMaxX <= cpuScoreFrame.maxNx &&
                                  nMinZ >= cpuScoreFrame.minNz && nMaxZ <= cpuScoreFrame.maxNz;
            if (rowPrune) {
                // v3.17.1: process score-table rows from highest row-max downward.
                // Row max is an upper bound for all candidates in that row; rows
                // below the current pool's worst cannot change the top-pool.
                const int rowCount = nMaxZ - nMinZ + 1;
                const int colCount = nMaxX - nMinX + 1;
                ws.rowMaxScore.resize(static_cast<size_t>(rowCount));
                ws.rowOrder.resize(static_cast<size_t>(rowCount));
                for (int rz = 0; rz < rowCount; ++rz) {
                    ws.rowMaxScore[static_cast<size_t>(rz)] =
                        scoreRowMax(nMinZ - cpuScoreFrame.minNz + rz,
                                    nMinX - cpuScoreFrame.minNx, nMaxX - cpuScoreFrame.minNx);
                    ws.rowOrder[static_cast<size_t>(rz)] = rz;
                }
                std::sort(ws.rowOrder.begin(), ws.rowOrder.end(), [&](int a, int b) {
                    const int64_t va = ws.rowMaxScore[static_cast<size_t>(a)];
                    const int64_t vb = ws.rowMaxScore[static_cast<size_t>(b)];
                    if (va != vb) return va > vb;
                    return a < b;
                });
                int64_t scanned = 0;
                for (int oi = 0; oi < rowCount; ++oi) {
                    const int rz = ws.rowOrder[static_cast<size_t>(oi)];
                    if (static_cast<int>(ws.candidates.size()) == poolN &&
                        ws.rowMaxScore[static_cast<size_t>(rz)] <
                            ws.candidates.back().singleScore)
                        break;
                    const int nz = nMinZ + rz;
                    const int64_t* row =
                        cpuScoreFrame.scores.data() +
                        static_cast<size_t>(nz - cpuScoreFrame.minNz) *
                            static_cast<size_t>(cpuScoreFrame.nxCount) +
                        static_cast<size_t>(nMinX - cpuScoreFrame.minNx);
                    for (int rx = 0; rx < colCount; ++rx) {
                        if ((scanned++ & 1023) == 1023 && abortState.check()) return false;
                        Candidate c;
                        c.nx = nMinX + rx;
                        c.nz = nz;
                        c.cx = c.nx * 8;
                        c.cz = c.nz * 8;
                        c.singleScore = row[rx];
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
            } else {
                int64_t scanned = 0;
                for (int nz = nMinZ; nz <= nMaxZ; ++nz) {
                    for (int nx = nMinX; nx <= nMaxX; ++nx) {
                        if ((scanned++ & 1023) == 1023 && abortState.check()) return false;
                        Candidate c;
                        c.nx = nx;
                        c.nz = nz;
                        c.cx = nx * 8;
                        c.cz = nz * 8;
                        c.singleScore = singleWindowScore(c.cx, c.cz);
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
            }
            if (!sorted) std::sort(ws.candidates.begin(), ws.candidates.end(), betterSingle);
        }
        if (profile) stats.candidateUs += nowUs() - tStage0;

        // v3.15.2（brute）：可证明上界剪枝（严格不等式 ⇒ 保最优性）。
        // 上界一：ws.candidates 已按 betterSingle 排序 ⇒ 前 pick 个即池内单窗口得分最大的
        //   pick 个；任意 pick 窗口并集得分 ≤ 这些窗口单窗口得分之和 ≤ 前 pick 个之和。
        // 上界二：并集 ⊆ 小方形外扩 128 的区域 R ⇒ 得分 ≤ 256·Σ_{chunk∈R} v_chunk（满覆盖）。
        // 取两者最小值作为 ub。ub < 当前已接受最优分（只增不减）时，本位置的贪心结果严格
        // 小于最优分，不可能改写最优/同分集合。同分方案也不会被丢：同分需要
        // ub ≥ 最终最优分 ≥ 当前已接受最优分。
        if (pruneEnabled && pick > 0) {
            int64_t ub = 0;
            for (int i = 0; i < pick; ++i)
                ub += ws.candidates[static_cast<size_t>(i)].singleScore;
            if (fullCoverBoundEnabled) {
                const int rMinCX = floorDiv(small.minX - kWindowHalf, kChunk);
                const int rMaxCX = floorDiv(small.maxX + kWindowHalf - 1, kChunk);
                const int rMinCZ = floorDiv(small.minZ - kWindowHalf, kChunk);
                const int rMaxCZ = floorDiv(small.maxZ + kWindowHalf - 1, kChunk);
                const int64_t fullUb =
                    multifarm::fullCoverUpperBound(fullCoverPrefix, rMinCX, rMaxCX, rMinCZ, rMaxCZ);
                if (fullUb < ub) ub = fullUb;
            }
            const int64_t bestNow = bestSeenScore.load(std::memory_order_relaxed);
            if (ub < bestNow) {
                out.pruned = true;
                prunedPositions.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
        }

        // v3.19.y（strict-mf-local）：GPU 已给出该位置的局域最优选中槽与精确并集得分。
        // 这里只做轻量校验（槽合法/互异、得分非负）并重建 picks —— 不再做任何 CPU 候选
        // 扫描、容斥/掩码并集或局域交换（与 CPU 结果逐位一致，由 GPU 自检 + 对照测试保证）。
        if (gpuLocalScore != nullptr) {
            if (gpuLocalPickSlots == nullptr || gpuLocalPick != pick || pick < 1 ||
                pick > 16 || poolN > 64) {
                invalidLocalResults.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            std::array<uint8_t, 64> seen{};
            for (int i = 0; i < pick; ++i) {
                const int slot = gpuLocalPickSlots[i];
                if (slot < 0 || slot >= poolN || seen[static_cast<size_t>(slot)] != 0) {
                    invalidLocalResults.fetch_add(1, std::memory_order_relaxed);
                    return false;
                }
                seen[static_cast<size_t>(slot)] = 1;
                const Candidate& c = ws.candidates[static_cast<size_t>(slot)];
                picks[static_cast<size_t>(i)].nx = c.nx;
                picks[static_cast<size_t>(i)].nz = c.nz;
            }
            if (*gpuLocalScore < 0) {
                invalidLocalResults.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            out.score = *gpuLocalScore;
            out.pickCount = static_cast<int32_t>(pick);
            out.valid = true;
            return true;
        }

        ws.selection.resize(static_cast<size_t>(pick));
        ws.inSelection.assign(ws.candidates.size(), 0);
        for (int i = 0; i < pick; ++i) {
            ws.selection[static_cast<size_t>(i)] = i;
            ws.inSelection[static_cast<size_t>(i)] = 1;
        }
        // v3.15.2（brute）：局部交换评分路径选择。
        // K ≤ 8 且微格前缀可用时，用容斥 O(2^K) 次 O(1) 矩形查询精确求并集得分
        // （与掩码 OR 路径逐位同值）；否则保留原掩码路径（K 大时 2^K 不划算）。
        const bool useMicroScore =
            microScoreUsed && pick >= 1 && pick <= multifarm::kMaxInclusionExclusionWindows;
        const int gridMinCX = floorDiv(small.minX - kWindowHalf, kChunk);
        const int gridMinCZ = floorDiv(small.minZ - kWindowHalf, kChunk);
        const int gridMaxCX = floorDiv(small.maxX + kWindowHalf - 1, kChunk);
        const int gridMaxCZ = floorDiv(small.maxZ + kWindowHalf - 1, kChunk);
        const int gridW = gridMaxCX - gridMinCX + 1;
        const int gridH = gridMaxCZ - gridMinCZ + 1;
        const int64_t tMask0 = profile ? nowUs() : 0;
        if (!useMicroScore) {
            ws.gridCellWeight.resize(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
            for (int lz = 0; lz < gridH; ++lz) {
                for (int lx = 0; lx < gridW; ++lx) {
                    const int cx = gridMinCX + lx;
                    const int cz = gridMinCZ + lz;
                    int64_t w = slimeAt(cx, cz) ? weightAt(cx, cz) : 0;
                    ws.gridCellWeight[static_cast<size_t>(lz) * static_cast<size_t>(gridW) +
                                       static_cast<size_t>(lx)] = (w > 0) ? w : 0;
                }
            }
            ws.maskRefs.resize(static_cast<size_t>(poolN));
            for (int i = 0; i < poolN; ++i)
                ws.maskRefs[static_cast<size_t>(i)] =
                    maskRefFor(ws.candidates[static_cast<size_t>(i)]);
        }
        if (profile) stats.maskUs += nowUs() - tMask0;

        const int64_t tScore0 = profile ? nowUs() : 0;
        auto scoreIe = [&](const std::vector<int>& idx) -> int64_t {
            int minXs[multifarm::kMaxInclusionExclusionWindows];
            int maxXs[multifarm::kMaxInclusionExclusionWindows];
            int minZs[multifarm::kMaxInclusionExclusionWindows];
            int maxZs[multifarm::kMaxInclusionExclusionWindows];
            for (int i = 0; i < pick; ++i) {
                const Candidate& c =
                    ws.candidates[static_cast<size_t>(idx[static_cast<size_t>(i)])];
                minXs[i] = c.cx - kWindowHalf;
                maxXs[i] = c.cx + kWindowHalf - 1;
                minZs[i] = c.cz - kWindowHalf;
                maxZs[i] = c.cz + kWindowHalf - 1;
            }
            return multifarm::unionScoreInclusionExclusion(microPrefix, minXs, maxXs, minZs, maxZs,
                                                           pick);
        };
        // 掩码 OR 评分（K > 8 或微格前缀不可用时使用；与容斥路径逐位同值）。
        auto scoreMask = [&](const std::vector<int>& idx) -> int64_t {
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
        int64_t bestLocal = 0;
        if (useMicroScore) {
            bestLocal = scoreIe(ws.selection);
        } else {
            ws.unionMasks.resize(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
            ws.unionStamp.resize(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
            ws.unionTouched.reserve(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
            bestLocal = scoreMask(ws.selection);
        }
        for (int pass = 0; pass < 2; ++pass) {
            if (abortState.check()) return false;
            bool improved = false;
            for (int si = 0; si < pick && !improved; ++si) {
                for (int ci = 0; ci < poolN; ++ci) {
                    if (ws.inSelection[static_cast<size_t>(ci)]) continue;
                    ws.trial = ws.selection;
                    ws.trial[static_cast<size_t>(si)] = ci;
                    const int64_t v = useMicroScore ? scoreIe(ws.trial) : scoreMask(ws.trial);
                    if (v > bestLocal) {
                        ws.inSelection[static_cast<size_t>(ws.selection[static_cast<size_t>(si)])] = 0;
                        ws.inSelection[static_cast<size_t>(ci)] = 1;
                        ws.selection.swap(ws.trial);
                        bestLocal = v;
                        improved = true;
                        break;
                    }
                    if ((ci & 31) == 31 && abortState.check()) return false;
                }
            }
            if (!improved) break;
            if (opts.timeBudgetMs > 0 && nowMs() - startMs >= opts.timeBudgetMs) return false;
        }
        if (profile) stats.scoreUs += nowUs() - tScore0;

        for (int i = 0; i < pick; ++i) {
            const Candidate& c = ws.candidates[static_cast<size_t>(ws.selection[static_cast<size_t>(i)])];
            picks[static_cast<size_t>(i)].nx = c.nx;
            picks[static_cast<size_t>(i)].nz = c.nz;
        }
        out.score = bestLocal;
        out.pickCount = static_cast<int32_t>(pick);
        out.valid = true;
        return true;
    };

    // 每批位置任务上限：避免 K 很大时把整圈结果同时放在内存里。
    int64_t wavePositionCap = kPositionWavePickBudget / (std::max)(1, pickAlloc);
    if (wavePositionCap < 1) wavePositionCap = 1;
    if (wavePositionCap > (1LL << 20)) wavePositionCap = 1LL << 20;
    const int maxWavePositions = static_cast<int>(wavePositionCap);

    WaveShared wave;
    auto workerMain = [&](int wid) {
#ifdef _WIN32
        // v3.19.1（UI 流畅度）：搜索工作线程略低于普通优先级，满载时让 GUI/动画渲染线程
        // 优先获得 CPU；只影响调度顺序，不改变 worker 数、结果或后端。
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        PositionWorkspace& ws = workspaces[static_cast<size_t>(wid)];
        WorkerStats& stats = workerStats[static_cast<size_t>(wid)];
        uint64_t seenGeneration = 0;
        for (;;) {
            const SmallRect* wavePositions = nullptr;
            int waveCount = 0;
            std::vector<PositionResult>* waveResults = nullptr;
            PickedCenter* wavePicks = nullptr;
            {
                std::unique_lock<std::mutex> lk(wave.mutex);
                wave.cvWork.wait(lk, [&] { return wave.generation != seenGeneration || wave.stop; });
                if (wave.stop) return;
                seenGeneration = wave.generation;
                wavePositions = wave.positions;
                waveCount = wave.positionCount;
                waveResults = wave.results;
                wavePicks = wave.picks;
            }
            try {
                // 动态领取本批位置：负载均衡交给原子计数器（结果仍按位置下标归并，确定性不变）。
                for (;;) {
                    const int i = wave.nextIndex.fetch_add(1, std::memory_order_relaxed);
                    if (i >= waveCount) break;
                    if (abortState.check()) continue;
                    const Candidate* gpuPool =
                        (wave.gpuPools && wave.gpuPoolN > 0)
                            ? wave.gpuPools + static_cast<size_t>(i) * static_cast<size_t>(wave.gpuPoolN)
                            : nullptr;
                    const int64_t* localScore =
                        (wave.gpuLocalScores && wave.gpuLocalPick > 0)
                            ? wave.gpuLocalScores + static_cast<size_t>(i)
                            : nullptr;
                    const int32_t* localPicks =
                        (wave.gpuLocalPickSlots && wave.gpuLocalPick > 0)
                            ? wave.gpuLocalPickSlots +
                                  static_cast<size_t>(i) * static_cast<size_t>(wave.gpuLocalPick)
                            : nullptr;
                    evaluatePosition(wavePositions[i], ws,
                                     (*waveResults)[static_cast<size_t>(i)],
                                     gpuPool,
                                     wavePicks + static_cast<size_t>(i) *
                                                     static_cast<size_t>(pickAlloc),
                                     stats, localScore, localPicks, wave.gpuLocalPick);
                }
            } catch (...) {
                {
                    std::lock_guard<std::mutex> lk(wave.mutex);
                    if (!wave.hasException) {
                        wave.workerException = std::current_exception();
                        wave.hasException = true;
                    }
                    wave.stop = true;
                }
                wave.cvWork.notify_all();
            }
            bool last = false;
            {
                std::lock_guard<std::mutex> lk(wave.mutex);
                last = (--wave.pending == 0);
            }
            if (last) wave.cvDone.notify_one();
        }
    };

    std::vector<std::thread> workerThreads;
    auto stopWorkers = [&]() {
        if (workerThreads.empty()) return;
        {
            std::lock_guard<std::mutex> lk(wave.mutex);
            wave.stop = true;
        }
        wave.cvWork.notify_all();
        for (std::thread& t : workerThreads) {
            if (t.joinable()) t.join();
        }
        workerThreads.clear();
    };
    struct WorkerJoinGuard {
        std::function<void()> stop;
        ~WorkerJoinGuard() { stop(); }
    } workerJoinGuard{ stopWorkers };

    if (workerCount > 1) {
        workerThreads.reserve(static_cast<size_t>(workerCount));
        for (int w = 0; w < workerCount; ++w)
            workerThreads.emplace_back([&, w] { workerMain(w); });
    }

    std::vector<PositionResult> waveResults;
    std::vector<PickedCenter> wavePicks;
    PickedCenter* dispatchPicks = nullptr;

    auto dispatchWave = [&](const SmallRect* wavePositions, int waveCount,
                            std::vector<PositionResult>& resultsOut, const Candidate* gpuPools,
                            int gpuPoolN, const int64_t* localScores,
                            const int32_t* localPickSlots, int localPick) {
        {
            std::lock_guard<std::mutex> lk(wave.mutex);
            wave.positions = wavePositions;
            wave.positionCount = waveCount;
            wave.results = &resultsOut;
            wave.picks = dispatchPicks;
            wave.gpuPools = gpuPools;
            wave.gpuPoolN = gpuPoolN;
            wave.gpuLocalScores = localScores;
            wave.gpuLocalPickSlots = localPickSlots;
            wave.gpuLocalPick = localPick;
            wave.nextIndex.store(0, std::memory_order_relaxed);
            wave.pending = workerCount;
            ++wave.generation;
        }
        wave.cvWork.notify_all();
        {
            std::unique_lock<std::mutex> lk(wave.mutex);
            wave.cvDone.wait(lk, [&] { return wave.pending == 0; });
            if (wave.hasException) {
                std::exception_ptr ex = wave.workerException;
                wave.workerException = nullptr;
                wave.hasException = false;
                std::rethrow_exception(ex);
            }
        }
    };

    // v3.15.x（perf-multi-farm）：并行归并时结果会在极短时间内批量到达，若沿用“每 4 个位置
    // 一次”会向 GUI 事件队列一次灌入成千上万个进度回调（实测小规模搜索多出约 90ms 界面开销）。
    // 这里改为按墙钟限速（50ms），只影响进度回调的频率，不影响搜索结果与回调语义。
    auto progressCadence = [&]() {
        if (!opts.progress) return;
        const int64_t nowProgress = nowMs();
        if (nowProgress - lastProgressMs < 50) return;
        lastProgressMs = nowProgress;
        progressNow(totalSmallSquares > 0
                        ? (std::min)(0.99, static_cast<double>(processed) /
                                               static_cast<double>(totalSmallSquares))
                        : 0.0);
    };

    bool cancelledByUser = false;
    bool outOfTime = false;
    int64_t tEvalUs = 0;

    // v3.19.0（strict-backend）：GPU 候选池 top-K 按批调用（chunking）。批条目数由
    // SLIME_MULTI_GPU_TOPK_BATCH 控制（默认 1<<18 = 262144 池条目，约 16k 位置/批；单次内核约几十 ms，
    // 避免默认 1<<20 时一次 270ms 长内核造成 QML 动画卡顿/取消响应变慢；诊断/测试/显存调优用；不改变后端）；
    // 位置数、池条目数不再是门禁 —— 旧实现的一次性 400000 位置 / 6000000 条目上限已删除。
    // 每批位置边界必须同尺寸（同一小方形大小平移，几何保证）；运行时仍校验，失败按调用失败处理。
    // 批可跨多个连续环（见下方主循环）：GpuSession::multiFarmTopK 每次调用都会重传整张
    // 得分表，跨环累积可摊薄该固定开销；posCap 至少为一个最大环的位置数（环位置数 ≤ maxRing），
    // 保证单环不拆批；上限 1<<20 个位置避免宿主内存失控。
    const int64_t gpuTopKBatchEntries = [] {
        const char* e = std::getenv("SLIME_MULTI_GPU_TOPK_BATCH");
        const int64_t v = (e && *e) ? std::atoll(e) : (int64_t{ 1 } << 18);
        return v > 0 ? v : (int64_t{ 1 } << 18);
    }();
    const int gpuTopKPosCap = static_cast<int>((std::max)(
        (std::min)(gpuTopKBatchEntries /
                       (std::max)(int64_t{ 1 }, static_cast<int64_t>(estPoolN)),
                   int64_t{ 1 } << 20),
        static_cast<int64_t>((std::max)(1, maxRing))));

    // 对一批位置调用 GPU top-K，校验并转换成 Candidate 池（按 betterSingle 排序）。
    // 校验：输出尺寸、得分与窗口得分表一致、索引落在该位置边界内、严格按
    // (score desc, flat asc) 排序（flat asc == nz asc,nx asc；重复索引会被顺序检查拒绝）。
    auto runGpuTopKBatch = [&](const SmallRect* pos, int count, std::vector<Candidate>& pools,
                               int& poolNOut, std::string& why) -> bool {
        pools.clear();
        poolNOut = 0;
        why.clear();
        if (!gpuTopKActive || count <= 0) {
            why = "GPU candidate top-K inactive";
            return false;
        }
        std::vector<int32_t> bounds;
        bounds.reserve(static_cast<size_t>(count) * 4);
        for (int i = 0; i < count; ++i) {
            int a = 0, b = 0, c = 0, d = 0;
            if (!candidateBounds(pos[i], a, b, c, d)) {
                why = "empty candidate bounds";
                return false;
            }
            if (static_cast<int64_t>(b - a + 1) != estSideX ||
                static_cast<int64_t>(d - c + 1) != estSideZ) {
                why = "candidate bounds are not uniform across positions";
                return false;
            }
            if (a < scoreNxMin || b > scoreNxMax || c < scoreNzMin || d > scoreNzMax) {
                why = "candidate bounds outside GPU score table";
                return false;
            }
            bounds.push_back(a);
            bounds.push_back(b);
            bounds.push_back(c);
            bounds.push_back(d);
        }
        MultiFarmTopKRequest req;
        req.scores = windowScoreCache.data();
        req.nxMin = scoreNxMin;
        req.nzMin = scoreNzMin;
        req.nxCount = scoreNxMax - scoreNxMin + 1;
        req.nzCount = scoreNzMax - scoreNzMin + 1;
        req.bounds = bounds.data();
        req.positionCount = count;
        req.poolN = estPoolN;
        std::vector<int64_t> outScores;
        std::vector<int32_t> outIndices;
        std::string err;
        const int64_t t0 = nowUs();
        const bool ok = opts.gpu->multiFarmTopK(req, outScores, outIndices, &err);
        gpuTopKUs += nowUs() - t0;
        const size_t expected = static_cast<size_t>(count) * static_cast<size_t>(estPoolN);
        if (!ok) {
            why = err.empty() ? "GPU candidate pool extraction failed" : err;
            return false;
        }
        if (outScores.size() != expected || outIndices.size() != expected) {
            why = "GPU candidate pool output size mismatch (" + std::to_string(outScores.size()) +
                  "/" + std::to_string(outIndices.size()) + " != " + std::to_string(expected) + ")";
            return false;
        }
        pools.resize(expected);
        const size_t nxCountTable = static_cast<size_t>(scoreNxMax - scoreNxMin + 1);
        for (int p = 0; p < count; ++p) {
            const int a = bounds[static_cast<size_t>(p) * 4 + 0];
            const int b = bounds[static_cast<size_t>(p) * 4 + 1];
            const int c = bounds[static_cast<size_t>(p) * 4 + 2];
            const int d = bounds[static_cast<size_t>(p) * 4 + 3];
            int64_t prevScore = 0;
            int64_t prevFlat = -1;
            for (int r = 0; r < estPoolN; ++r) {
                const size_t e = static_cast<size_t>(p) * static_cast<size_t>(estPoolN) +
                                 static_cast<size_t>(r);
                const int32_t idx = outIndices[e];
                const int64_t sc = outScores[e];
                if (idx < 0 || static_cast<size_t>(idx) >= windowScoreCache.size() || sc < 0) {
                    why = "GPU candidate pool output invalid";
                    return false;
                }
                if (sc != windowScoreCache[static_cast<size_t>(idx)]) {
                    why = "GPU candidate pool score mismatch with window-score table";
                    return false;
                }
                const int iz = static_cast<int>(static_cast<size_t>(idx) / nxCountTable);
                const int ix = static_cast<int>(static_cast<size_t>(idx) % nxCountTable);
                const int nx = scoreNxMin + ix;
                const int nz = scoreNzMin + iz;
                if (nx < a || nx > b || nz < c || nz > d) {
                    why = "GPU candidate pool index outside position bounds";
                    return false;
                }
                const int64_t flat = static_cast<int64_t>(idx);
                if (r > 0 && (sc > prevScore || (sc == prevScore && flat <= prevFlat))) {
                    why = "GPU candidate pool output order invalid";
                    return false;
                }
                prevScore = sc;
                prevFlat = flat;
                Candidate cand;
                cand.nx = nx;
                cand.nz = nz;
                cand.cx = nx * 8;
                cand.cz = nz * 8;
                cand.singleScore = sc;
                pools[e] = cand;
            }
        }
        poolNOut = estPoolN;
        return true;
    };

    // v3.19.y（strict-mf-local）：对一批位置调用 GPU 局域交换 + 精确并集评分。
    // 输入 pool 来自 runGpuTopKBatch（同批、同 poolN，已按 betterSingle 排序）。
    // 校验：输出规模、选择槽合法且互异、得分落在 [max 单选分, 单选分之和]（精确并集的
    // 必要性质）；任何不符 → 严格模式报 local-search 阶段错误，绝不回退 CPU 评分。
    auto runGpuLocalSearchBatch = [&](int count, const std::vector<Candidate>& pools, int poolNIn,
                                      std::vector<int64_t>& scores,
                                      std::vector<int32_t>& pickSlots,
                                      std::string& why) -> bool {
        scores.clear();
        pickSlots.clear();
        why.clear();
        if (!gpuLocalSearchActive || count <= 0) {
            why = "GPU local search inactive";
            return false;
        }
        const int pick = estPick;
        if (pick < 1 || pick > 16 || poolNIn != estPoolN || poolNIn > 64 ||
            pools.size() != static_cast<size_t>(count) * static_cast<size_t>(poolNIn)) {
            why = "unexpected local-search pick/pool shape";
            return false;
        }
        const size_t poolTotal = static_cast<size_t>(count) * static_cast<size_t>(poolNIn);
        std::vector<int32_t> poolFlat(poolTotal);
        const int64_t nxCountTable = static_cast<int64_t>(scoreNxMax) - scoreNxMin + 1;
        for (size_t e = 0; e < poolTotal; ++e) {
            const Candidate& c = pools[e];
            if (c.nx < scoreNxMin || c.nx > scoreNxMax || c.nz < scoreNzMin ||
                c.nz > scoreNzMax) {
                why = "candidate pool entry outside score table";
                return false;
            }
            const int64_t flat = (static_cast<int64_t>(c.nz) - scoreNzMin) * nxCountTable +
                                 (static_cast<int64_t>(c.nx) - scoreNxMin);
            if (flat < 0 || flat > static_cast<int64_t>(INT32_MAX)) {
                why = "candidate flat index out of range";
                return false;
            }
            poolFlat[e] = static_cast<int32_t>(flat);
        }
        MultiFarmLocalSearchRequest req;
        req.slimeWords = bits.words.data();
        req.wpr = bits.wpr;
        req.chunkWeights = chunkWeightGrid.data();
        req.regionMinCX = minCX;
        req.regionMinCZ = minCZ;
        req.regionW = static_cast<int>(cw);
        req.regionH = static_cast<int>(ch);
        req.poolIndices = poolFlat.data();
        req.nxMin = scoreNxMin;
        req.nzMin = scoreNzMin;
        req.nxCount = static_cast<int>(nxCountTable);
        req.positionCount = count;
        req.pick = pick;
        req.poolN = poolNIn;
        std::vector<int64_t> outScores;
        std::vector<int32_t> outPicks;
        std::string err;
        const int64_t t0 = nowUs();
        const bool ok = opts.gpu->multiFarmLocalSearch(req, outScores, outPicks, &err);
        gpuLocalSearchUs += nowUs() - t0;
        if (!ok) {
            why = err.empty() ? "GPU local search failed" : err;
            return false;
        }
        const size_t wantScores = static_cast<size_t>(count);
        const size_t wantPicks = static_cast<size_t>(count) * static_cast<size_t>(pick);
        if (outScores.size() != wantScores || outPicks.size() != wantPicks) {
            why = "GPU local search output size mismatch (" + std::to_string(outScores.size()) +
                  "/" + std::to_string(outPicks.size()) + " != " + std::to_string(wantScores) +
                  "/" + std::to_string(wantPicks) + ")";
            return false;
        }
        for (int p = 0; p < count; ++p) {
            std::array<uint8_t, 64> seen{};
            int64_t sumSingles = 0;
            int64_t maxSingle = 0;
            for (int i = 0; i < pick; ++i) {
                const int slot = outPicks[static_cast<size_t>(p) * static_cast<size_t>(pick) +
                                          static_cast<size_t>(i)];
                if (slot < 0 || slot >= poolNIn || seen[static_cast<size_t>(slot)] != 0) {
                    why = "GPU local search pick invalid or duplicated";
                    return false;
                }
                seen[static_cast<size_t>(slot)] = 1;
                const int64_t ss =
                    pools[static_cast<size_t>(p) * static_cast<size_t>(poolNIn) +
                          static_cast<size_t>(slot)]
                        .singleScore;
                sumSingles += ss;
                if (ss > maxSingle) maxSingle = ss;
            }
            const int64_t sc = outScores[static_cast<size_t>(p)];
            if (sc < 0 || sc < maxSingle || sc > sumSingles) {
                why = "GPU local search score outside [max single, sum singles] bounds";
                return false;
            }
        }
        scores = std::move(outScores);
        pickSlots = std::move(outPicks);
        return true;
    };

    // v3.19.0（strict-backend）：跨环累积 GPU top-K 批。每个 GPU 批可覆盖多个连续环（位置仍按
    // 「环序 + 环内海螺序」排列），一次 multiFarmTopK 处理整批 —— 既去掉了旧位置数/条目数门禁，
    // 也避免逐环调用时 GpuSession 每次重传整张得分表的开销。环位置数 ≤ maxRing，posCap 保证
    // 单环不拆批，因此批内只需记录每环的位置数做切片。GPU top-K 关闭/回退时按旧逐环流式处理。
    std::vector<SmallRect> streamPositions;
    std::vector<SmallRect> batchPositions;
    std::vector<int> batchCounts;
    std::vector<Candidate> batchPools;
    auto generateRingPositions = [&](int ring, std::vector<SmallRect>& out) {
        out.clear();
        const int ringPositions = (ring == 0) ? 1 : 4 * (2 * ring / step);
        for (int pi = 0; pi < ringPositions; ++pi) {
            int ox = 0, oz = 0;
            spiralCenter(ring, pi, step, ox, oz);
            if (std::abs(ox) > freeHalf || std::abs(oz) > freeHalf) continue;
            SmallRect small{ opts.centerX + ox - opts.scatterHalf,
                             opts.centerZ + oz - opts.scatterHalf,
                             opts.centerX + ox + opts.scatterHalf,
                             opts.centerZ + oz + opts.scatterHalf };
            if (small.minX < opts.centerX - opts.searchHalf ||
                small.maxX > opts.centerX + opts.searchHalf ||
                small.minZ < opts.centerZ - opts.searchHalf ||
                small.maxZ > opts.centerZ + opts.searchHalf)
                continue;
            out.push_back(small);
        }
    };

    // 评估一段连续位置：保持原有波次上限 / 串行-并行归并 / 剪枝 / 进度语义。
    // blockPools 非空时逐位置提供 GPU top-K 候选池（长度 blockCount*blockPoolN）。
    // blockLocalScores / blockLocalPickSlots 非空时逐位置提供 GPU 局域交换结果
    // （v3.19.y strict-mf-local；长度 blockCount / blockCount*blockLocalPick）。
    auto evaluatePositionBlock = [&](const SmallRect* blockPos, int blockCount,
                                     const Candidate* blockPools, int blockPoolN,
                                     const int64_t* blockLocalScores,
                                     const int32_t* blockLocalPickSlots, int blockLocalPick) {
        for (int base = 0; base < blockCount; base += maxWavePositions) {
            const int cnt = (std::min)(maxWavePositions, blockCount - base);
            const SmallRect* wavePos = blockPos + base;
            const Candidate* waveGpuPools =
                (blockPools && blockPoolN > 0)
                    ? blockPools + static_cast<size_t>(base) * static_cast<size_t>(blockPoolN)
                    : nullptr;
            const int64_t* waveLocalScores =
                (blockLocalScores && blockLocalPick > 0)
                    ? blockLocalScores + static_cast<size_t>(base)
                    : nullptr;
            const int32_t* waveLocalPickSlots =
                (blockLocalPickSlots && blockLocalPick > 0)
                    ? blockLocalPickSlots + static_cast<size_t>(base) *
                                                 static_cast<size_t>(blockLocalPick)
                    : nullptr;
            waveResults.assign(static_cast<size_t>(cnt), PositionResult{});
            wavePicks.resize(static_cast<size_t>(cnt) * static_cast<size_t>(pickAlloc));
            dispatchPicks = wavePicks.data();
            if (workerCount <= 1) {
                // 串行：逐位置评估并立即归并，与原实现顺序完全一致（也是 SLIME_MULTI_SERIAL 路径）。
                for (int i = 0; i < cnt; ++i) {
                    if (abortState.check()) break;
                    PositionWorkspace& ws = workspaces[0];
                    ws.serialPicks.resize(static_cast<size_t>(pickAlloc));
                    const int64_t tEval0 = profile ? nowUs() : 0;
                    const Candidate* gpuPool =
                        (waveGpuPools && blockPoolN > 0)
                            ? waveGpuPools + static_cast<size_t>(i) * static_cast<size_t>(blockPoolN)
                            : nullptr;
                    const int64_t* localScore =
                        (waveLocalScores && blockLocalPick > 0) ? waveLocalScores + i : nullptr;
                    const int32_t* localPicks =
                        (waveLocalPickSlots && blockLocalPick > 0)
                            ? waveLocalPickSlots +
                                  static_cast<size_t>(i) * static_cast<size_t>(blockLocalPick)
                            : nullptr;
                    evaluatePosition(wavePos[i], ws, waveResults[i], gpuPool,
                                     ws.serialPicks.data(),
                                     workerStats[0], localScore, localPicks, blockLocalPick);
                    if (profile) tEvalUs += nowUs() - tEval0;
                    if (!waveResults[i].valid) {
                        // v3.15.2（brute）：被上界剪枝的位置在旧路径里会产生 valid 结果，
                        // 这里同样计入 anySmall/processed，保证 complete 标志与进度语义一致。
                        if (waveResults[i].pruned) {
                            anySmall = true;
                            ++processed;
                            progressCadence();
                        }
                        continue;
                    }
                    anySmall = true;
                    // v3.15.2（sim-upper）：统计有效评估位置的最优分（剪枝位置不计入）。
                    scoreStats.add(static_cast<double>(waveResults[i].score));
                    const int64_t tPlan0 = profile ? nowUs() : 0;
                    offerPicks(waveResults[i].small, waveResults[i].score, ws.serialPicks.data(),
                               waveResults[i].pickCount);
                    if (profile) tPlanUs += nowUs() - tPlan0;
                    ++processed;
                    progressCadence();
                }
            } else {
                const int64_t tEval0 = profile ? nowUs() : 0;
                dispatchWave(wavePos, cnt, waveResults, waveGpuPools, blockPoolN,
                             waveLocalScores, waveLocalPickSlots, blockLocalPick);
                if (profile) tEvalUs += nowUs() - tEval0;
                const int64_t tPlan0 = profile ? nowUs() : 0;
                for (int i = 0; i < cnt; ++i) {
                    if (!waveResults[i].valid) {
                        if (waveResults[i].pruned) { // v3.15.2（brute）：剪枝位置语义同旧路径
                            anySmall = true;
                            ++processed;
                            progressCadence();
                        }
                        continue;
                    }
                    anySmall = true;
                    // v3.15.2（sim-upper）：统计有效评估位置的最优分（剪枝位置不计入）。
                    scoreStats.add(static_cast<double>(waveResults[i].score));
                    offerPicks(waveResults[i].small, waveResults[i].score,
                               wavePicks.data() +
                                   static_cast<size_t>(i) * static_cast<size_t>(pickAlloc),
                               waveResults[i].pickCount);
                    ++processed;
                    progressCadence();
                }
                if (profile) tPlanUs += nowUs() - tPlan0;
            }
            if (abortState.cancelSeen.load(std::memory_order_relaxed)) cancelledByUser = true;
            if (abortState.timeSeen.load(std::memory_order_relaxed)) outOfTime = true;
            if (cancelledByUser || outOfTime || abortState.stop.load(std::memory_order_relaxed))
                break;
        }
    };

    int ringCursor = 0;
    while (ringCursor <= maxRing) {
        if (cancelled(opts)) {
            cancelledByUser = true;
            break;
        }
        if (opts.timeBudgetMs > 0 && nowMs() - startMs >= opts.timeBudgetMs) {
            outOfTime = true;
            break;
        }
        if (!gpuTopKActive) {
            // CPU 候选扫描：保持旧逐环流式生成（内存有界）。
            generateRingPositions(ringCursor, streamPositions);
            ringCursor += step;
            if (streamPositions.empty()) continue;
            evaluatePositionBlock(streamPositions.data(),
                                  static_cast<int>(streamPositions.size()), nullptr, 0,
                                  nullptr, nullptr, 0);
            if (cancelledByUser || outOfTime || abortState.stop.load(std::memory_order_relaxed))
                break;
            continue;
        }
        // GPU 候选池：跨连续环累积一个批（位置顺序 = 环序 + 海螺序）。
        batchPositions.clear();
        batchCounts.clear();
        int r = ringCursor;
        bool abortedDuringFill = false;
        while (r <= maxRing) {
            if (cancelled(opts)) {
                cancelledByUser = true;
                abortedDuringFill = true;
                break;
            }
            if (opts.timeBudgetMs > 0 && nowMs() - startMs >= opts.timeBudgetMs) {
                outOfTime = true;
                abortedDuringFill = true;
                break;
            }
            generateRingPositions(r, streamPositions);
            if (!streamPositions.empty()) {
                if (!batchPositions.empty() &&
                    static_cast<int>(batchPositions.size()) +
                            static_cast<int>(streamPositions.size()) > gpuTopKPosCap)
                    break;   // 当前环留到下一批（r 不前进）
                batchPositions.insert(batchPositions.end(), streamPositions.begin(),
                                      streamPositions.end());
                batchCounts.push_back(static_cast<int>(streamPositions.size()));
            }
            r += step;
            if (static_cast<int>(batchPositions.size()) >= gpuTopKPosCap) break;
        }
        ringCursor = r;
        if (abortedDuringFill) break;
        if (batchPositions.empty()) continue;

        int batchPoolN = 0;
        bool batchGpuOk = false;
        if (gpuTopKActive) {
            std::string topkWhy;
            batchGpuOk = runGpuTopKBatch(batchPositions.data(),
                                         static_cast<int>(batchPositions.size()), batchPools,
                                         batchPoolN, topkWhy);
            if (batchGpuOk) {
                gpuTopKUsedAny = true;
                gpuTopKPositions += static_cast<int64_t>(batchPositions.size());
                gpuTopKPoolEntries += static_cast<int64_t>(batchPositions.size()) * batchPoolN;
            } else if (gpuStrict) {
                // 严格模式：GPU 候选池任一失败/校验不符 ⇒ 立即终止并报 stage，绝不回退 CPU。
                stopWorkers();
                return failStage("candidate-pool", topkWhy);
            } else {
                // 非严格模式：从本批起回退 CPU 候选扫描。frame/RMQ 未构建时仍可经
                // cachedWindowScore 使用 GPU 分数表（结果逐位一致，只是没有行 RMQ 剪枝）。
                disableGpuTopK(topkWhy);
            }
        }
        if (batchGpuOk && gpuTopKActive) {
            // v3.19.y（strict-mf-local）：严格模式在同一批上先做 GPU 局域交换 + 精确并集
            // 评分，再把结果交给既有的归并/剪枝/offer 路径（剪枝判定与 CPU 串行逐位一致）。
            std::vector<int64_t> batchLocalScores;
            std::vector<int32_t> batchLocalPickSlots;
            if (gpuLocalSearchActive) {
                std::string localWhy;
                if (!runGpuLocalSearchBatch(static_cast<int>(batchPositions.size()), batchPools,
                                            batchPoolN, batchLocalScores, batchLocalPickSlots,
                                            localWhy)) {
                    // 严格模式：GPU 局域交换失败/校验不符 ⇒ 立即终止并报 stage，绝不回退 CPU。
                    stopWorkers();
                    return failStage("local-search", localWhy);
                }
                gpuLocalSearchUsedAny = true;
                gpuLocalSearchPositions += static_cast<int64_t>(batchPositions.size());
            }
            int offset = 0;
            for (int count : batchCounts) {
                evaluatePositionBlock(
                    batchPositions.data() + offset, count,
                    batchPools.data() +
                        static_cast<size_t>(offset) * static_cast<size_t>(batchPoolN),
                    batchPoolN,
                    gpuLocalSearchActive ? batchLocalScores.data() + offset : nullptr,
                    gpuLocalSearchActive
                        ? batchLocalPickSlots.data() +
                              static_cast<size_t>(offset) * static_cast<size_t>(estPick)
                        : nullptr,
                    gpuLocalSearchActive ? estPick : 0);
                offset += count;
                if (cancelledByUser || outOfTime ||
                    abortState.stop.load(std::memory_order_relaxed))
                    break;
            }
        } else {
            // CPU 候选扫描（非严格模式刚回退）：整批按原位置顺序评估（波次内顺序不变）。
            evaluatePositionBlock(batchPositions.data(),
                                  static_cast<int>(batchPositions.size()), nullptr, 0,
                                  nullptr, nullptr, 0);
        }
        if (cancelledByUser || outOfTime || abortState.stop.load(std::memory_order_relaxed))
            break;
    }
    if (cancelled(opts)) cancelledByUser = true;

    stopWorkers();

    result.cancelled = cancelledByUser;
    result.complete = !cancelledByUser && !outOfTime && anySmall;
    result.prunedPositions = prunedPositions.load(std::memory_order_relaxed);
    result.gpuTopKUsed = gpuTopKUsedAny;
    result.gpuTopKPositions = gpuTopKPositions;
    result.gpuTopKTotalPositions = totalSmallSquares;
    result.gpuTopKPoolEntries = gpuTopKPoolEntries;
    result.gpuTopKUs = gpuTopKUs;
    result.gpuTopKSkipReason = gpuTopKSkipReason;
    result.gpuLocalSearchUsed = gpuLocalSearchUsedAny;
    result.gpuLocalSearchPositions = gpuLocalSearchPositions;
    result.gpuLocalSearchUs = gpuLocalSearchUs;
    result.gpuLocalSearchSkipReason = gpuLocalSearchSkipReason;
    result.scoreStats = scoreStats;   // v3.15.2（sim-upper）：最终逐位置得分统计
    if (gpuStrict && invalidLocalResults.load(std::memory_order_relaxed) != 0) {
        return failStage("local-search",
                         "GPU local-search result failed per-position validation (" +
                             std::to_string(invalidLocalResults.load(std::memory_order_relaxed)) +
                             " positions)");
    }
    if (gpuStrict && result.complete) {
        // v3.19.0 不变量：严格模式「完整完成」必须意味着全部 GPU 阶段成功且覆盖全部位置。
        // v3.19.y：新增 GPU 局域交换阶段（local-search）。
        // 取消/时间预算的 best-so-far 结果 complete=false，不在此列（属既有取消语义）。
        if (!result.gpuUsed || !result.gpuWeightUsed || !result.gpuScoreUsed || !gpuTopKUsedAny ||
            !result.gpuBitmapSkipReason.empty() || !result.gpuScoreSkipReason.empty() ||
            !result.gpuWeightSkipReason.empty() || !gpuTopKSkipReason.empty() ||
            result.gpuWeightCells != chunkCells || gpuTopKPositions != totalSmallSquares ||
            (gpuLocalSearchActive &&
             (!gpuLocalSearchUsedAny || gpuLocalSearchPositions != totalSmallSquares ||
              !gpuLocalSearchSkipReason.empty()))) {
            return failStage("invariant", "strict run completed without full GPU stage coverage");
        }
    }
    if (result.best.empty()) return fail("no feasible plan");
    for (MultiFarmPlan& plan : result.best) {
        if (plan.tools.empty()) materializeTools(plan);
    }
    // One final progress event after deferred tool materialization: small/fast
    // searches may finish inside the 50 ms cadence window, so without this the
    // last progress sample could still be the 0.01 pre-scan event.
    if (opts.progress) progressNow(1.0);
    result.ok = true;
    result.elapsedMs = nowMs() - startMs;
    if (gpuLocalSearchUsedAny) {
        std::fprintf(stderr,
                     "[multi-farm][gpu] local search used (%lld positions, %lld us; micro prefix on GPU)\n",
                     static_cast<long long>(gpuLocalSearchPositions),
                     static_cast<long long>(gpuLocalSearchUs));
    }
    if (profile) {
        int64_t tCandidateUs = 0;
        int64_t tMasksUs = 0;
        int64_t tScoreUs = 0;
        for (const WorkerStats& st : workerStats) {
            tCandidateUs += st.candidateUs;
            tMasksUs += st.maskUs;
            tScoreUs += st.scoreUs;
        }
        std::fprintf(stderr,
                     "[multi-profile] total=%lldms cand=%lldms masks=%lldms score=%lldms plan=%lldms "
                     "eval=%lldms tools=%lldms accepted=%d small=%d threads=%d "
                     "pruned=%lld prune_mode=%d frame=%d micro=%d gpu_topk=%d "
                     "gpu_topk_pos=%lld gpu_topk_us=%lld gpu_local=%d gpu_local_pos=%lld "
                     "gpu_local_us=%lld\n",
                     static_cast<long long>(result.elapsedMs),
                     static_cast<long long>(tCandidateUs / 1000),
                     static_cast<long long>(tMasksUs / 1000),
                     static_cast<long long>(tScoreUs / 1000),
                     static_cast<long long>(tPlanUs / 1000),
                     static_cast<long long>(tEvalUs / 1000),
                     static_cast<long long>(toolBuildUs / 1000), acceptedPlans, processed,
                     workerCount, static_cast<long long>(prunedPositions.load(std::memory_order_relaxed)),
                     pruneMode, cpuScoreFrameUsed ? 1 : 0, microScoreUsed ? 1 : 0,
                     gpuTopKUsedAny ? 1 : 0, static_cast<long long>(gpuTopKPositions),
                     static_cast<long long>(gpuTopKUs), gpuLocalSearchUsedAny ? 1 : 0,
                     static_cast<long long>(gpuLocalSearchPositions),
                     static_cast<long long>(gpuLocalSearchUs));
    }
    return result;
}

} // namespace slime
