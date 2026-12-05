// v3.15.0：多人农场核心冒烟/回归测试（不依赖 GUI）。
#include "core/MultiFarmGpuLimits.h"
#include "core/MultiFarmPlanner.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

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
    o.toolY = -63;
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

class MockGpu : public GpuScan {
public:
    MockGpu() = default;
    // v3.15.3：可指定模拟显存；0 = 未知（沿用旧保守上限，供既有测试保持原行为）。
    explicit MockGpu(uint64_t vramBytes) : m_vram(vramBytes) {}
    bool available() const noexcept override { return true; }
    uint64_t globalMemBytes() const noexcept override { return m_vram; }
    bool scanRect(Version, int64_t, int, int, int, int, std::vector<uint8_t>&, std::string*) const override
    {
        return false;
    }
    bool scanRectWords(Version, int64_t, int, int, int w, int h,
                       std::vector<uint64_t>& out, std::string*) const override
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

private:
    uint64_t m_vram = 0;
};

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
            // v3.15.2：挂机点 Y 自动取 Java 史莱姆刷怪带内安全高度（默认 39）。
            check(p.toolY == 39 && p.spawnPlaneY == 39, "single window auto tool Y=39");
            check(p.spawnPlaneY >= -64 && p.spawnPlaneY <= 39, "single window spawn plane in band");
            bool allY39 = true;
            for (const auto& t : p.tools) allY39 = allY39 && t.y == 39;
            check(allY39, "single window every tool Y=39");
            // 挂机点后处理后的有效覆盖：恒等式与上界。
            check(p.effectiveScoreScaled > 0, "single window effective score positive");
            check(p.effectiveScoreScaled <= p.scoreScaled, "single window effective <= raw");
            check(p.effectiveScoreScaled + p.suppressedScoreScaled +
                          p.unactivatedScoreScaled ==
                      p.scoreScaled,
                  "single window coverage invariant");
            check(p.coverageExact, "single window coverage exact");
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
        // v3.15.2：快速档同样使用自动挂机 Y 与有效覆盖模型。
        const auto& fp = r.best.front();
        check(fp.toolY == 39 && fp.spawnPlaneY == 39, "fast mode auto tool Y=39");
        check(!fp.tools.empty(), "fast mode tools present");
        bool fastAllY39 = true;
        for (const auto& t : fp.tools) fastAllY39 = fastAllY39 && t.y == 39;
        check(fastAllY39, "fast mode every tool Y=39");
        check(fp.effectiveScoreScaled > 0 && fp.effectiveScoreScaled <= fp.scoreScaled,
              "fast mode effective coverage bounded");
        // v3.15.5（fast-gpu）：快速全图档现在也有真实 GPU 路径 —— GPU 未注入时仍必须如实
        // 报告 requested/used 全 false；注入 GPU（MockGpu）时中范围应实际走 GPU 且与 CPU 同分。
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
        check(fp.effectiveScoreScaled + fp.suppressedScoreScaled + fp.unactivatedScoreScaled ==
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

    // 18) v3.15.2：挂机 Y 可配置（autoToolY=false 保留旧的手动语义），并自动钳制到刷怪带。
    {
        MultiFarmOptions o = baseOptions();
        o.autoToolY = false;
        o.toolY = -63;
        o.portalCount = 1;
        o.searchHalf = 64;
        o.scatterHalf = 16;
        o.timeBudgetMs = 0;
        o.threads = 1;
        const MultiFarmResult r = planMultiFarm(o);
        check(r.ok && !r.best.empty(), "manual tool Y plan");
        if (r.ok && !r.best.empty()) {
            const auto& p = r.best.front();
            check(p.toolY == -63 && p.spawnPlaneY == -63, "manual tool Y kept (-63)");
            bool allManual = true;
            for (const auto& t : p.tools) allManual = allManual && t.y == -63;
            check(allManual, "manual every tool Y=-63");
            check(p.effectiveScoreScaled + p.suppressedScoreScaled + p.unactivatedScoreScaled ==
                      p.scoreScaled,
                  "manual coverage invariant");
            check(!p.tools.empty(), "manual tools present");
        }
    }

    // 19) v3.15.2：稠密全史莱姆窗口下 24 格禁刷球必然造成损失，必须被精确计入有效覆盖。
    {
        MultiFarmOptions o = baseOptions();
        o.portalCount = 1;
        o.searchHalf = 16;
        o.scatterHalf = 8;
        o.timeBudgetMs = 0;
        o.threads = 1;
        const MultiFarmResult r = planMultiFarm(o);
        check(r.ok && !r.best.empty(), "dense suppression plan");
        if (r.ok && !r.best.empty()) {
            const auto& p = r.best.front();
            check(!p.tools.empty(), "dense suppression tools present");
            check(p.suppressedScoreScaled > 0, "dense suppression accounted (>0)");
            check(p.effectiveScoreScaled < p.scoreScaled, "dense effective < raw");
            check(p.effectiveScoreScaled > 0, "dense effective > 0");
            check(p.effectiveScoreScaled + p.suppressedScoreScaled +
                          p.unactivatedScoreScaled ==
                      p.scoreScaled,
                  "dense coverage invariant");
            check(p.toolY == 39 && p.spawnPlaneY == 39, "dense auto Y=39");
        }
    }

    // 20) v3.15.2：多挂机点同时存在；任一方案都至少保留一个合法挂机点列表（非取消/非零权重时）。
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
            bool inBand = true;
            for (const auto& t : p.tools) inBand = inBand && t.y == 39;
            check(inBand, "multi-tool all Y inside spawn band");
            // 挂机点之间没有完全重复的位置（确定性 + 唯一性）。
            bool distinct = true;
            for (size_t i = 0; i < p.tools.size() && distinct; ++i)
                for (size_t j = i + 1; j < p.tools.size(); ++j)
                    if (p.tools[i].x == p.tools[j].x && p.tools[i].z == p.tools[j].z) {
                        distinct = false;
                        break;
                    }
            check(distinct, "multi-tool positions distinct");
            check(p.effectiveScoreScaled > 0, "multi-tool effective positive");
        }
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

    if (g_fail == 0) {
        std::printf("multi_farm_tests: OK\n");
        return 0;
    }
    std::printf("multi_farm_tests: %d failure(s)\n", g_fail);
    return 1;
}
