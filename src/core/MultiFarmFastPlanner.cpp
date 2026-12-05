// v3.15.x（perf-multi-farm）：多人农场「快速全图」搜索档实现。
//
// 与精确档（MultiFarmPlanner.cpp）的区别：
// - 不预计算全范围史莱姆位图 / 区块权重网格 / GPU 窗口得分（全图范围下这些数组不可行）；
// - 不做 8 格点阵全量海螺：自适应粗步长海螺采样，然后对高分区域逐级细化采样；
// - 每个采样位置只在 [小方形 ± 窗口] 的局部范围内构造只读栅格，内存 O(1) 与搜索范围无关；
// - 候选点阵在粗糙度受限时按步长均匀抽样，控制单个采样位置的计算量；
// - 质量明确不保证（只保证返回合法方案；中心初始解兜底，任何取消/超时路径不会为空）。
//
// 线程模型：
// - 回调（isSlimeChunk/chunkWeight）只在调用线程串行执行（与精确档的预计算约定一致），
//   因此 GUI 的 BiomeMap 等非线程安全回调仍然安全；
// - 局部栅格按批预生成后，纯计算阶段用 OpenMP 并发（每线程独享 workspace），
//   结果按采样顺序归并，deterministic，progress/onBest 回调由调用线程串行触发。
// - 内存有界：局部栅格批次总量、候选点缓冲、细化区域数都有上限。

#include "core/MultiFarmFastPlanner.h"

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

// 快速全图档的可调预算（固定采样规模 -> 与搜索范围无关的耗时；质量不作为保证）。
constexpr int kFastCoarseTarget = 2048;   // 粗采样位置目标数
constexpr int kFastTopRegions = 12;       // 进入细化的高分粗区域数
constexpr int kFastTopAfterRefine = 8;    // 每级细化后保留的区域数
constexpr int kFastRefineRadius = 2;      // 每个区域 (2R+1)^2 个细化位置
constexpr int kFastMaxRefineLevels = 10;
constexpr int kFastCandidateSampleCap = 1024;  // 单位置候选抽样上限（CPU 窗口评分成本）
constexpr int64_t kFastRasterBatchBytes = 128LL * 1024 * 1024;  // 每批局部栅格内存上限
constexpr int64_t kFastPicksPerBatch = 1LL << 20;               // 每批选中点缓冲上限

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

// 单采样位置的局部只读栅格 —— 覆盖 [小方形 ± 窗口] 内所有会被访问的区块。
struct LocalRaster {
    const MultiFarmOptions* opts = nullptr;
    int minCX = 0;
    int minCZ = 0;
    int w = 0;
    int h = 0;
    std::vector<uint8_t> slime;
    std::vector<int64_t> weight;

    bool slimeAt(int cx, int cz) const
    {
        const int lx = cx - minCX;
        const int lz = cz - minCZ;
        if (lx >= 0 && lz >= 0 && lx < w && lz < h)
            return slime[static_cast<size_t>(lz) * static_cast<size_t>(w) +
                        static_cast<size_t>(lx)] != 0;
        // 几何上不会发生（窗口永远落在局部栅格内）；保留回调兜底（调用线程/单线程使用）。
        return opts && opts->isSlimeChunk(cx, cz);
    }
    int64_t weightAt(int cx, int cz) const
    {
        const int lx = cx - minCX;
        const int lz = cz - minCZ;
        if (lx >= 0 && lz >= 0 && lx < w && lz < h)
            return weight[static_cast<size_t>(lz) * static_cast<size_t>(w) +
                          static_cast<size_t>(lx)];
        if (!opts) return 0;
        double wv = opts->chunkWeight(cx, cz);
        if (!(wv > 0.0) || !std::isfinite(wv)) return 0;
        return static_cast<int64_t>(std::llround(wv * static_cast<double>(kWeightScale)));
    }
    int64_t singleWindowScore(int cx, int cz) const
    {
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
struct FastAbort {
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

// 4 套窗口掩码模板（与精确档一致的预生成逻辑）。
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

void buildLocalRaster(const MultiFarmOptions& opts, const SmallRect& small, LocalRaster& raster)
{
    const int minCX = floorDiv(small.minX - kWindowHalf, kChunk);
    const int maxCX = floorDiv(small.maxX + kWindowHalf - 1, kChunk);
    const int minCZ = floorDiv(small.minZ - kWindowHalf, kChunk);
    const int maxCZ = floorDiv(small.maxZ + kWindowHalf - 1, kChunk);
    const int w = maxCX - minCX + 1;
    const int h = maxCZ - minCZ + 1;
    raster.opts = &opts;
    raster.minCX = minCX;
    raster.minCZ = minCZ;
    raster.w = w;
    raster.h = h;
    raster.slime.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
    raster.weight.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
    size_t at = 0;
    for (int lz = 0; lz < h; ++lz) {
        const int cz = minCZ + lz;
        for (int lx = 0; lx < w; ++lx, ++at) {
            const int cx = minCX + lx;
            raster.slime[at] = opts.isSlimeChunk(cx, cz) ? 1 : 0;
            double wv = opts.chunkWeight(cx, cz);
            if (!(wv > 0.0) || !std::isfinite(wv)) wv = 0.0;
            raster.weight[at] = static_cast<int64_t>(std::llround(wv * static_cast<double>(kWeightScale)));
        }
    }
}

void buildScoreMap(const MultiFarmOptions&, const LocalRaster& raster,
                   const std::vector<Candidate>& cs, ScoreMap& sm)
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

// 近似最少挂机点（与精确档同一贪心算法；只在被接受的方案上调用）。
void buildTools(const MultiFarmOptions& opts, const LocalRaster& raster, const ScoreMap& sm,
                MultiFarmPlan& plan)
{
    std::vector<std::pair<int, int>> targets;
    targets.reserve(sm.masks.size());
    for (const auto& kv : sm.masks) {
        const int cx = static_cast<int>(kv.first >> 32);
        const int cz = static_cast<int>(static_cast<int32_t>(kv.first & 0xffffffffULL));
        if (!raster.slimeAt(cx, cz) || raster.weightAt(cx, cz) <= 0) continue;
        bool any = false;
        for (uint64_t v : kv.second.w) any = any || v != 0;
        if (any) targets.emplace_back(cx * kChunk + 8, cz * kChunk + 8);
    }
    if (targets.empty()) return;
    struct ToolCand {
        int x, z;
        std::vector<int> cover;
    };
    std::vector<std::pair<int, int>> centers;
    centers.reserve(targets.size() * 8);
    static const int off[8][2] = { { 72, 0 }, { -72, 0 }, { 0, 72 }, { 0, -72 },
                                    { 51, 51 }, { -51, 51 }, { 51, -51 }, { -51, -51 } };
    for (const auto& t : targets) {
        if (cancelled(opts)) return;
        for (const auto& d : off) centers.emplace_back(t.first + d[0], t.second + d[1]);
    }
    std::sort(centers.begin(), centers.end());
    centers.erase(std::unique(centers.begin(), centers.end()), centers.end());
    std::vector<ToolCand> cands;
    cands.reserve(centers.size());
    for (const auto& c : centers) {
        ToolCand tc;
        tc.x = c.first;
        tc.z = c.second;
        tc.cover.reserve(targets.size());
        for (size_t i = 0; i < targets.size(); ++i) {
            const int x0 = targets[i].first - 8;
            const int x1 = targets[i].first + 7;
            const int z0 = targets[i].second - 8;
            const int z1 = targets[i].second + 7;
            const double ddx = (c.first < x0) ? (x0 - c.first) : (c.first > x1 ? c.first - x1 : 0);
            const double ddz = (c.second < z0) ? (z0 - c.second) : (c.second > z1 ? c.second - z1 : 0);
            const double inner = std::sqrt(ddx * ddx + ddz * ddz);
            const double farX = (std::max)(std::abs(c.first - x0), std::abs(c.first - x1));
            const double farZ = (std::max)(std::abs(c.second - z0), std::abs(c.second - z1));
            const double outer = std::sqrt(farX * farX + farZ * farZ);
            if (inner >= 24.0 && outer <= 128.0) tc.cover.push_back(static_cast<int>(i));
        }
        if (!tc.cover.empty()) cands.push_back(std::move(tc));
    }
    std::vector<char> covered(targets.size(), 0);
    size_t left = targets.size();
    std::unordered_set<int64_t> used;
    while (left > 0) {
        if (cancelled(opts)) return;
        int best = -1;
        size_t bestGain = 0;
        for (size_t ci = 0; ci < cands.size(); ++ci) {
            if ((ci & 255) == 0 && cancelled(opts)) return;
            const int64_t key = (static_cast<int64_t>(cands[ci].x) << 32) ^
                                static_cast<uint32_t>(cands[ci].z);
            if (used.count(key)) continue;
            size_t gain = 0;
            for (int idx : cands[ci].cover) gain += covered[static_cast<size_t>(idx)] ? 0 : 1;
            if (gain > bestGain) {
                bestGain = gain;
                best = static_cast<int>(ci);
            }
        }
        if (best < 0) {
            for (size_t i = 0; i < targets.size(); ++i) {
                if (covered[i]) continue;
                MultiFarmTool t;
                t.x = targets[i].first + 72;
                t.y = opts.toolY;
                t.z = targets[i].second;
                plan.tools.push_back(t);
                covered[i] = 1;
                --left;
            }
            break;
        }
        MultiFarmTool t;
        t.x = cands[best].x;
        t.y = opts.toolY;
        t.z = cands[best].z;
        plan.tools.push_back(t);
        const int64_t key = (static_cast<int64_t>(t.x) << 32) ^ static_cast<uint32_t>(t.z);
        used.insert(key);
        for (int idx : cands[best].cover) {
            if (!covered[static_cast<size_t>(idx)]) {
                covered[static_cast<size_t>(idx)] = 1;
                --left;
            }
        }
    }
}

// 单采样位置评估：抽样候选 -> top-poolN -> 局域交换最大化并集得分。
bool evaluateFastPosition(const MultiFarmOptions& opts,
                          const std::array<std::vector<MaskTemplate>, 4>& templates,
                          const LocalRaster& raster, FastAbort& abort, bool profile,
                          const SmallRect& small, FastWorkspace& ws, FastResult& out,
                          PickedCenter* picks, WorkerStats& stats)
{
    out = FastResult{};
    out.small = small;
    if (abort.check()) return false;
    const int64_t tStage0 = profile ? nowUs() : 0;
    int nMinX = 0, nMaxX = 0, nMinZ = 0, nMaxZ = 0;
    if (!candidateBounds(small, nMinX, nMaxX, nMinZ, nMaxZ)) return false;
    const int64_t totalCandidates = static_cast<int64_t>(nMaxX - nMinX + 1) *
                                    static_cast<int64_t>(nMaxZ - nMinZ + 1);
    if (totalCandidates < opts.portalCount) return false;

    // 候选抽样：控制单位置 CPU 窗口评分成本（粗算时 step>1，细化后 step=1）。
    int stride = 1;
    if (totalCandidates > kFastCandidateSampleCap && kFastCandidateSampleCap >= opts.portalCount) {
        stride = static_cast<int>(std::floor(std::sqrt(static_cast<double>(totalCandidates) /
                                                      static_cast<double>(kFastCandidateSampleCap))));
        if (stride < 1) stride = 1;
        auto sampleCount = [&](int s) {
            const int64_t sx = (nMaxX - nMinX) / s + 1;
            const int64_t sz = (nMaxZ - nMinZ) / s + 1;
            return sx * sz;
        };
        while (stride > 1 && sampleCount(stride) < opts.portalCount) --stride;
        if (sampleCount(stride) < opts.portalCount) stride = 1;
    }
    const int64_t sampledCount = static_cast<int64_t>((nMaxX - nMinX) / stride + 1) *
                                 static_cast<int64_t>((nMaxZ - nMinZ) / stride + 1);
    if (sampledCount < opts.portalCount) return false;
    const int pick = (std::min)(opts.portalCount, static_cast<int>(sampledCount));
    const int poolN = (std::min)(static_cast<int>(sampledCount),
                                 (std::max)(pick + 8, pick * 4));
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
            c.singleScore = raster.singleWindowScore(c.cx, c.cz);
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

    // 固定网格上的史莱姆权重（只与局部栅格有关）。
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

struct SampleTask {
    SmallRect small;
};

struct Region {
    int64_t score = 0;
    int x = 0;
    int z = 0;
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
        opts_.progress(mp);
    }

    void offerInitial(LocalRaster& raster, MultiFarmPlan& plan, const std::vector<Candidate>& cs)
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

    void offerSample(const SmallRect& small, int64_t score, const PickedCenter* picks, int count)
    {
        bool newBest = false;
        if (!accept(score, picks, count, &newBest)) return;
        LocalRaster raster;
        buildLocalRaster(opts_, small, raster);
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
};

} // namespace

MultiFarmEstimate estimateMultiFarmFastTime(int searchHalf, int scatterHalf, int portalCount)
{
    MultiFarmEstimate e;
    if (searchHalf <= 0 || scatterHalf <= 0 || scatterHalf > searchHalf || portalCount <= 0) return e;
    const int freeHalf = searchHalf - scatterHalf;
    int rings = static_cast<int>(std::floor(std::sqrt(static_cast<double>(kFastCoarseTarget) / 4.0)));
    const int availableRings = freeHalf / 8;
    if (rings > availableRings) rings = availableRings;
    if (rings < 1) rings = 1;
    int coarseStep = (freeHalf / rings) / 8 * 8;
    if (coarseStep < 8) coarseStep = 8;
    const int64_t coarseCount = 1 + 4LL * rings * (rings + 1LL);

    int64_t refineCount = 0;
    int refineStep = (std::max)(8, (coarseStep / 4) / 8 * 8);
    int regions = kFastTopRegions;
    const int perRegion = (2 * kFastRefineRadius + 1) * (2 * kFastRefineRadius + 1);
    for (int level = 0; level < kFastMaxRefineLevels; ++level) {
        refineCount += static_cast<int64_t>(regions) * perRegion;
        if (refineStep <= 8) break;
        regions = kFastTopAfterRefine;
        refineStep = (std::max)(8, (refineStep / 4) / 8 * 8);
    }
    const int64_t samples = coarseCount + refineCount;

    // 单样本成本模型（单线程参考值）：局部栅格回调 + 抽样候选窗口评分 + K 点局域交换。
    const double rasterChunks =
        std::pow((2.0 * scatterHalf + 2.0 * kWindowHalf) / kChunk + 2.0, 2.0);
    const double candTotal = std::pow(2.0 * scatterHalf / 8.0 + 1.0, 2.0);
    const double candSamples = (std::min)(static_cast<double>(kFastCandidateSampleCap), candTotal);
    const double pick = static_cast<double>(portalCount);
    const double pool = (std::max)(pick + 8.0, pick * 4.0);
    const double kPool = pick * pool;
    const double perSampleUs = 1.6 * rasterChunks + 0.01 * candSamples * 289.0 +
                               0.8326 * kPool - 0.0273 * kPool * pick + 40.0;
    const double seconds = static_cast<double>(samples) * perSampleUs / 1e6;
    e.ok = true;
    e.smallSquareCount = samples;
    e.seconds = seconds;
    e.lowSeconds = seconds * 0.5;
    e.highSeconds = seconds * 2.5;
    return e;
}

MultiFarmResult planMultiFarmFast(const MultiFarmOptions& opts)
{
    const int64_t startMs = nowMs();
    MultiFarmResult result;
    result.error.clear();
    result.cancelled = false;
    result.complete = false;
    result.gpuUsed = false;
    result.gpuScoreUsed = false;

    auto fail = [&](const char* why) {
        result.ok = false;
        result.error = why ? why : "multi farm planning failed";
        result.elapsedMs = nowMs() - startMs;
        return result;
    };

    if (opts.version != Version::Java) return fail("multi farm is Java-only");
    if (!opts.isSlimeChunk || !opts.chunkWeight) return fail("missing callbacks");
    if (opts.searchHalf <= 0 || opts.scatterHalf <= 0 || opts.scatterHalf > opts.searchHalf)
        return fail("invalid square sizes");
    if (opts.portalCount <= 0) return fail("invalid portal count");
    const int freeHalf = opts.searchHalf - opts.scatterHalf;
    {
        const int lattice = (2 * opts.scatterHalf) / 8 + 1;
        if (opts.portalCount > lattice * lattice) return fail("too many portal points");
    }

    const bool profile = std::getenv("SLIME_MULTI_PROFILE") != nullptr;
    const int resolvedThreads = resolveFastThreads(opts);
    int threads = resolvedThreads;
    // 局部栅格每线程/每批内存估算：极端 scatter 下限制线程数，避免内存放大。
    {
        const int64_t rasterChunks =
            (2LL * opts.scatterHalf + 2LL * kWindowHalf) / kChunk + 3;
        const int64_t perWorkerBytes = rasterChunks * rasterChunks *
                                       static_cast<int64_t>(sizeof(uint8_t) + sizeof(int64_t)) +
                                       512 * 1024;
        // 每批栅格已限制在 kFastRasterBatchBytes；这里再给每线程 workspace 留余量。
        if (perWorkerBytes * static_cast<int64_t>(threads) > 2 * kFastRasterBatchBytes) {
            threads = static_cast<int>((std::max)(int64_t(1),
                                                   (2 * kFastRasterBatchBytes) / perWorkerBytes));
            if (threads < 1) threads = 1;
        }
    }

    const std::array<std::vector<MaskTemplate>, 4> templates = buildMaskTemplates();
    FastMerger merger(opts, result, startMs);

    // 初始可行解：中心小方形（保证任何取消/超时路径都至少有一个可行结果）。
    {
        SmallRect small{ opts.centerX - opts.scatterHalf, opts.centerZ - opts.scatterHalf,
                         opts.centerX + opts.scatterHalf, opts.centerZ + opts.scatterHalf };
        LocalRaster raster;
        buildLocalRaster(opts, small, raster);
        int nMinX = 0, nMaxX = 0, nMinZ = 0, nMaxZ = 0;
        if (candidateBounds(small, nMinX, nMaxX, nMinZ, nMaxZ)) {
            std::vector<Candidate> cs;
            cs.reserve(static_cast<size_t>(nMaxX - nMinX + 1) *
                       static_cast<size_t>(nMaxZ - nMinZ + 1));
            for (int nz = nMinZ; nz <= nMaxZ; ++nz) {
                for (int nx = nMinX; nx <= nMaxX; ++nx) {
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
                buildScoreMap(opts, raster, cs, sm);
                MultiFarmPlan initial = makePlan(small, cs, sm.score);
                merger.offerInitial(raster, initial, cs);
                merger.progress(0.01);
            }
        }
    }

    // 粗采样步长：让粗采样位置数约为 kFastCoarseTarget，与搜索范围无关。
    int coarseRings = static_cast<int>(std::floor(std::sqrt(static_cast<double>(kFastCoarseTarget) / 4.0)));
    const int availableRings = freeHalf / 8;
    if (coarseRings > availableRings) coarseRings = availableRings;
    if (coarseRings < 1) coarseRings = 1;
    int coarseStep = (freeHalf / coarseRings) / 8 * 8;
    if (coarseStep < 8) coarseStep = 8;
    const int64_t roughCoarseCount = 1 + 4LL * coarseRings * (coarseRings + 1LL);

    // 预估总采样数（进度条分母的近似值；实际 refine 可能提前结束）。
    int64_t expectedSamples = roughCoarseCount;
    {
        int refineStep = (std::max)(8, (coarseStep / 4) / 8 * 8);
        int regions = kFastTopRegions;
        const int perRegion = (2 * kFastRefineRadius + 1) * (2 * kFastRefineRadius + 1);
        for (int level = 0; level < kFastMaxRefineLevels; ++level) {
            expectedSamples += static_cast<int64_t>(regions) * perRegion;
            if (refineStep <= 8) break;
            regions = kFastTopAfterRefine;
            refineStep = (std::max)(8, (refineStep / 4) / 8 * 8);
        }
    }

    FastAbort abortState;
    abortState.opts = &opts;
    abortState.startMs = startMs;

    const int pickAlloc = (std::min)(opts.portalCount, kMaxCandidates);
    std::vector<FastWorkspace> workspaces(static_cast<size_t>(threads));
    std::vector<WorkerStats> workerStats(static_cast<size_t>(threads));
    std::vector<FastResult> results;
    std::vector<PickedCenter> picks;
    std::vector<LocalRaster> batchRasters;

    bool anySmall = false;
    bool cancelledByUser = false;
    bool outOfTime = false;
    int processed = 0;
    int64_t lastProgressMs = startMs;
    int64_t tPlanUs = 0;
    int refineLevels = 0;

    // 并行归并结果会批量到达；进度回调用墙钟限速（只影响回调频率，不影响结果）。
    auto progressCadence = [&]() {
        if (!opts.progress) return;
        const int64_t now = nowMs();
        if (now - lastProgressMs < 50) return;
        lastProgressMs = now;
        const double denom = static_cast<double>((std::max)(expectedSamples, int64_t(1)));
        merger.progress((std::min)(0.99, static_cast<double>(processed) / denom));
    };

    // 每批局部栅格数量：受内存上限约束。
    int batchRasterCount = 1;
    {
        int probeMinCX = 0, probeMaxCX = 0, probeMinCZ = 0, probeMaxCZ = 0;
        probeMinCX = floorDiv(opts.centerX - opts.scatterHalf - kWindowHalf, kChunk);
        probeMaxCX = floorDiv(opts.centerX + opts.scatterHalf + kWindowHalf - 1, kChunk);
        probeMinCZ = floorDiv(opts.centerZ - opts.scatterHalf - kWindowHalf, kChunk);
        probeMaxCZ = floorDiv(opts.centerZ + opts.scatterHalf + kWindowHalf - 1, kChunk);
        const int64_t rasterCells = static_cast<int64_t>(probeMaxCX - probeMinCX + 1) *
                                    static_cast<int64_t>(probeMaxCZ - probeMinCZ + 1);
        const int64_t perRaster = rasterCells * static_cast<int64_t>(sizeof(uint8_t) + sizeof(int64_t));
        if (perRaster > 0) batchRasterCount = static_cast<int>((std::max)(int64_t(1),
                                                                          kFastRasterBatchBytes / perRaster));
        if (batchRasterCount > 1 << 20) batchRasterCount = 1 << 20;
    }

    // 处理一批采样位置：串行构造局部栅格（回调只在调用线程执行）-> 并行纯计算 -> 顺序归并。
    auto runSamples = [&](const std::vector<SampleTask>& tasks, std::vector<Region>* topOut) -> bool {
        const int totalTasks = static_cast<int>(tasks.size());
        for (int base = 0; base < totalTasks; base += batchRasterCount) {
            if (cancelled(opts)) {
                cancelledByUser = true;
                return false;
            }
            if (opts.timeBudgetMs > 0 && nowMs() - startMs >= opts.timeBudgetMs) {
                outOfTime = true;
                return false;
            }
            if (abortState.stop.load(std::memory_order_relaxed)) {
                if (abortState.cancelSeen.load(std::memory_order_relaxed)) cancelledByUser = true;
                if (abortState.timeSeen.load(std::memory_order_relaxed)) outOfTime = true;
                return false;
            }
            int cnt = (std::min)(batchRasterCount, totalTasks - base);
            // 选中点缓冲上限（K 很大时缩小批大小）。
            const int64_t picksCap = kFastPicksPerBatch / (std::max)(1, pickAlloc);
            if (static_cast<int64_t>(cnt) > picksCap) cnt = static_cast<int>(picksCap);
            if (cnt < 1) cnt = 1;
            const int64_t tPlan0 = profile ? nowUs() : 0;
            batchRasters.resize(static_cast<size_t>(cnt));
            for (int i = 0; i < cnt; ++i) buildLocalRaster(opts, tasks[static_cast<size_t>(base + i)].small,
                                                          batchRasters[static_cast<size_t>(i)]);
            results.assign(static_cast<size_t>(cnt), FastResult{});
            picks.resize(static_cast<size_t>(cnt) * static_cast<size_t>(pickAlloc));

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
                evaluateFastPosition(opts, templates, batchRasters[static_cast<size_t>(i)],
                                     abortState, profile, tasks[static_cast<size_t>(base + i)].small,
                                     workspaces[static_cast<size_t>(slot)],
                                     results[static_cast<size_t>(i)],
                                     picks.data() + static_cast<size_t>(i) *
                                                       static_cast<size_t>(pickAlloc),
                                     workerStats[static_cast<size_t>(slot)]);
            }
            for (int i = 0; i < cnt; ++i) {
                if (!results[static_cast<size_t>(i)].valid) continue;
                anySmall = true;
                const FastResult& r = results[static_cast<size_t>(i)];
                merger.offerSample(r.small, r.score,
                                   picks.data() + static_cast<size_t>(i) *
                                                 static_cast<size_t>(pickAlloc),
                                   r.pickCount);
                ++processed;
                if (topOut) {
                    const int cx = (r.small.minX + r.small.maxX) / 2;
                    const int cz = (r.small.minZ + r.small.maxZ) / 2;
                    keepTopRegions(*topOut, static_cast<size_t>(kFastTopRegions), r.score, cx, cz);
                }
                progressCadence();
            }
            if (profile) tPlanUs += nowUs() - tPlan0;
            if (abortState.cancelSeen.load(std::memory_order_relaxed)) cancelledByUser = true;
            if (abortState.timeSeen.load(std::memory_order_relaxed)) outOfTime = true;
            if (cancelledByUser || outOfTime || abortState.stop.load(std::memory_order_relaxed))
                return false;
        }
        return true;
    };

    // 1) 粗采样：自适应步长方形海螺（位置数约 kFastCoarseTarget，与范围大小无关）。
    std::vector<SampleTask> coarseTasks;
    coarseTasks.reserve(static_cast<size_t>(roughCoarseCount));
    for (int ring = 0; ring <= freeHalf; ring += coarseStep) {
        if (cancelled(opts)) {
            cancelledByUser = true;
            break;
        }
        const int ringPositions = (ring == 0) ? 1 : 4 * (2 * ring / coarseStep);
        for (int pi = 0; pi < ringPositions; ++pi) {
            const int per = (coarseStep <= 0) ? 1 : (2 * ring) / coarseStep;
            const int side = (std::max)(1, per);
            int k = pi % (4 * side);
            int ox = 0, oz = 0;
            if (ring == 0) {
                ox = 0;
                oz = 0;
            } else if (k < side) {
                ox = -ring + k * coarseStep;
                oz = -ring;
            } else if (k < 2 * side) {
                ox = ring;
                oz = -ring + (k - side) * coarseStep;
            } else if (k < 3 * side) {
                ox = ring - (k - 2 * side) * coarseStep;
                oz = ring;
            } else {
                ox = -ring;
                oz = ring - (k - 3 * side) * coarseStep;
            }
            const int cx = opts.centerX + ox;
            const int cz = opts.centerZ + oz;
            if (ox < -freeHalf || ox > freeHalf || oz < -freeHalf || oz > freeHalf) continue;
            SampleTask task;
            task.small = SmallRect{ cx - opts.scatterHalf, cz - opts.scatterHalf,
                                    cx + opts.scatterHalf, cz + opts.scatterHalf };
            if (task.small.minX < opts.centerX - opts.searchHalf ||
                task.small.maxX > opts.centerX + opts.searchHalf ||
                task.small.minZ < opts.centerZ - opts.searchHalf ||
                task.small.maxZ > opts.centerZ + opts.searchHalf)
                continue;
            coarseTasks.push_back(task);
        }
        if (cancelledByUser) break;
    }

    std::vector<Region> topRegions;
    bool searchOk = false;
    if (!cancelledByUser && !outOfTime) searchOk = runSamples(coarseTasks, &topRegions);

    // 2) 细化：对高分粗区域逐级缩小步长，围绕区域中心采样。
    if (searchOk && !cancelledByUser && !outOfTime) {
        trimTopRegions(topRegions, static_cast<size_t>(kFastTopRegions));
        std::vector<Region> regions = topRegions;
        int refineStep = (std::max)(8, (coarseStep / 4) / 8 * 8);
        for (int level = 0; level < kFastMaxRefineLevels && !regions.empty(); ++level) {
            if (cancelled(opts)) {
                cancelledByUser = true;
                break;
            }
            if (opts.timeBudgetMs > 0 && nowMs() - startMs >= opts.timeBudgetMs) {
                outOfTime = true;
                break;
            }
            std::vector<SampleTask> tasks;
            tasks.reserve(regions.size() * 25);
            for (const Region& rg : regions) {
                for (int dz = -kFastRefineRadius; dz <= kFastRefineRadius; ++dz) {
                    for (int dx = -kFastRefineRadius; dx <= kFastRefineRadius; ++dx) {
                        const int cx = rg.x + dx * refineStep;
                        const int cz = rg.z + dz * refineStep;
                        SampleTask task;
                        task.small = SmallRect{ cx - opts.scatterHalf, cz - opts.scatterHalf,
                                                cx + opts.scatterHalf, cz + opts.scatterHalf };
                        if (task.small.minX < opts.centerX - opts.searchHalf ||
                            task.small.maxX > opts.centerX + opts.searchHalf ||
                            task.small.minZ < opts.centerZ - opts.searchHalf ||
                            task.small.maxZ > opts.centerZ + opts.searchHalf)
                            continue;
                        tasks.push_back(task);
                    }
                }
            }
            std::sort(tasks.begin(), tasks.end(), [](const SampleTask& a, const SampleTask& b) {
                if (a.small.minX != b.small.minX) return a.small.minX < b.small.minX;
                return a.small.minZ < b.small.minZ;
            });
            tasks.erase(std::unique(tasks.begin(), tasks.end(),
                                    [](const SampleTask& a, const SampleTask& b) {
                                        return sameSmallRect(a.small, b.small);
                                    }),
                        tasks.end());
            if (tasks.empty()) break;
            std::vector<Region> nextTop;
            if (!runSamples(tasks, &nextTop)) break;
            if (nextTop.empty()) break;
            trimTopRegions(nextTop, static_cast<size_t>(kFastTopAfterRefine));
            regions = nextTop;
            ++refineLevels;
            if (refineStep <= 8) break;
            refineStep = (std::max)(8, (refineStep / 4) / 8 * 8);
        }
    }

    if (cancelled(opts)) cancelledByUser = true;
    result.cancelled = cancelledByUser;
    result.complete = !cancelledByUser && !outOfTime && anySmall;
    if (result.best.empty()) return fail("no feasible plan");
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
                     "[multi-fast-profile] total=%lldms cand=%lldms masks=%lldms score=%lldms "
                     "samples=%d coarse_step=%d refine_levels=%d threads=%d\n",
                     static_cast<long long>(result.elapsedMs),
                     static_cast<long long>(tCandidateUs / 1000),
                     static_cast<long long>(tMaskUs / 1000),
                     static_cast<long long>(tScoreUs / 1000), processed, coarseStep, refineLevels,
                     threads);
    }
    return result;
}

} // namespace slime
