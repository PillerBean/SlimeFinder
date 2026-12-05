// v3.15.0：多人农场核心冒烟/回归测试（不依赖 GUI）。
#include "core/MultiFarmPlanner.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>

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

class MockGpu : public GpuScan {
public:
    bool available() const noexcept override { return true; }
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
        opt.onBest = [&](const MultiFarmPlan&, int64_t elapsedMs) {
            ++bestNotifies;
            maxElapsed = (std::max)(maxElapsed, elapsedMs);
        };
        opt.progress = [&](const MultiFarmProgress& p) {
            ++progressNotifies;
            maxSinceBest = (std::max)(maxSinceBest, p.sinceBestMs);
        };
        MultiFarmResult r = planMultiFarm(opt);
        check(r.ok && !r.best.empty(), "mock GPU plan");
        check(r.gpuUsed, "mock GPU bitmap used");
        check(r.gpuScoreUsed, "mock GPU window scores used");
        check(r.best.front().scoreScaled == baseline.best.front().scoreScaled,
              "mock GPU score equals CPU score");
        check(bestNotifies > 0, "onBest fired");
        check(progressNotifies > 0, "progress fired");
        check(maxSinceBest >= 0 && maxElapsed >= 0, "progress timing fields valid");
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

    if (g_fail == 0) {
        std::printf("multi_farm_tests: OK\n");
        return 0;
    }
    std::printf("multi_farm_tests: %d failure(s)\n", g_fail);
    return 1;
}
