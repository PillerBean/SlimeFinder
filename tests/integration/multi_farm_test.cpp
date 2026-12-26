// v3.15.0：多人农场核心冒烟/回归测试（不依赖 GUI）。
#include "core/MultiFarmGpuLimits.h"
#include "core/MultiFarmPlanner.h"
#include "mock_local_search.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <string>

using namespace slime;

static int g_fail = 0;
static void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_fail;
    }
}

static MultiFarmOptions baseOptions()
{
    MultiFarmOptions o;
    o.version = Version::Java;
    o.seed = 0;
    o.centerX = 0;
    o.centerZ = 0;
    o.searchHalf = 256;
    o.scatterHalf = 64;
    o.portalCount = 2;
    o.timeBudgetMs = 200;
    o.isSlimeChunk = [](int, int) { return true; };
    o.chunkWeight = [](int, int) { return 1.0; };
    return o;
}

// v3.15.x（perf-multi-farm）：不限时的小/中规模配置，用于并行 vs 串行严格对照。
static MultiFarmOptions unlimitedOptions(int portalCount, int searchHalf, int scatterHalf, int threads)
{
    MultiFarmOptions o = baseOptions();
    o.portalCount = portalCount;
    o.searchHalf = searchHalf;
    o.scatterHalf = scatterHalf;
    o.timeBudgetMs = 0;
    o.threads = threads;
    return o;
}

static bool samePlan(const MultiFarmPlan& a, const MultiFarmPlan& b)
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

static bool samePlanSet(const MultiFarmResult& a, const MultiFarmResult& b)
{
    if (a.best.size() != b.best.size()) return false;
    for (size_t i = 0; i < a.best.size(); ++i)
        if (!samePlan(a.best[i], b.best[i])) return false;
    return true;
}

static void setEnvVarLocal(const char* name, const char* value)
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

static bool plansWellFormed(const MultiFarmResult& r, int portalCount, int searchHalf)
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

static double strictHashWeight(int cx, int cz);

class MockGpu : public GpuScan {
public:
    MockGpu() = default;
    // v3.15.3：可指定模拟显存；0 = 未知（沿用旧保守上限，供既有测试保持原行为）。
    explicit MockGpu(uint64_t vramBytes) : m_vram(vramBytes) {}
    bool available() const noexcept override { return true; }
    uint64_t globalMemBytes() const noexcept override { return m_vram; }
    // v3.19.0（strict-backend）测试钩子：调用计数 + 可控失败注入（默认全部 0/false，不影响既有测试）。
    mutable int bitmapCalls = 0;
    mutable int scoreCalls = 0;
    mutable int topKCalls = 0;
    mutable int topKPositionsSeen = 0;
    mutable int topKMaxPoolN = 0;
    mutable int localSearchCalls = 0;
    mutable int localSearchPositionsSeen = 0;
    mutable int localSearchMaxPoolN = 0;
    bool failBitmap = false;
    bool failScore = false;
    bool failTopK = false;
    bool failWeight = false;
    bool failLocalSearch = false;
    mutable int weightCalls = 0;
    int failTopKAtCall = -1;   // 1-based；-1 = 不注入
    int failLocalSearchAtCall = -1; // 1-based；-1 = 不注入
    bool scanRect(Version, int64_t, int, int, int, int, std::vector<uint8_t>&, std::string*) const override
    {
        return false;
    }
    bool scanRectWords(Version, int64_t, int, int, int w, int h,
                       std::vector<uint64_t>& out, std::string* err) const override
    {
        ++bitmapCalls;
        if (failBitmap) {
            if (err) *err = "injected bitmap failure";
            return false;
        }
        const int wpr = (w + 63) / 64;
        out.assign(static_cast<size_t>(wpr) * static_cast<size_t>(h), ~0ULL);
        return true;
    }
    bool windowScores(const WindowScoreParams& p, std::vector<int64_t>& out,
                      std::string* err) const override
    {
        ++scoreCalls;
        if (failScore) {
            if (err) *err = "injected window-score failure";
            return false;
        }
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
                        const uint64_t word = p.slimeWords[static_cast<size_t>(lz) * p.wpr + (lx >> 6)];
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
    // v3.19.x（strict-biome）：严格模式的 GPU 群系权重网格（1e9 定点）。
    // 与 strictGpuOptions() 的 chunkWeight 回调同口径（strictHashWeight）。
    bool chunkWeights(const ChunkWeightRequest& req, std::vector<int64_t>& out,
                      std::string* err) const override
    {
        ++weightCalls;
        if (failWeight) {
            if (err) *err = "injected biome-weight failure";
            return false;
        }
        if (req.w <= 0 || req.h <= 0 || req.stepX <= 0 || req.stepZ <= 0 || req.scale != 1 ||
            req.worldGenType != 0 || req.weightY != -63 || req.javaVersionId != 5) {
            if (err) *err = "unexpected chunkWeights request";
            return false;
        }
        const auto fd = [](int a, int b) {
            const int q = a / b;
            const int r = a % b;
            return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
        };
        out.assign(static_cast<size_t>(req.w) * static_cast<size_t>(req.h), 0);
        for (int iz = 0; iz < req.h; ++iz) {
            for (int ix = 0; ix < req.w; ++ix) {
                const int bx = req.originBlockX + ix * req.stepX;
                const int bz = req.originBlockZ + iz * req.stepZ;
                const int cx = fd(bx, 16);
                const int cz = fd(bz, 16);
                out[static_cast<size_t>(iz) * req.w + static_cast<size_t>(ix)] =
                    static_cast<int64_t>(std::llround(strictHashWeight(cx, cz) * 1e9));
            }
        }
        return true;
    }
    // v3.18.5：模拟 GPU 候选池 top-K（按 score desc / flat index asc = nz asc,nx asc）。
    // 用于在不依赖真实 OpenCL 设备的情况下覆盖 planner 的 GPU 候选池分支与结果等价性。
    bool multiFarmTopK(const MultiFarmTopKRequest& req, std::vector<int64_t>& outScores,
                       std::vector<int32_t>& outIndices, std::string* err) const override
    {
        ++topKCalls;
        topKPositionsSeen = req.positionCount;
        topKMaxPoolN = (std::max)(topKMaxPoolN, req.poolN);
        if (failTopK || (failTopKAtCall > 0 && topKCalls == failTopKAtCall)) {
            if (err) *err = "injected top-K failure";
            return false;
        }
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
    // v3.19.y（strict-mf-local）：模拟 GPU 局域交换 + 精确并集评分（与 CPU 求解逐位一致）。
    bool multiFarmLocalSearch(const MultiFarmLocalSearchRequest& req,
                              std::vector<int64_t>& outScores, std::vector<int32_t>& outPicks,
                              std::string* err) const override
    {
        ++localSearchCalls;
        localSearchPositionsSeen = req.positionCount;
        localSearchMaxPoolN = (std::max)(localSearchMaxPoolN, req.poolN);
        if (failLocalSearch ||
            (failLocalSearchAtCall > 0 && localSearchCalls == failLocalSearchAtCall)) {
            if (err) *err = "injected local-search failure";
            return false;
        }
        return slime_test::mockMultiFarmLocalSearch(req, outScores, outPicks, err);
    }

private:
    uint64_t m_vram = 0;
};

// v3.19.0（strict-backend）：全史莱姆（与 MockGpu 全 1 位图一致）+ 确定性变化权重，
// 使严格 GPU 路径与纯 CPU 精确档可以逐位对照，并让上界剪枝在部分用例中真正触发。
static double strictHashWeight(int cx, int cz)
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

static MultiFarmOptions strictGpuOptions(int portalCount, int searchHalf, int scatterHalf,
                                         int threads)
{
    MultiFarmOptions o = unlimitedOptions(portalCount, searchHalf, scatterHalf, threads);
    o.chunkWeight = [](int cx, int cz) { return strictHashWeight(cx, cz); };
    o.javaVersionId = 5; // 1.18.2: GPU biome weights need a concrete 1.18+ version id
    return o;
}

int main()
{
    // 1) K=1、全史莱姆、权重 1：单个 256×256 窗口得分必须精确等于 65536。
    {
        MultiFarmOptions o = baseOptions();
        o.portalCount = 1;
        o.searchHalf = 16;
        o.scatterHalf = 8;
        o.timeBudgetMs = 50;
        MultiFarmResult r = planMultiFarm(o);
        check(r.ok, "single portal ok");
        check(!r.best.empty(), "single portal plan");
        if (r.ok && !r.best.empty()) {
            const auto& p = r.best.front();
            check(p.portals.size() == 1, "single portal count");
            check(p.windows.size() == 1, "single window count");
            check(p.scoreScaled == 65536LL * 1000000000LL, "single window score 65536");
            check(std::abs(p.score - 65536.0) < 1e-6, "single window double score");
            check(p.smallMaxX >= p.smallMinX && p.smallMaxZ >= p.smallMinZ, "small rect valid");
            check(!p.tools.empty(), "single window tools present");
            // v3.15.5（AFK 最小玩家数覆盖）：Java 1.18+ 锁定几何 —— 平台层 Y=-63、假人固定 Y=-38。
            check(p.coverage.platformY == kMultiFarmJava118PlatformY &&
                      p.coverage.toolY == kMultiFarmFixedToolY,
                  "single window locked geometry (-63/-38)");
            bool allFixedY = true;
            for (const auto& t : p.tools) allFixedY = allFixedY && t.y == kMultiFarmFixedToolY;
            check(allFixedY, "single window every tool Y=-38");
            // 窗口得分（raw）仍是旧口径：必须等于目标格加权和 / plan.scoreScaled。
            check(p.coverage.rawScoreScaled == p.scoreScaled, "single window raw equals plan score");
            check(p.coverage.complete, "single window complete coverage");
            check(p.coverage.uncoveredBlocks == 0, "single window uncovered blocks = 0");
            check(p.coverage.suppressedBlocks == 0, "single window no spawn-proof violations");
            check(p.coverage.effectiveScoreScaled == p.scoreScaled,
                  "single window effective == raw (delta 25 > 24)");
            check(p.coverage.consistent(), "single window coverage invariant");
            check(p.coverage.exact, "single window coverage exact");
            bool sameScore = true;
            for (const auto& b : r.best) sameScore = sameScore && b.scoreScaled == p.scoreScaled;
            check(sameScore, "all tied plans have exactly the same score");
            check(static_cast<int>(r.best.size()) <= 20, "ties capped at 20");
        }
    }

    // 2) K=2、时间预算充足：所有窗口中心必须落在小方形内，最大跨度不超过小方形。
    {
        MultiFarmOptions o = baseOptions();
        o.timeBudgetMs = 100;
        MultiFarmResult r = planMultiFarm(o);
        check(r.ok, "K2 ok");
        check(!r.best.empty(), "K2 plan");
        if (r.ok && !r.best.empty()) {
            const auto& p = r.best.front();
            check(p.portals.size() == 2, "K2 count");
            int minX = 1 << 30, maxX = -(1 << 30), minZ = 1 << 30, maxZ = -(1 << 30);
            for (const auto& port : p.portals) {
                minX = (std::min)(minX, port.overX);
                maxX = (std::max)(maxX, port.overX);
                minZ = (std::min)(minZ, port.overZ);
                maxZ = (std::max)(maxZ, port.overZ);
                check(port.netherX * 8 == port.overX, "portal x mapping");
                check(port.netherZ * 8 == port.overZ, "portal z mapping");
            }
            check(maxX - minX <= 2 * o.scatterHalf, "portal x span");
            check(maxZ - minZ <= 2 * o.scatterHalf, "portal z span");
            check(minX >= -o.searchHalf && maxX <= o.searchHalf, "portal x inside big");
            check(minZ >= -o.searchHalf && maxZ <= o.searchHalf, "portal z inside big");
            check(p.scoreScaled >= 65536LL * 1000000000LL, "K2 union at least one window");
        }
    }

    // 3) 权重全 0：合法返回 0 分与空工具。
    {
        MultiFarmOptions o = baseOptions();
        o.chunkWeight = [](int, int) { return 0.0; };
        o.timeBudgetMs = 50;
        MultiFarmResult r = planMultiFarm(o);
        check(r.ok, "zero weight ok");
        if (r.ok && !r.best.empty()) {
            check(r.best.front().scoreScaled == 0, "zero weight score");
            check(r.best.front().tools.empty(), "zero weight tools");
        }
    }

    // 4) 立即取消：仍必须返回一个已知可行结果。
    {
        MultiFarmOptions o = baseOptions();
        std::atomic<bool> cancel{ true };
        o.cancel = &cancel;
        o.timeBudgetMs = 0;
        MultiFarmResult r = planMultiFarm(o);
        check(r.ok, "immediate cancel still ok");
        check(!r.best.empty(), "immediate cancel plan");
        check(r.cancelled, "immediate cancel flag");
    }

    // 5) 非法 K：启动前报错。
    {
        MultiFarmOptions o = baseOptions();
        o.portalCount = 100000;
        MultiFarmResult r = planMultiFarm(o);
        check(!r.ok, "invalid K rejected");
        check(!r.error.empty(), "invalid K error");
    }

    // 6) 仅非 Java：拒绝。
    {
        MultiFarmOptions o = baseOptions();
        o.version = Version::Bedrock;
        MultiFarmResult r = planMultiFarm(o);
        check(!r.ok, "bedrock rejected");
    }

    // 7) GPU 位图 + 窗口得分路径与纯 CPU 结果一致；流式回调可观测。
    {
        MultiFarmOptions cpu = baseOptions();
        cpu.timeBudgetMs = 150;
        MultiFarmResult baseline = planMultiFarm(cpu);
        check(baseline.ok && !baseline.best.empty(), "cpu baseline plan");

        MockGpu gpu;
        MultiFarmOptions opt = baseOptions();
        opt.timeBudgetMs = 150;
        opt.gpu = &gpu;
        int bestNotifies = 0;
        int progressNotifies = 0;
        int64_t maxElapsed = 0;
        int64_t maxSinceBest = 0;
        int64_t maxSampleCount = 0;
        opt.onBest = [&](const MultiFarmPlan&, int64_t elapsedMs) {
            ++bestNotifies;
            maxElapsed = (std::max)(maxElapsed, elapsedMs);
        };
        opt.progress = [&](const MultiFarmProgress& p) {
            ++progressNotifies;
            maxSinceBest = (std::max)(maxSinceBest, p.sinceBestMs);
            maxSampleCount = (std::max)(maxSampleCount, p.sampleCount);
        };
        MultiFarmResult r = planMultiFarm(opt);
        check(r.ok && !r.best.empty(), "mock GPU plan");
        check(r.gpuUsed, "mock GPU bitmap used");
        check(r.gpuScoreUsed, "mock GPU window scores used");
        // v3.15.3：GPU 诊断字段（GUI/探针依据这些字段说明「是否用/为何没用」）。
        check(r.gpuRequested, "mock GPU requested flag");
        check(r.gpuBitmapCells > 0, "mock GPU bitmap cells recorded");
        check(r.gpuScoreCandidates > 0, "mock GPU score candidates recorded");
        check(r.gpuBitmapSkipReason.empty() && r.gpuScoreSkipReason.empty(),
              "mock GPU no skip reason when used");
        check(r.best.front().scoreScaled == baseline.best.front().scoreScaled,
              "mock GPU score equals CPU score");
        check(bestNotifies > 0, "onBest fired");
        check(progressNotifies > 0, "progress fired");
        check(maxSinceBest >= 0 && maxElapsed >= 0, "progress timing fields valid");
        // v3.15.2（sim-upper）：progress 暴露逐评估位置得分统计。
        check(maxSampleCount > 0, "progress exposes sample count");
        check(r.scoreStats.sampleCount >= maxSampleCount, "final stats >= last progress stats");
    }

    // 7b) v3.15.3：GPU 显存自适应上限 —— 纯函数边界 + 低显存设备优雅回退。
    {
        using namespace multifarm_gpu_limits;
        // 未知显存：沿用旧保守上限（16M 区块格 / 8M 候选）。
        check(multiFarmGpuBitmapCellLimit(0) == kUnknownVramBitmapCells,
              "gpu limit: unknown vram keeps legacy bitmap cap");
        check(multiFarmGpuScoreCandidateLimit(0, 1024) == kUnknownVramScoreCandidates,
              "gpu limit: unknown vram keeps legacy score cap");
        // 10GB 真实显卡：允许到精确档硬上限 32M 区块格（修复旧 16M 静默回退）。
        const uint64_t vram10gb = 10ULL * 1024 * 1024 * 1024;
        check(multiFarmGpuBitmapCellLimit(vram10gb) == kExactTierMaxCells,
              "gpu limit: 10GB vram covers exact-tier max cells");
        const int64_t midCells = 20LL * 1024 * 1024;   // 旧实现 16M 上限会静默跳过
        check(multiFarmGpuScoreCandidateLimit(vram10gb, midCells) > 8LL * 1024 * 1024,
              "gpu limit: 10GB vram raises score candidate cap above legacy 8M");
        // 极小显存：上限 < 0 不可能，低显存返回 0/小值，由规划器优雅回退 CPU。
        check(multiFarmGpuBitmapCellLimit(64ULL * 1024 * 1024) < midCells,
              "gpu limit: tiny vram lowers bitmap cap");
        check(multiFarmGpuScoreCandidateLimit(64ULL * 1024 * 1024, midCells) == 0,
              "gpu limit: stage already exceeds tiny vram => score cap 0");
    }

    // 7c) v3.15.3：显存不足时 GPU 预处理被明确跳过（不是静默），结果仍与 CPU 逐位一致。
    {
        MultiFarmOptions cpuOpts = baseOptions();
        cpuOpts.timeBudgetMs = 150;
        const MultiFarmResult cpuResult = planMultiFarm(cpuOpts);

        MockGpu tinyGpu(64ULL * 1024);   // 64KB 显存：位图/权重都放不下（真实中不会出现，模拟低显存判定）
        MultiFarmOptions gpuOpts = baseOptions();
        gpuOpts.timeBudgetMs = 150;
        gpuOpts.gpu = &tinyGpu;
        const MultiFarmResult gpuResult = planMultiFarm(gpuOpts);
        check(gpuResult.ok && !gpuResult.best.empty(), "low-vram GPU fallback plan ok");
        check(gpuResult.gpuRequested, "low-vram GPU requested recorded");
        check(!gpuResult.gpuUsed && !gpuResult.gpuScoreUsed,
              "low-vram GPU preprocessing skipped");
        check(!gpuResult.gpuBitmapSkipReason.empty(),
              "low-vram GPU skip reason recorded (not silent)");
        check(gpuResult.best.front().scoreScaled == cpuResult.best.front().scoreScaled,
              "low-vram GPU fallback score equals CPU");
    }

    // 8) 全图耗时估计：小方形计数与耗时单调性/量级检查。
    {
        const MultiFarmEstimate e1 = estimateMultiFarmTime(512, 128, 4);
        const MultiFarmEstimate e2 = estimateMultiFarmTime(1024, 256, 8);
        check(e1.ok && e2.ok, "estimate valid");
        check(e1.smallSquareCount == 9409, "estimate small square count h512/s128");
        check(e2.smallSquareCount == 37249, "estimate small square count h1024/s256");
        check(e1.seconds > 0.0 && e1.lowSeconds > 0.0 && e1.highSeconds > e1.seconds,
              "estimate interval valid");
        check(e2.seconds > e1.seconds, "estimate grows with search size");
        check(e1.seconds < 10.0 && e2.seconds < 120.0, "estimate magnitude sensible");
    }

    // 9) v3.15.x（perf-multi-farm）：K=1 小范围，并行(4线程/自动)与串行结果必须逐位一致。
    {
        const MultiFarmResult rs = planMultiFarm(unlimitedOptions(1, 128, 32, 1));
        const MultiFarmResult r4 = planMultiFarm(unlimitedOptions(1, 128, 32, 4));
        const MultiFarmResult ra = planMultiFarm(unlimitedOptions(1, 128, 32, 0));
        check(rs.ok && rs.complete && !rs.best.empty(), "parallel parity K1 serial ok");
        check(r4.ok && r4.complete && ra.ok && ra.complete, "parallel parity K1 parallel complete");
        check(samePlanSet(rs, r4), "parallel K1 equals serial");
        check(samePlanSet(rs, ra), "auto threads K1 equals serial");
        check(plansWellFormed(r4, 1, 128), "parallel K1 plan well formed");
    }

    // 10) K=4 中等范围：并行与串行最优分/同分方案集合完全一致（同分顺序也要一致）。
    {
        const MultiFarmResult rs = planMultiFarm(unlimitedOptions(4, 160, 40, 1));
        const MultiFarmResult r4 = planMultiFarm(unlimitedOptions(4, 160, 40, 4));
        const MultiFarmResult ra = planMultiFarm(unlimitedOptions(4, 160, 40, 0));
        check(rs.ok && rs.complete && !rs.best.empty(), "parallel parity K4 serial ok");
        check(r4.ok && r4.complete && ra.ok && ra.complete, "parallel parity K4 parallel complete");
        check(samePlanSet(rs, r4), "parallel K4 equals serial");
        check(samePlanSet(rs, ra), "auto threads K4 equals serial");
        check(plansWellFormed(r4, 4, 160), "parallel K4 plan well formed");
        check(!r4.best.empty() && !rs.best.empty() &&
                  r4.best.front().scoreScaled == rs.best.front().scoreScaled,
              "parallel K4 best score equals serial");
    }

    // 11) GPU 路径（MockGpu）同样要求并行/串行结果一致。
    {
        MockGpu gpu;
        MultiFarmOptions serial = unlimitedOptions(2, 128, 32, 1);
        serial.gpu = &gpu;
        MultiFarmOptions par = unlimitedOptions(2, 128, 32, 4);
        par.gpu = &gpu;
        const MultiFarmResult rs = planMultiFarm(serial);
        const MultiFarmResult rp = planMultiFarm(par);
        check(rs.ok && rs.gpuScoreUsed && rp.ok && rp.gpuScoreUsed, "parallel GPU path used");
        check(rs.gpuTopKUsed && rp.gpuTopKUsed, "parallel GPU candidate top-K used");
        check(rs.gpuTopKPositions > 0 && rs.gpuTopKPoolEntries == rs.gpuTopKPositions * 10,
              "parallel GPU top-K positions/pool entries recorded");
        check(rp.complete && samePlanSet(rs, rp), "parallel GPU equals serial GPU");
    }

    // 12) 时间预算：并行可能提前/推迟完成，但必须返回合法非空结果且 cancelled 标志正确。
    {
        MultiFarmOptions s = baseOptions();
        s.portalCount = 2;
        s.searchHalf = 256;
        s.scatterHalf = 64;
        s.threads = 1;
        s.timeBudgetMs = 60;
        MultiFarmOptions p = s;
        p.threads = 4;
        const MultiFarmResult rs = planMultiFarm(s);
        const MultiFarmResult rp = planMultiFarm(p);
        check(rs.ok && !rs.best.empty() && rp.ok && !rp.best.empty(),
              "parallel budget both non-empty");
        check(!rs.cancelled && !rp.cancelled, "parallel budget not marked cancelled");
        check(plansWellFormed(rs, 2, 256) && plansWellFormed(rp, 2, 256),
              "parallel budget plans valid");
        check(rp.elapsedMs >= 50, "parallel budget roughly respected");
    }

    // 13) SLIME_MULTI_SERIAL=1 必须强制串行，且与 threads=1 结果一致。
    {
        const MultiFarmResult expected = planMultiFarm(unlimitedOptions(1, 128, 32, 1));
        setEnvVarLocal("SLIME_MULTI_SERIAL", "1");
        MultiFarmOptions forced = unlimitedOptions(1, 128, 32, 8);
        const MultiFarmResult got = planMultiFarm(forced);
        setEnvVarLocal("SLIME_MULTI_SERIAL", "");
        check(got.ok && got.complete, "SLIME_MULTI_SERIAL plan ok");
        check(samePlanSet(expected, got), "SLIME_MULTI_SERIAL equals threads=1");
    }

    // 14) v3.15.x：两种算法档位的耗时估计必须有明显差异（全图范围）。
    {
        const int64_t bigHalf = 30000000;
        const MultiFarmEstimate ex =
            estimateMultiFarmTime(static_cast<int>(bigHalf), 512, 4, MultiFarmSearchMode::Exhaustive);
        const MultiFarmEstimate fa =
            estimateMultiFarmTime(static_cast<int>(bigHalf), 512, 4, MultiFarmSearchMode::FastFullMap);
        check(ex.ok && fa.ok, "mode estimates valid");
        check(fa.seconds > 0.0 && std::isfinite(fa.seconds), "fast estimate finite");
        check(ex.seconds > fa.seconds * 10.0, "fast estimate far below exhaustive for full map");
        check(fa.smallSquareCount > 0 && fa.smallSquareCount < ex.smallSquareCount,
              "fast sample count below exhaustive position count");
        check(fa.lowSeconds > 0.0 && fa.highSeconds > fa.seconds, "fast estimate interval valid");
        // 3 参数兼容接口仍然等价于精确档。
        const MultiFarmEstimate legacy = estimateMultiFarmTime(512, 128, 4);
        check(legacy.ok && legacy.smallSquareCount == 9409, "legacy exhaustive estimate unchanged");
    }

    // 15) v3.15.x：快速全图档在中等范围必须返回合法完整方案。
    {
        MultiFarmOptions fast = baseOptions();
        fast.mode = MultiFarmSearchMode::FastFullMap;
        fast.portalCount = 2;
        fast.searchHalf = 1024;
        fast.scatterHalf = 128;
        fast.timeBudgetMs = 0;
        fast.threads = 4;
        const MultiFarmResult r = planMultiFarm(fast);
        check(r.ok && !r.best.empty(), "fast mode plan exists");
        check(r.complete, "fast mode completes unlimited search");
        check(plansWellFormed(r, 2, 1024), "fast mode plan well formed");
        check(r.best.front().scoreScaled > 0, "fast mode positive score");
        // v3.15.5：快速档同样使用核心锁定几何（平台 -63 / 假人 -38）与完整覆盖模型。
        const auto& fp = r.best.front();
        check(fp.coverage.platformY == kMultiFarmJava118PlatformY &&
                  fp.coverage.toolY == kMultiFarmFixedToolY,
              "fast mode locked geometry (-63/-38)");
        check(!fp.tools.empty(), "fast mode tools present");
        bool fastAllFixedY = true;
        for (const auto& t : fp.tools) fastAllFixedY = fastAllFixedY && t.y == kMultiFarmFixedToolY;
        check(fastAllFixedY, "fast mode every tool Y=-38");
        check(fp.coverage.effectiveScoreScaled > 0 &&
                  fp.coverage.effectiveScoreScaled <= fp.scoreScaled,
              "fast mode effective coverage bounded");
        check(fp.coverage.uncoveredBlocks + fp.coverage.effectiveBlocks ==
                  fp.coverage.rawBlocks,
              "fast mode coverage split sums");
        // v3.15.5 fast-gpu: fast full-map now has a real GPU path; with no GPU injected
        // flags must stay false; with MockGpu the bounded range must use GPU and match CPU scores.
        check(!r.gpuRequested && !r.gpuUsed && !r.gpuScoreUsed, "fast mode CPU-only flags");
        {
            MockGpu fastGpu;
            MultiFarmOptions fastGpuOpts = fast;
            fastGpuOpts.portalCount = 1;
            fastGpuOpts.searchHalf = 128;
            fastGpuOpts.scatterHalf = 32;
            const MultiFarmResult rc = planMultiFarm(fastGpuOpts);   // 同配置纯 CPU 基线
            fastGpuOpts.gpu = &fastGpu;
            const MultiFarmResult rg = planMultiFarm(fastGpuOpts);
            check(rg.ok && !rg.best.empty(), "fast tier with GPU adapter plan ok");
            check(rg.gpuRequested, "fast tier records GPU requested");
            check(rg.gpuUsed && rg.gpuScoreUsed,
                  "fast tier uses GPU bitmap + window score table when injected");
            check(rg.gpuBitmapCells > 0 && rg.gpuScoreCandidates > 0,
                  "fast tier GPU diagnostics recorded");
            check(rg.gpuBitmapSkipReason.empty() && rg.gpuScoreSkipReason.empty(),
                  "fast tier GPU no skip reason when used");
            check(rc.ok && !rc.best.empty() &&
                      rg.best.front().scoreScaled == rc.best.front().scoreScaled,
                  "fast tier GPU score equals CPU score");
        }
        check(fp.coverage.effectiveScoreScaled + fp.coverage.uncoveredScoreScaled ==
                  fp.scoreScaled,
              "fast mode coverage invariant");
    }

    // 16) v3.15.x：快速全图档时间预算/立即取消路径都不能为空。
    {
        MultiFarmOptions fast = baseOptions();
        fast.mode = MultiFarmSearchMode::FastFullMap;
        fast.portalCount = 2;
        fast.searchHalf = 2048;
        fast.scatterHalf = 128;
        fast.timeBudgetMs = 120;
        fast.threads = 4;
        const MultiFarmResult r = planMultiFarm(fast);
        check(r.ok && !r.best.empty(), "fast budget non-empty");
        check(!r.cancelled, "fast budget not marked cancelled");
        check(plansWellFormed(r, 2, 2048), "fast budget plan valid");

        MultiFarmOptions c = fast;
        std::atomic<bool> cancel{ true };
        c.cancel = &cancel;
        c.timeBudgetMs = 0;
        const MultiFarmResult rc = planMultiFarm(c);
        check(rc.ok && !rc.best.empty(), "fast immediate cancel non-empty");
        check(rc.cancelled, "fast immediate cancel flag");
    }

    // 17) v3.15.x：快速档采样是精确档位置集合的子集 -> 最优分不应高于精确档。
    {
        MultiFarmOptions ex = baseOptions();
        ex.portalCount = 2;
        ex.searchHalf = 384;
        ex.scatterHalf = 64;
        ex.timeBudgetMs = 0;
        ex.threads = 0;
        const MultiFarmResult re = planMultiFarm(ex);
        MultiFarmOptions fa = ex;
        fa.mode = MultiFarmSearchMode::FastFullMap;
        const MultiFarmResult rf = planMultiFarm(fa);
        check(re.ok && rf.ok && !re.best.empty() && !rf.best.empty(), "fast vs exhaustive plans");
        check(rf.best.front().scoreScaled > 0, "fast vs exhaustive positive score");
        check(rf.best.front().scoreScaled <= re.best.front().scoreScaled,
              "fast tier best score not above exhaustive");
    }

    // 18) v3.15.5：假人 Y 固定为平台上方 25 格（Y=-38），无手动 Y 配置；工具全部同高且几何锁定。
    {
        MultiFarmOptions o = baseOptions();
        o.portalCount = 1;
        o.searchHalf = 64;
        o.scatterHalf = 16;
        o.timeBudgetMs = 0;
        o.threads = 1;
        const MultiFarmResult r = planMultiFarm(o);
        check(r.ok && !r.best.empty(), "fixed tool Y plan");
        if (r.ok && !r.best.empty()) {
            const auto& p = r.best.front();
            check(p.coverage.platformY == kMultiFarmJava118PlatformY &&
                      p.coverage.toolY == kMultiFarmFixedToolY,
                  "fixed geometry platform -63 / tool -38");
            bool allFixedY = true;
            for (const auto& t : p.tools) allFixedY = allFixedY && t.y == kMultiFarmFixedToolY;
            check(allFixedY, "every tool Y=-38");
            check(p.coverage.effectiveScoreScaled + p.coverage.uncoveredScoreScaled ==
                      p.scoreScaled,
                  "fixed geometry coverage invariant");
            check(p.coverage.suppressedBlocks == 0,
                  "delta=25 keeps platform plane free of spawn-proof violations");
            check(!p.tools.empty(), "fixed tool Y tools present");
        }
    }

    // 19) v3.15.5：稠密全史莱姆窗口在锁定几何（Δ=25）下没有禁刷违规，必须做到完整覆盖。
    {
        MultiFarmOptions o = baseOptions();
        o.portalCount = 1;
        o.searchHalf = 16;
        o.scatterHalf = 8;
        o.timeBudgetMs = 0;
        o.threads = 1;
        const MultiFarmResult r = planMultiFarm(o);
        check(r.ok && !r.best.empty(), "dense coverage plan");
        if (r.ok && !r.best.empty()) {
            const auto& p = r.best.front();
            check(!p.tools.empty(), "dense coverage tools present");
            check(p.coverage.suppressedScoreScaled == 0, "dense no suppression loss (delta=25)");
            check(p.coverage.effectiveScoreScaled == p.scoreScaled, "dense effective == raw");
            check(p.coverage.uncoveredScoreScaled == 0, "dense uncovered score 0");
            check(p.coverage.complete, "dense complete coverage");
            check(p.coverage.consistent(), "dense coverage invariant");
        }
    }

    // 20) v3.15.5：多假人同时存在；全部固定 Y=-38、位置互不重复，且完整覆盖。
    {
        MultiFarmOptions o = baseOptions();
        o.portalCount = 4;
        o.searchHalf = 256;
        o.scatterHalf = 64;
        o.timeBudgetMs = 0;
        o.threads = 2;
        const MultiFarmResult r = planMultiFarm(o);
        check(r.ok && !r.best.empty(), "multi-tool plan");
        if (r.ok && !r.best.empty()) {
            const auto& p = r.best.front();
            check(!p.tools.empty(), "multi-tool tools non-empty");
            bool allFixedY = true;
            for (const auto& t : p.tools) allFixedY = allFixedY && t.y == kMultiFarmFixedToolY;
            check(allFixedY, "multi-tool all Y=-38");
            // 挂机点之间没有完全重复的位置（确定性 + 唯一性）。
            bool distinct = true;
            for (size_t i = 0; i < p.tools.size() && distinct; ++i)
                for (size_t j = i + 1; j < p.tools.size(); ++j)
                    if (p.tools[i].x == p.tools[j].x && p.tools[i].z == p.tools[j].z) {
                        distinct = false;
                        break;
                    }
            check(distinct, "multi-tool positions distinct");
            check(p.coverage.effectiveScoreScaled > 0, "multi-tool effective positive");
            check(p.coverage.complete, "multi-tool complete coverage");
        }
    }

    // 20b) v3.15.5：Java 1.18+ 版本门槛（GUI 入口之外的核心兜底）。
    {
        MultiFarmOptions o = baseOptions();
        o.portalCount = 1;
        o.searchHalf = 64;
        o.scatterHalf = 16;
        o.timeBudgetMs = 50;
        o.javaVersionId = 5;   // 1.18.2（javaVersionOptions 的 id）
        const MultiFarmResult ok = planMultiFarm(o);
        check(ok.ok, "java 1.18.2 accepted by version gate");
        o.javaVersionId = 6;   // 1.17.1：低于 1.18 ⇒ 必须拒绝
        const MultiFarmResult bad = planMultiFarm(o);
        check(!bad.ok, "java 1.17.1 rejected by version gate");
        check(bad.error.find("1.18+") != std::string::npos, "version gate error mentions 1.18+");
        check(bad.elapsedMs >= 0, "version gate reject has timing");
        // 快速全图档同样在入口拒绝（不同档位不能绕过门槛）。
        o.mode = MultiFarmSearchMode::FastFullMap;
        o.timeBudgetMs = 0;
        const MultiFarmResult badFast = planMultiFarm(o);
        check(!badFast.ok, "fast tier java 1.17.1 rejected by version gate");
        // 未知 id / Beta 标签：按不支持处理。
        o.mode = MultiFarmSearchMode::Exhaustive;
        o.javaVersionId = 25;  // Beta 1.8
        const MultiFarmResult beta = planMultiFarm(o);
        check(!beta.ok, "beta version rejected by version gate");
    }

    // 21) v3.15.2（sim-upper）：精确档逐评估位置得分统计（Welford）有效、有界、均值合理。
    //     注意不能用 baseOptions 的「全史莱姆 + 权重 1」均匀世界：各位置得分完全相同，
    //     按定义 stddev=0（模型不会生成模拟上界）。这里用确定性的稀疏史莱姆 + 变化权重，
    //     让位置得分离散度 >0，才符合真实世界统计前提。
    {
        MultiFarmOptions o = unlimitedOptions(2, 128, 32, 2);
        o.isSlimeChunk = [](int cx, int cz) {
            return (((cx * 73856093) ^ (cz * 19349663)) % 5) != 0;
        };
        o.chunkWeight = [](int cx, int cz) {
            return 1.0 + 0.1 * static_cast<double>((cx * 31 + cz * 17) & 7);
        };
        const MultiFarmResult r = planMultiFarm(o);
        check(r.ok && r.complete && !r.best.empty(), "sim stats exact plan ok");
        check(r.scoreStats.sampleCount > 0, "sim stats sampleCount > 0 (exact)");
        check(r.scoreStats.mean > 0.0 && std::isfinite(r.scoreStats.mean),
              "sim stats mean positive and finite");
        check(r.scoreStats.stddev() > 0.0 && std::isfinite(r.scoreStats.stddev()),
              "sim stats stddev positive and finite");
        // 全区域位置数 = 1+4n(n+1)，n=(128-32)/8=12 → 625；统计数不能超过位置总数。
        check(r.scoreStats.sampleCount <= 625, "sim stats bounded by full-region positions");
        check(r.scoreStats.mean <= static_cast<double>(r.best.front().scoreScaled),
              "sim stats mean not above accepted best");
        // 均匀（完全平移不变）世界：按定义 stddev=0，模拟上界不应生成。
        const MultiFarmResult uniform = planMultiFarm(unlimitedOptions(2, 128, 32, 2));
        check(uniform.ok && uniform.scoreStats.sampleCount > 0,
              "sim stats uniform world samples collected");
        check(uniform.scoreStats.stddev() == 0.0,
              "sim stats uniform world stddev=0 (model not applicable)");
        // Welford 复算：add 与直接公式在相同输入上一致（统计结构自洽）。
        MultiFarmScoreStats fresh;
        for (const double v : { 100.0, 200.0, 300.0, 400.0 }) fresh.add(v);
        check(fresh.sampleCount == 4, "Welford count");
        check(std::abs(fresh.mean - 250.0) < 1e-12, "Welford mean");
        check(std::abs(fresh.variance() - (50000.0 / 3.0)) < 1e-9, "Welford sample variance");
        check(fresh.sampleCount >= 2 && fresh.stddev() > 0.0, "Welford stddev");
    }

    // 22) v3.19.0（strict-backend）：严格 GPU 模式成功路径。三阶段必用、无 skip 状态、
    //     不建 CPU frame/RMQ；结果与纯 CPU 精确档逐位一致（含同分方案集合与顺序）。
    {
        const MultiFarmResult rc = planMultiFarm(strictGpuOptions(4, 160, 40, 1));
        check(rc.ok && rc.complete && !rc.best.empty(), "strict: cpu baseline ok");
        check(!rc.gpuStrict, "strict: cpu baseline gpuStrict=false");

        MockGpu gpu;
        MultiFarmOptions s = strictGpuOptions(4, 160, 40, 4);
        s.gpu = &gpu;
        s.gpuRequired = true;
        const MultiFarmResult rs = planMultiFarm(s);
        check(rs.ok && rs.complete && !rs.best.empty(), "strict: gpu plan ok/complete");
        check(rs.gpuStrict, "strict: gpuStrict flag set");
        check(rs.gpuUsed && rs.gpuScoreUsed && rs.gpuTopKUsed, "strict: all gpu stages used");
        check(rs.gpuWeightUsed && rs.gpuWeightCells > 0 && gpu.weightCalls == 1,
              "strict: GPU biome weight grid used exactly once (CPU chunkWeight bypassed)");
        check(rs.gpuBitmapSkipReason.empty() && rs.gpuScoreSkipReason.empty() &&
                  rs.gpuTopKSkipReason.empty() && rs.gpuWeightSkipReason.empty(),
              "strict: no skip reasons on success");
        check(rs.gpuTopKTotalPositions == 961 && rs.gpuTopKPositions == 961,
              "strict: gpu top-K covers all 961 positions");
        check(rs.gpuTopKPoolEntries == 961 * 16, "strict: gpu top-K pool entries recorded");
        check(rs.gpuLocalSearchUsed && rs.gpuLocalSearchPositions == 961 &&
                  rs.gpuLocalSearchSkipReason.empty(),
              "strict: GPU local search covers all 961 positions (no skip)");
        check(gpu.localSearchCalls == 1 && gpu.localSearchPositionsSeen == 961 &&
                  gpu.localSearchMaxPoolN == 16,
              "strict: one local-search call with poolN=16 for the whole batch");
        check(!rc.gpuLocalSearchUsed, "strict: CPU baseline does not claim GPU local search");
        check(gpu.bitmapCalls == 1 && gpu.scoreCalls == 1 && gpu.topKCalls == 1,
              "strict: normal-vram path uses one bitmap/score/top-K call");
        check(samePlanSet(rs, rc), "strict: equals cpu baseline");
    }

    // 23) v3.19.0：严格模式忽略禁用/研究开关（SLIME_MULTI_NO_GPU_TOPK）且不产生 skip 状态；
    //     非严格模式仍按旧语义尊重该开关（回退 CPU 候选池，结果一致）。
    {
        const MultiFarmResult rc = planMultiFarm(strictGpuOptions(4, 160, 40, 1));
        setEnvVarLocal("SLIME_MULTI_NO_GPU_TOPK", "1");
        MockGpu gpu;
        MultiFarmOptions s = strictGpuOptions(4, 160, 40, 1);
        s.gpu = &gpu;
        s.gpuRequired = true;
        const MultiFarmResult rs = planMultiFarm(s);
        setEnvVarLocal("SLIME_MULTI_NO_GPU_TOPK", "");
        check(rs.ok && rs.gpuUsed && rs.gpuScoreUsed && rs.gpuTopKUsed,
              "strict: ignores SLIME_MULTI_NO_GPU_TOPK");
        check(rs.gpuTopKSkipReason.empty(), "strict: env switch leaves no skip reason");
        check(samePlanSet(rs, rc), "strict: env-off result equals cpu baseline");

        setEnvVarLocal("SLIME_MULTI_NO_GPU_TOPK", "1");
        MockGpu gpu2;
        MultiFarmOptions r2 = strictGpuOptions(4, 160, 40, 1);
        r2.gpu = &gpu2;
        const MultiFarmResult rr = planMultiFarm(r2);
        setEnvVarLocal("SLIME_MULTI_NO_GPU_TOPK", "");
        check(rr.ok && !rr.gpuTopKUsed && !rr.gpuTopKSkipReason.empty(),
              "relaxed: SLIME_MULTI_NO_GPU_TOPK still disables gpu top-K");
        check(samePlanSet(rr, rc), "relaxed: env-off result equals cpu baseline");
    }

    // 24) v3.19.0：GPU top-K 按批（chunk）调用（SLIME_MULTI_GPU_TOPK_BATCH 测试钩子缩小批），
    //     批可跨连续环累积（posCap 至少一个最大环 = 96；每批约 81~96 个位置 / 8 次调用），
    //     位置数/池条目数上限已删除；多批结果与 CPU 基线逐位一致，统计跨批累计正确。
    {
        const MultiFarmResult rc = planMultiFarm(strictGpuOptions(2, 128, 32, 1));
        setEnvVarLocal("SLIME_MULTI_GPU_TOPK_BATCH", "30");   // poolN=10：条目预算 3 → posCap 取 maxRing=96
        MockGpu gpu;
        MultiFarmOptions s = strictGpuOptions(2, 128, 32, 2);
        s.gpu = &gpu;
        s.gpuRequired = true;
        const MultiFarmResult rs = planMultiFarm(s);
        setEnvVarLocal("SLIME_MULTI_GPU_TOPK_BATCH", "");
        check(rs.ok && rs.complete && !rs.best.empty(), "strict chunk: plan ok");
        check(gpu.topKCalls > 1, "strict chunk: multiple top-K calls issued");
        check(gpu.topKPositionsSeen <= 96, "strict chunk: each top-K call bounded (<= maxRing)");
        check(rs.gpuTopKPositions == 625 && rs.gpuTopKTotalPositions == 625,
              "strict chunk: all 625 positions pooled across chunks");
        check(rs.gpuTopKPoolEntries == 625 * 10,
              "strict chunk: pool entries summed across chunks");
        check(rs.gpuLocalSearchUsed && rs.gpuLocalSearchPositions == 625 &&
                  rs.gpuLocalSearchSkipReason.empty() && gpu.localSearchCalls > 1 &&
                  gpu.localSearchCalls == gpu.topKCalls,
              "strict chunk: local search follows every top-K batch and covers all 625 positions");
        check(samePlanSet(rs, rc), "strict chunk: equals cpu baseline");
    }

    // 24b) v3.19.0：GPU top-K 中途失败 —— 严格模式必须报 candidate-pool 阶段错误（绝不回退）；
    //      非严格模式从下一批起回退 CPU 候选扫描（frame 未建时经 GPU 分数缓存），结果仍与基线一致。
    {
        const MultiFarmResult rc = planMultiFarm(strictGpuOptions(2, 128, 32, 1));
        setEnvVarLocal("SLIME_MULTI_GPU_TOPK_BATCH", "30");
        MockGpu gpuFail;
        gpuFail.failTopKAtCall = 3;
        MultiFarmOptions sf = strictGpuOptions(2, 128, 32, 1);
        sf.gpu = &gpuFail;
        sf.gpuRequired = true;
        const MultiFarmResult rf = planMultiFarm(sf);
        setEnvVarLocal("SLIME_MULTI_GPU_TOPK_BATCH", "");
        check(!rf.ok && !rf.cancelled, "strict mid-run top-K failure: fails, not cancelled");
        check(rf.error.find("strict GPU mode") != std::string::npos &&
                  rf.error.find("candidate-pool") != std::string::npos &&
                  rf.error.find("injected top-K failure") != std::string::npos,
              "strict mid-run top-K failure: error names stage+reason");
        check(gpuFail.topKCalls == 3 && gpuFail.topKPositionsSeen <= 96,
              "strict mid-run top-K failure: stops at first failing batch");

        setEnvVarLocal("SLIME_MULTI_GPU_TOPK_BATCH", "30");
        MockGpu gpuFallback;
        gpuFallback.failTopKAtCall = 3;
        MultiFarmOptions sr = strictGpuOptions(2, 128, 32, 1);
        sr.gpu = &gpuFallback;
        const MultiFarmResult rr = planMultiFarm(sr);
        setEnvVarLocal("SLIME_MULTI_GPU_TOPK_BATCH", "");
        check(rr.ok && rr.complete && !rr.best.empty(), "relaxed mid-run top-K failure: fallback ok");
        check(rr.gpuTopKUsed && !rr.gpuTopKSkipReason.empty(),
              "relaxed mid-run top-K failure: partial gpu use + reason");
        check(!rr.gpuLocalSearchUsed, "relaxed mid-run top-K failure: no GPU local search claim");
        check(rr.gpuTopKPositions > 0 && rr.gpuTopKPositions < rr.gpuTopKTotalPositions &&
                  gpuFallback.topKCalls == 3 && gpuFallback.topKPositionsSeen <= 96,
              "relaxed mid-run top-K failure: earlier batches gpu, rest cpu");
        check(samePlanSet(rr, rc), "relaxed mid-run top-K failure: equals cpu baseline");
    }

    // 25) v3.19.y（strict-mf-local）：K>8 / poolN>32 现由加宽的 top-K（poolN<=64）+
    //     GPU 局域交换（扫描线并集，K<=16）覆盖；K>16 / poolN>64 仍是显式 candidate-pool
    //     门禁；候选点阵 > kMaxCandidates 的距离预筛门禁保持不变（均不得回退 CPU）。
    {
        // (a) K=9/12/16 ⇒ poolN=36/48/64：严格 GPU 与 CPU 基线逐位一致（含 K>8 并集评分）。
        for (int k : { 9, 12, 16 }) {
            const int poolN = (std::max)(k + 8, k * 4);
            const MultiFarmResult rc = planMultiFarm(strictGpuOptions(k, 64, 32, 1));
            check(rc.ok && rc.complete && !rc.best.empty(), "strict K>8: cpu baseline ok");
            MockGpu gpu;
            MultiFarmOptions s = strictGpuOptions(k, 64, 32, 1);
            s.gpu = &gpu;
            s.gpuRequired = true;
            const MultiFarmResult rs = planMultiFarm(s);
            check(rs.ok && rs.complete && !rs.best.empty(),
                  "strict K>8: gpu plan ok/complete (K=9/12/16 now supported)");
            check(rs.gpuStrict && rs.gpuTopKUsed && rs.gpuLocalSearchUsed &&
                      rs.gpuTopKPositions == 81 && rs.gpuLocalSearchPositions == 81 &&
                      rs.gpuTopKPoolEntries == 81 * poolN &&
                      gpu.localSearchMaxPoolN == poolN &&
                      rs.gpuLocalSearchSkipReason.empty(),
                  "strict K>8: widened top-K + GPU local search cover all 81 positions");
            check(samePlanSet(rs, rc), "strict K>8: equals cpu baseline (plans+ties)");
            MockGpu gpuRelaxed;
            MultiFarmOptions r = strictGpuOptions(k, 64, 32, 1);
            r.gpu = &gpuRelaxed;
            const MultiFarmResult rr = planMultiFarm(r);
            check(rr.ok && rr.gpuTopKUsed && !rr.gpuLocalSearchUsed,
                  "relaxed K>8: GPU top-K used, CPU local search kept");
            check(samePlanSet(rr, rc), "relaxed K>8: equals cpu baseline");
        }
        // K=17 ⇒ poolN=max(25,68)=68 > 64：仍是显式 candidate-pool 门禁（不回退 CPU）。
        MockGpu gpu17;
        MultiFarmOptions s17 = strictGpuOptions(17, 64, 32, 1);
        s17.gpu = &gpu17;
        s17.gpuRequired = true;
        const MultiFarmResult rs17 = planMultiFarm(s17);
        check(!rs17.ok && rs17.error.find("strict GPU mode") != std::string::npos &&
                  rs17.error.find("candidate-pool") != std::string::npos &&
                  rs17.error.find("poolN") != std::string::npos,
              "strict gate K>16: candidate-pool error names poolN");
        check(gpu17.topKCalls == 0, "strict gate K>16: no top-K call / no cpu candidate scan");
        MockGpu gpu17r;
        MultiFarmOptions r17 = strictGpuOptions(17, 64, 32, 1);
        r17.gpu = &gpu17r;
        const MultiFarmResult rr17 = planMultiFarm(r17);
        check(rr17.ok && !rr17.gpuTopKUsed && !rr17.gpuTopKSkipReason.empty(),
              "relaxed gate K>16: falls back to cpu candidate pool");

        // (b) scatterHalf=576 ⇒ 候选点阵 145×145 = 21025 > 20000（距离预筛）
        const MultiFarmResult rcBig = planMultiFarm(strictGpuOptions(1, 576, 576, 1));
        check(rcBig.ok && !rcBig.best.empty(), "strict gate scatter>20k: cpu baseline ok");
        MockGpu gpuBig;
        MultiFarmOptions sb = strictGpuOptions(1, 576, 576, 1);
        sb.gpu = &gpuBig;
        sb.gpuRequired = true;
        const MultiFarmResult rsb = planMultiFarm(sb);
        check(!rsb.ok && rsb.error.find("strict GPU mode") != std::string::npos &&
                  rsb.error.find("candidate-pool") != std::string::npos &&
                  rsb.error.find("20000") != std::string::npos,
              "strict gate scatter>20k: candidate-pool error names 20000");
        check(gpuBig.topKCalls == 0,
              "strict gate scatter>20k: no top-K call / no cpu candidate scan");
    }

    // 26) v3.19.0：低显存严格模式不跳过/不回退 —— 规划器用现有 scanRectWords/windowScores
    //     做行带位图 + 2D 窗口得分分块（全部 GPU）；结果与 CPU 基线、普通显存严格模式逐位一致。
    {
        const MultiFarmResult rc = planMultiFarm(strictGpuOptions(2, 64, 16, 1));
        check(rc.ok && !rc.best.empty(), "strict low-vram: cpu baseline ok");
        MockGpu normal;
        MultiFarmOptions sn = strictGpuOptions(2, 64, 16, 1);
        sn.gpu = &normal;
        sn.gpuRequired = true;
        const MultiFarmResult rn = planMultiFarm(sn);
        check(rn.ok && rn.gpuTopKUsed, "strict low-vram: normal-vram strict baseline ok");

        MockGpu tiny(32ULL * 1024);   // 32KB：位图上限 455 格 < 625 格；窗口得分整表放不下
        MultiFarmOptions sv = strictGpuOptions(2, 64, 16, 1);
        sv.gpu = &tiny;
        sv.gpuRequired = true;
        const MultiFarmResult rv = planMultiFarm(sv);
        check(rv.ok && rv.complete && !rv.best.empty(), "strict low-vram: tiled plan ok");
        check(rv.gpuUsed && rv.gpuScoreUsed && rv.gpuTopKUsed,
              "strict low-vram: all gpu stages used");
        check(rv.gpuBitmapSkipReason.empty() && rv.gpuScoreSkipReason.empty() &&
                  rv.gpuTopKSkipReason.empty(),
              "strict low-vram: no skip reasons");
        check(rv.gpuLocalSearchUsed && rv.gpuLocalSearchPositions == 169 &&
                  rv.gpuLocalSearchSkipReason.empty(),
              "strict low-vram: GPU local search covers all 169 positions (prefix on GPU)");
        check(tiny.bitmapCalls > 1, "strict low-vram: bitmap tiled into row bands");
        check(tiny.scoreCalls > 1, "strict low-vram: window scores tiled into blocks");
        check(samePlanSet(rv, rc), "strict low-vram: equals cpu baseline");
        check(samePlanSet(rv, rn), "strict low-vram: equals normal-vram strict");
    }

    // 27) v3.19.0：严格模式任一 GPU 阶段失败/缺失 ⇒ error 指明 stage，绝不产出 CPU 回退的 ok 结果。
    {
        MultiFarmOptions noGpu = strictGpuOptions(2, 128, 32, 1);
        noGpu.gpuRequired = true;
        const MultiFarmResult r0 = planMultiFarm(noGpu);
        check(!r0.ok && r0.gpuStrict, "strict fail: missing gpu rejected");
        check(r0.error.find("strict GPU mode") != std::string::npos &&
                  r0.error.find("backend") != std::string::npos,
              "strict fail: missing gpu error names backend");

        MockGpu gpuBitmap;
        gpuBitmap.failBitmap = true;
        MultiFarmOptions sb = strictGpuOptions(2, 128, 32, 1);
        sb.gpu = &gpuBitmap;
        sb.gpuRequired = true;
        const MultiFarmResult rb = planMultiFarm(sb);
        check(!rb.ok && rb.error.find("bitmap") != std::string::npos,
              "strict fail: bitmap failure reported with stage");

        // v3.19.x（strict-biome）：GPU 群系权重失败 → biome-weight 阶段失败（绝不回退 CPU）。
        MockGpu gpuWeight;
        gpuWeight.failWeight = true;
        MultiFarmOptions sw = strictGpuOptions(2, 128, 32, 1);
        sw.gpu = &gpuWeight;
        sw.gpuRequired = true;
        const MultiFarmResult rw = planMultiFarm(sw);
        check(!rw.ok && rw.error.find("strict GPU mode") != std::string::npos &&
                  rw.error.find("biome-weight") != std::string::npos &&
                  rw.error.find("injected biome-weight failure") != std::string::npos,
              "strict fail: biome-weight failure reported with stage+reason");
        check(gpuWeight.weightCalls == 1 && !rw.gpuWeightSkipReason.empty(),
              "strict fail: biome-weight attempted once, skip reason populated");

        MockGpu gpuScore;
        gpuScore.failScore = true;
        MultiFarmOptions ss = strictGpuOptions(2, 128, 32, 1);
        ss.gpu = &gpuScore;
        ss.gpuRequired = true;
        const MultiFarmResult rsc = planMultiFarm(ss);
        check(!rsc.ok && rsc.error.find("window-score") != std::string::npos,
              "strict fail: window-score failure reported with stage");

        MockGpu gpuTopK;
        gpuTopK.failTopK = true;
        MultiFarmOptions st = strictGpuOptions(2, 128, 32, 1);
        st.gpu = &gpuTopK;
        st.gpuRequired = true;
        const MultiFarmResult rt = planMultiFarm(st);
        check(!rt.ok && rt.error.find("candidate-pool") != std::string::npos,
              "strict fail: candidate-pool failure reported with stage");
        check(!rt.cancelled && rt.gpuUsed && rt.gpuScoreUsed,
              "strict fail: earlier gpu stages recorded, not cancelled");

        // v3.19.y（strict-mf-local）：GPU 局域交换失败 → local-search 阶段错误（绝不回退 CPU）。
        MockGpu gpuLocal;
        gpuLocal.failLocalSearch = true;
        MultiFarmOptions sl = strictGpuOptions(2, 128, 32, 1);
        sl.gpu = &gpuLocal;
        sl.gpuRequired = true;
        const MultiFarmResult rl = planMultiFarm(sl);
        check(!rl.ok && !rl.cancelled &&
                  rl.error.find("strict GPU mode") != std::string::npos &&
                  rl.error.find("local-search") != std::string::npos &&
                  rl.error.find("injected local-search failure") != std::string::npos,
              "strict fail: local-search failure reported with stage+reason");
        check(gpuLocal.localSearchCalls == 1 && rl.gpuUsed && rl.gpuScoreUsed,
              "strict fail: local-search attempted after top-K, earlier stages recorded");

        // 分批（chunked）时的中途 local-search 失败：立即终止，不回退 CPU。
        setEnvVarLocal("SLIME_MULTI_GPU_TOPK_BATCH", "30");
        MockGpu gpuLocalMid;
        gpuLocalMid.failLocalSearchAtCall = 2;
        MultiFarmOptions slm = strictGpuOptions(2, 128, 32, 1);
        slm.gpu = &gpuLocalMid;
        slm.gpuRequired = true;
        const MultiFarmResult rlm = planMultiFarm(slm);
        setEnvVarLocal("SLIME_MULTI_GPU_TOPK_BATCH", "");
        check(!rlm.ok && rlm.error.find("local-search") != std::string::npos &&
                  rlm.error.find("injected local-search failure") != std::string::npos,
              "strict mid-run local-search failure: error names stage+reason");
        check(gpuLocalMid.topKCalls == 2 && gpuLocalMid.localSearchCalls == 2,
              "strict mid-run local-search failure: stops at first failing batch");

        const MultiFarmResult rc = planMultiFarm(strictGpuOptions(2, 128, 32, 1));
        // 非严格模式不调用 GPU 局域交换（保持 CPU 容斥/掩码评分路径）；注入失败也不影响结果。
        MockGpu gpuLocalRelaxed;
        gpuLocalRelaxed.failLocalSearch = true;
        MultiFarmOptions srl = strictGpuOptions(2, 128, 32, 1);
        srl.gpu = &gpuLocalRelaxed;
        const MultiFarmResult rlr = planMultiFarm(srl);
        check(rlr.ok && !rlr.gpuLocalSearchUsed && gpuLocalRelaxed.localSearchCalls == 0 &&
                  samePlanSet(rlr, rc),
              "relaxed: local search stays on CPU (GPU method not called), equals baseline");

        // 非严格模式同一 top-K 失败：回退 CPU 候选扫描且结果与基线一致。
        MockGpu gpuFallback;
        gpuFallback.failTopK = true;
        MultiFarmOptions rf = strictGpuOptions(2, 128, 32, 1);
        rf.gpu = &gpuFallback;
        const MultiFarmResult rfb = planMultiFarm(rf);
        check(rfb.ok && rfb.gpuScoreUsed && !rfb.gpuTopKUsed &&
                  rfb.gpuTopKSkipReason.find("injected top-K failure") != std::string::npos,
              "relaxed fail: top-K failure falls back to cpu with reason");
        check(samePlanSet(rfb, rc), "relaxed fail: fallback equals cpu baseline");
    }

    // 23b) v3.19.0：严格模式忽略 SLIME_MULTI_PRUNE（研究开关不得关掉 micro/prune 或改变后端）。
    //      该用例 CPU 精确档默认会剪枝 15 个位置；env=0 的严格运行仍必须剪枝同样数量。
    {
        MultiFarmOptions cpu = strictGpuOptions(4, 160, 40, 1);
        const MultiFarmResult rc = planMultiFarm(cpu);
        check(rc.ok && rc.prunedPositions > 0, "strict prune env: baseline triggers pruning");
        setEnvVarLocal("SLIME_MULTI_PRUNE", "0");
        MockGpu gpu;
        MultiFarmOptions s = strictGpuOptions(4, 160, 40, 1);
        s.gpu = &gpu;
        s.gpuRequired = true;
        const MultiFarmResult rs = planMultiFarm(s);
        setEnvVarLocal("SLIME_MULTI_PRUNE", "");
        check(rs.ok && rs.gpuTopKUsed && rs.prunedPositions == rc.prunedPositions,
              "strict: ignores SLIME_MULTI_PRUNE=0 (pruning/micro stay active)");
        check(rs.gpuLocalSearchUsed && rs.gpuLocalSearchPositions == 961,
              "strict: GPU local search active with pruning enabled");
        check(samePlanSet(rs, rc), "strict: SLIME_MULTI_PRUNE=0 result equals baseline");
    }

    // 26b) v3.19.0：删除位置数上限（旧 totalPosEst>400000 门禁）—— 403225 个位置的严格
    //      GPU top-K 全量完成；旧实现在该规模会整段回退 CPU（严格模式则必须失败）。这里
    //      K=1、scatterHalf=8（poolN=9）以便在测试时间内跑完，并与 CPU 基线逐位对照。
    {
        const int searchHalf = 2544;   // freeHalf = 2536 → 317 环 → 1+4*317*318 = 403225 位置
        const int scatterHalf = 8;
        MultiFarmOptions cpu = strictGpuOptions(1, searchHalf, scatterHalf, 1);
        const MultiFarmResult rc = planMultiFarm(cpu);
        check(rc.ok && rc.complete && !rc.best.empty(), "strict >400k: cpu baseline ok");
        MockGpu gpu;
        MultiFarmOptions s = strictGpuOptions(1, searchHalf, scatterHalf, 1);
        s.gpu = &gpu;
        s.gpuRequired = true;
        const MultiFarmResult rs = planMultiFarm(s);
        check(rs.ok && rs.complete && !rs.best.empty(), "strict >400k: plan ok/complete");
        check(rs.gpuUsed && rs.gpuScoreUsed && rs.gpuTopKUsed,
              "strict >400k: all gpu stages used");
        check(rs.gpuLocalSearchUsed && rs.gpuLocalSearchPositions == 403225 &&
                  gpu.localSearchCalls >= 2 && rs.gpuLocalSearchSkipReason.empty(),
              "strict >400k: GPU local search covers all 403225 positions across batches");
        check(rs.gpuTopKTotalPositions == 403225 && rs.gpuTopKPositions == 403225,
              "strict >400k: 403225 positions pooled (old 400000 cap removed)");
        check(rs.gpuTopKPoolEntries == 403225 * 9 && gpu.topKCalls >= 2 &&
                  gpu.topKCalls <= 16 && gpu.topKPositionsSeen <= 116508,
              "strict >400k: >3.6M pool entries pooled in a few multi-ring batches");
        check(samePlanSet(rs, rc), "strict >400k: equals cpu baseline");
    }

    // 26c) v3.19.0：严格模式下用户取消仍保持既有 best-so-far 语义（complete=false、cancelled=true），
    //      这是取消语义而非 GPU→CPU 回退：不产生 skip 原因，也不应误报为阶段错误。
    {
        std::atomic<bool> cancel{ true };
        MockGpu gpu;
        MultiFarmOptions s = strictGpuOptions(2, 128, 32, 1);
        s.cancel = &cancel;
        s.gpu = &gpu;
        s.gpuRequired = true;
        s.timeBudgetMs = 0;
        const MultiFarmResult r = planMultiFarm(s);
        check(r.ok && r.cancelled && !r.complete && !r.best.empty(),
              "strict cancel: best-so-far returned as cancelled/not complete");
        check(r.gpuUsed && r.gpuScoreUsed, "strict cancel: earlier gpu stages used");
        check(r.gpuTopKSkipReason.empty(), "strict cancel: no fake gpu skip reason");
    }

    if (g_fail == 0) {
        std::printf("multi_farm_tests: OK\n");
        return 0;
    }
    std::printf("multi_farm_tests: %d failure(s)\n", g_fail);
    return 1;
}
