// v3.15.2（brute 研究）：精确档「保最优性加速/剪枝」与基线串行结果的逐位等价测试。
//
// 语义要求（比「同分」更强）：剪枝开/关、串行/并行 的最优分、同分方案集合、同分顺序、
// 小方形位置、传送门/窗口/挂机点全部逐位一致；complete/cancelled 标志一致。
//
// 测试使用确定性伪随机史莱姆/权重回调（部分用例用真实 SlimeEngine 种子数据），
// 通过 SLIME_MULTI_PRUNE 环境变量切换：
//   0 = 旧路径（基线）；1 = 精确窗口得分表 + 上界剪枝；2 = 仅精确窗口得分表。
//
// v3.15.2：本仓库其它多人农场测试（multi_farm_test.cpp）保持不变；本文件只做增量等价验证。

#include "core/MultiFarmPlanner.h"
#include "core/SlimeEngine.h"
#include "mock_local_search.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace slime;

namespace {

int g_fail = 0;
void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_fail;
    }
}

void setEnvVarLocal(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (value && *value)
        setenv(name, value, 1);
    else
        unsetenv(name);
#endif
}

bool samePlan(const MultiFarmPlan& a, const MultiFarmPlan& b)
{
    if (a.scoreScaled != b.scoreScaled) return false;
    if (a.smallMinX != b.smallMinX || a.smallMinZ != b.smallMinZ ||
        a.smallMaxX != b.smallMaxX || a.smallMaxZ != b.smallMaxZ)
        return false;
    if (a.portals.size() != b.portals.size() || a.windows.size() != b.windows.size()) return false;
    for (size_t i = 0; i < a.portals.size(); ++i) {
        if (a.portals[i].netherX != b.portals[i].netherX ||
            a.portals[i].netherZ != b.portals[i].netherZ ||
            a.portals[i].overX != b.portals[i].overX ||
            a.portals[i].overZ != b.portals[i].overZ)
            return false;
    }
    for (size_t i = 0; i < a.windows.size(); ++i) {
        if (a.windows[i].minX != b.windows[i].minX || a.windows[i].maxX != b.windows[i].maxX ||
            a.windows[i].minZ != b.windows[i].minZ || a.windows[i].maxZ != b.windows[i].maxZ)
            return false;
    }
    if (a.tools.size() != b.tools.size()) return false;
    for (size_t i = 0; i < a.tools.size(); ++i) {
        if (a.tools[i].x != b.tools[i].x || a.tools[i].y != b.tools[i].y ||
            a.tools[i].z != b.tools[i].z)
            return false;
    }
    return true;
}

bool samePlanSet(const MultiFarmResult& a, const MultiFarmResult& b)
{
    if (a.best.size() != b.best.size()) return false;
    for (size_t i = 0; i < a.best.size(); ++i)
        if (!samePlan(a.best[i], b.best[i])) return false;
    return true;
}

bool plansWellFormed(const MultiFarmResult& r, int portalCount, int searchHalf)
{
    if (!r.ok || r.best.empty()) return false;
    const MultiFarmPlan& p = r.best.front();
    if (static_cast<int>(p.portals.size()) != portalCount) return false;
    if (p.windows.size() != p.portals.size()) return false;
    for (const auto& port : p.portals) {
        if (port.netherX * 8 != port.overX || port.netherZ * 8 != port.overZ) return false;
        if (port.overX < -searchHalf || port.overX > searchHalf) return false;
        if (port.overZ < -searchHalf || port.overZ > searchHalf) return false;
    }
    for (const auto& b : r.best) {
        if (b.scoreScaled != p.scoreScaled) return false;
    }
    return true;
}

// 确定性伪随机权重：坐标哈希映射到 {0, 0.25, 0.5, 0.75, 1}，制造真实的分数起伏，
// 让上界剪枝在测试中真正触发；纯函数、线程安全、无全局状态。
double hashWeight(int cx, int cz)
{
    uint64_t h = (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) ^
                 static_cast<uint32_t>(cz);
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33;
    static const double kWeights[5] = { 0.0, 0.25, 0.5, 0.75, 1.0 };
    return kWeights[h % 5];
}

struct Case {
    int searchHalf;
    int scatterHalf;
    int portalCount;
    int threads;
    bool realSlime;
};

// v3.15.2：MockGpu 与 multi_farm_test.cpp 的测试实现同构：位图全 1 + 精确窗口得分，
// 用于验证 GPU 窗口得分路径 + 容斥/剪枝组合的结果与纯 CPU 旧路径逐位一致。
class MockGpu : public GpuScan {
public:
    bool available() const noexcept override { return true; }
    bool scanRect(Version, int64_t, int, int, int, int, std::vector<uint8_t>&,
                  std::string*) const override
    {
        return false;
    }
    bool scanRectWords(Version, int64_t, int, int, int w, int h, std::vector<uint64_t>& out,
                       std::string*) const override
    {
        const int wpr = (w + 63) / 64;
        out.assign(static_cast<size_t>(wpr) * static_cast<size_t>(h), ~0ULL);
        return true;
    }
    bool windowScores(const WindowScoreParams& p, std::vector<int64_t>& out,
                      std::string*) const override
    {
        const int nxCount = p.nxMax - p.nxMin + 1;
        const int nzCount = p.nzMax - p.nzMin + 1;
        if (nxCount <= 0 || nzCount <= 0) return false;
        out.assign(static_cast<size_t>(nxCount) * static_cast<size_t>(nzCount), 0);
        for (int iz = 0; iz < nzCount; ++iz) {
            for (int ix = 0; ix < nxCount; ++ix) {
                const int cx = (p.nxMin + ix) * 8;
                const int cz = (p.nzMin + iz) * 8;
                const int minX = cx - p.windowHalf;
                const int maxX = cx + p.windowHalf - 1;
                const int minZ = cz - p.windowHalf;
                const int maxZ = cz + p.windowHalf - 1;
                int64_t total = 0;
                const auto fd = [](int a, int b) {
                    const int q = a / b;
                    const int r = a % b;
                    return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
                };
                for (int ccz = fd(minZ, 16); ccz <= fd(maxZ, 16); ++ccz) {
                    for (int ccx = fd(minX, 16); ccx <= fd(maxX, 16); ++ccx) {
                        const int lx = ccx - p.regionMinCX;
                        const int lz = ccz - p.regionMinCZ;
                        if (lx < 0 || lz < 0 || lx >= p.regionW || lz >= p.regionH) continue;
                        const uint64_t word =
                            p.slimeWords[static_cast<size_t>(lz) * p.wpr + (lx >> 6)];
                        if (((word >> (lx & 63)) & 1ULL) == 0ULL) continue;
                        const int x0 = (std::max)(minX, ccx * 16);
                        const int x1 = (std::min)(maxX, ccx * 16 + 15);
                        const int z0 = (std::max)(minZ, ccz * 16);
                        const int z1 = (std::min)(maxZ, ccz * 16 + 15);
                        if (x1 < x0 || z1 < z0) continue;
                        total += static_cast<int64_t>(x1 - x0 + 1) * (z1 - z0 + 1) *
                                 p.chunkWeights[static_cast<size_t>(lz) * p.regionW +
                                                static_cast<size_t>(lx)];
                    }
                }
                out[static_cast<size_t>(iz) * nxCount + ix] = total;
            }
        }
        return true;
    }
    // v3.19.x（strict-biome）：严格模式 GPU 群系权重（与 hashWeight 回调同口径）。
    bool chunkWeights(const ChunkWeightRequest& req, std::vector<int64_t>& out,
                      std::string*) const override
    {
        if (req.w <= 0 || req.h <= 0 || req.stepX != 16 || req.stepZ != 16 || req.scale != 1 ||
            req.worldGenType != 0 || req.weightY != -63)
            return false;
        const auto fd = [](int a, int b) {
            const int q = a / b;
            const int r = a % b;
            return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
        };
        out.assign(static_cast<size_t>(req.w) * static_cast<size_t>(req.h), 0);
        for (int iz = 0; iz < req.h; ++iz) {
            for (int ix = 0; ix < req.w; ++ix) {
                const int cx = fd(req.originBlockX + ix * req.stepX, 16);
                const int cz = fd(req.originBlockZ + iz * req.stepZ, 16);
                out[static_cast<size_t>(iz) * req.w + static_cast<size_t>(ix)] =
                    static_cast<int64_t>(std::llround(hashWeight(cx, cz) * 1e9));
            }
        }
        return true;
    }
};

// v3.19.0（strict-backend）：带 GPU top-K 的 MockGpu —— 严格模式要求位图/窗口得分/候选池
// 三阶段全部由 GPU 完成；该 mock 的 top-K 与 multi_farm_test.cpp 的 MockGpu 同构
// （score desc，flat index asc == nz asc,nx asc），用于严格模式与旧 CPU 基线的逐位对照。
class MockGpuTopK : public MockGpu {
public:
    bool multiFarmTopK(const MultiFarmTopKRequest& req, std::vector<int64_t>& outScores,
                       std::vector<int32_t>& outIndices, std::string*) const override
    {
        if (!req.scores || !req.bounds || req.positionCount <= 0 || req.poolN < 1 ||
            req.poolN > 64 || req.nxCount <= 0 || req.nzCount <= 0)
            return false;
        const size_t total = static_cast<size_t>(req.positionCount) * static_cast<size_t>(req.poolN);
        outScores.assign(total, -1);
        outIndices.assign(total, -1);
        for (int p = 0; p < req.positionCount; ++p) {
            const int minNx = req.bounds[p * 4 + 0];
            const int maxNx = req.bounds[p * 4 + 1];
            const int minNz = req.bounds[p * 4 + 2];
            const int maxNz = req.bounds[p * 4 + 3];
            std::vector<std::pair<int64_t, int32_t>> cand;
            for (int nz = minNz; nz <= maxNz; ++nz) {
                if (nz < req.nzMin || nz >= req.nzMin + req.nzCount) return false;
                for (int nx = minNx; nx <= maxNx; ++nx) {
                    if (nx < req.nxMin || nx >= req.nxMin + req.nxCount) return false;
                    const int32_t idx = (nz - req.nzMin) * req.nxCount + (nx - req.nxMin);
                    cand.emplace_back(req.scores[idx], idx);
                }
            }
            if (static_cast<int>(cand.size()) < req.poolN) return false;
            std::partial_sort(cand.begin(), cand.begin() + req.poolN, cand.end(),
                              [](const auto& a, const auto& b) {
                                  if (a.first != b.first) return a.first > b.first;
                                  return a.second < b.second;
                              });
            for (int r = 0; r < req.poolN; ++r) {
                outScores[static_cast<size_t>(p) * static_cast<size_t>(req.poolN) + r] =
                    cand[static_cast<size_t>(r)].first;
                outIndices[static_cast<size_t>(p) * static_cast<size_t>(req.poolN) + r] =
                    cand[static_cast<size_t>(r)].second;
            }
        }
        return true;
    }
    // v3.19.y（strict-mf-local）：GPU 局域交换 + 精确并集评分的 CPU 等价 mock。
    bool multiFarmLocalSearch(const MultiFarmLocalSearchRequest& req,
                              std::vector<int64_t>& outScores, std::vector<int32_t>& outPicks,
                              std::string* err) const override
    {
        return slime_test::mockMultiFarmLocalSearch(req, outScores, outPicks, err);
    }
};

MultiFarmOptions makeOptions(const Case& c)
{
    MultiFarmOptions o;
    o.version = Version::Java;
    o.seed = 0;
    o.centerX = 0;
    o.centerZ = 0;
    o.searchHalf = c.searchHalf;
    o.scatterHalf = c.scatterHalf;
    o.portalCount = c.portalCount;
    o.mode = MultiFarmSearchMode::Exhaustive;
    o.threads = c.threads;
    o.timeBudgetMs = 0; // 不限时：complete=true，结果与调度无关
    if (c.realSlime) {
        const int64_t seed = 424242;
        o.seed = seed;
        o.isSlimeChunk = [seed](int cx, int cz) {
            return SlimeEngine::isSlimeChunkJava(seed, cx, cz);
        };
    } else {
        o.isSlimeChunk = [](int, int) { return true; };
    }
    o.chunkWeight = [](int cx, int cz) { return hashWeight(cx, cz); };
    o.javaVersionId = 5; // 1.18.2: GPU biome weights need a concrete 1.18+ version id
    return o;
}

struct RunResult {
    MultiFarmResult r;
};

RunResult runOptions(int pruneMode, const MultiFarmOptions& opts)
{
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%d", pruneMode);
    setEnvVarLocal("SLIME_MULTI_PRUNE", buf);
    RunResult out;
    out.r = planMultiFarm(opts);
    setEnvVarLocal("SLIME_MULTI_PRUNE", "");
    return out;
}

RunResult runWith(int pruneMode, const Case& c)
{
    return runOptions(pruneMode, makeOptions(c));
}

// GPU 窗口得分路径（MockGpu 位图全 1，等价于全史莱姆权重回调）与纯 CPU 结果的逐位一致。
void compareGpuPath(const Case& c, MockGpu& gpu)
{
    check(!c.realSlime, "GPU parity case must use all-slime grid");
    MultiFarmOptions gpuOpts = makeOptions(c);
    gpuOpts.gpu = &gpu;
    const RunResult cpuBase = runWith(0, c);
    const RunResult gpuBase = runOptions(0, gpuOpts);
    const RunResult gpuOpt = runOptions(1, gpuOpts);
    check(cpuBase.r.ok && gpuBase.r.ok && gpuOpt.r.ok, "GPU parity: all runs ok");
    check(gpuBase.r.gpuUsed && gpuOpt.r.gpuUsed, "GPU parity: bitmap used");
    check(gpuBase.r.gpuScoreUsed && gpuOpt.r.gpuScoreUsed, "GPU parity: window scores used");
    check(samePlanSet(gpuBase.r, cpuBase.r), "GPU baseline equals CPU baseline");
    check(samePlanSet(gpuOpt.r, cpuBase.r), "GPU + frame/micro/prune equals CPU baseline");
    check(!gpuBase.r.gpuLocalSearchUsed && !gpuOpt.r.gpuLocalSearchUsed,
          "GPU parity: non-strict path keeps CPU local search (no GPU local-search claim)");
}

void compareCase(const Case& c, int64_t& totalPruned)
{
    char label[160];
    std::snprintf(label, sizeof(label),
                  "case H=%d s=%d K=%d threads=%d realSlime=%d", c.searchHalf, c.scatterHalf,
                  c.portalCount, c.threads, c.realSlime ? 1 : 0);

    const RunResult base = runWith(0, c);       // 旧路径（基线）
    const RunResult frameOnly = runWith(2, c);  // 精确窗口得分表，不剪枝
    const RunResult opt = runWith(1, c);        // 精确窗口得分表 + 上界剪枝
    totalPruned += opt.r.prunedPositions;

    char what[256];
    std::snprintf(what, sizeof(what), "[%s] baseline ok/complete", label);
    check(base.r.ok && base.r.complete && !base.r.best.empty(), what);
    std::snprintf(what, sizeof(what), "[%s] frame-only ok/complete", label);
    check(frameOnly.r.ok && frameOnly.r.complete, what);
    std::snprintf(what, sizeof(what), "[%s] optimized ok/complete", label);
    check(opt.r.ok && opt.r.complete, what);
    std::snprintf(what, sizeof(what), "[%s] plans well formed", label);
    check(plansWellFormed(base.r, c.portalCount, c.searchHalf), what);
    check(plansWellFormed(opt.r, c.portalCount, c.searchHalf), what);

    // 核心等价：剪枝开 == 旧路径；仅窗口表也 == 旧路径（加速不改变结果）。
    std::snprintf(what, sizeof(what), "[%s] optimized equals baseline (exact plans+ties)", label);
    check(samePlanSet(opt.r, base.r), what);
    std::snprintf(what, sizeof(what), "[%s] frame-only equals baseline", label);
    check(samePlanSet(frameOnly.r, base.r), what);
    std::snprintf(what, sizeof(what), "[%s] best score equals baseline", label);
    check(opt.r.best.front().scoreScaled == base.r.best.front().scoreScaled, what);
    std::snprintf(what, sizeof(what), "[%s] cancelled flag equal", label);
    check(opt.r.cancelled == base.r.cancelled, what);
    std::snprintf(what, sizeof(what), "[%s] pruned count non-negative", label);
    check(opt.r.prunedPositions >= 0, what);
}

void compareParallelWithSerial(const Case& serial, const Case& parallel)
{
    const RunResult a = runWith(1, serial);
    const RunResult b = runWith(1, parallel);
    char what[256];
    std::snprintf(what, sizeof(what), "parallel threads=%d equals serial with pruning",
                  parallel.threads);
    check(a.r.ok && b.r.ok && a.r.complete && b.r.complete, what);
    check(samePlanSet(a.r, b.r), what);
}

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // 说明：基线路径（SLIME_MULTI_PRUNE=0）每个位置对每个候选做一次 17×17 窗口扫描，
    // 因此这里用较小范围覆盖参数空间；算法层面的正确性与范围无关。
    const Case cases[] = {
        { 96, 16, 1, 1, false },   { 96, 24, 2, 1, false },  { 128, 16, 2, 1, false },
        { 128, 32, 1, 1, false },  { 128, 32, 3, 1, false }, { 128, 40, 4, 1, false },
        { 160, 32, 2, 1, false },  { 160, 48, 3, 1, false }, { 192, 32, 1, 1, false },
        { 192, 40, 4, 1, false },  { 160, 64, 2, 1, false }, { 128, 32, 2, 1, true },
        { 160, 48, 4, 1, true },   { 192, 64, 3, 1, true },  { 128, 40, 6, 1, false },
        { 160, 32, 2, 4, false },  { 192, 48, 3, 4, false }, { 160, 64, 4, 4, false },
        // K > 8：容斥窗口上限之外，必须走回掩码 OR 评分路径（结果仍须逐位一致）。
        { 96, 32, 10, 1, false },  { 128, 40, 12, 1, false },
    };
    int64_t totalPruned = 0;
    for (const Case& c : cases) compareCase(c, totalPruned);
    // 剪枝必须在测试中真正触发，否则等价测试是空转（同时验证统计字段被正确填回）。
    check(totalPruned > 0, "upper-bound pruning actually triggered in at least one case");

    // 并行（剪枝开）与串行（剪枝开）结果逐位一致（结果确定性不因剪枝而变）。
    compareParallelWithSerial(Case{ 160, 32, 2, 1, false }, Case{ 160, 32, 2, 4, false });
    compareParallelWithSerial(Case{ 192, 48, 3, 1, true }, Case{ 192, 48, 3, 4, true });

    // GPU 窗口得分路径（MockGpu）与纯 CPU 路径逐位一致，含 frame/micro/prune 全开。
    MockGpu gpu;
    compareGpuPath(Case{ 128, 32, 2, 1, false }, gpu);
    compareGpuPath(Case{ 160, 48, 4, 4, false }, gpu);

    // v3.19.0（strict-backend）：严格 GPU 模式（gpuRequired + 带 top-K 的 MockGpu）与旧 CPU
    // 基线逐位一致；严格模式忽略 SLIME_MULTI_PRUNE=0（仍走默认 prune/micro 档、仍用 GPU）。
    {
        const Case strictCases[] = { { 128, 32, 2, 1, false }, { 160, 40, 4, 1, false },
                                     { 160, 48, 4, 4, false } };
        for (const Case& c : strictCases) {
            const RunResult base = runWith(0, c);
            const RunResult opt = runWith(1, c);
            MockGpuTopK strictGpu;
            MultiFarmOptions opts = makeOptions(c);
            opts.gpu = &strictGpu;
            opts.gpuRequired = true;
            const RunResult strict = runOptions(0, opts);   // env=0 必须被严格模式忽略
            check(base.r.ok && opt.r.ok && strict.r.ok && strict.r.complete,
                  "strict GpuTopK: runs ok/complete");
            check(strict.r.gpuStrict && strict.r.gpuUsed && strict.r.gpuScoreUsed &&
                      strict.r.gpuTopKUsed,
                  "strict GpuTopK: all gpu stages used");
            check(strict.r.gpuBitmapSkipReason.empty() && strict.r.gpuScoreSkipReason.empty() &&
                      strict.r.gpuTopKSkipReason.empty(),
                  "strict GpuTopK: no skip state on success");
            check(strict.r.gpuLocalSearchUsed &&
                      strict.r.gpuLocalSearchPositions == strict.r.gpuTopKTotalPositions &&
                      strict.r.gpuLocalSearchSkipReason.empty(),
                  "strict GpuTopK: GPU local search covers all positions (no skip)");
            // 串行时剪枝计数可逐位复现；并行只比较最终方案集合（pruned 计数依赖线程调度）。
            if (c.threads == 1) {
                check(strict.r.prunedPositions == opt.r.prunedPositions,
                      "strict GpuTopK: SLIME_MULTI_PRUNE=0 ignored (pruning active)");
            }
            check(samePlanSet(strict.r, base.r),
                  "strict GpuTopK: equals old cpu baseline (plans+ties)");
        }
    }

    if (g_fail == 0) {
        std::printf("multi_farm_prune_equiv_tests: OK (pruned positions=%lld)\n",
                    static_cast<long long>(totalPruned));
        return 0;
    }
    std::printf("multi_farm_prune_equiv_tests: %d failure(s)\n", g_fail);
    return 1;
}
