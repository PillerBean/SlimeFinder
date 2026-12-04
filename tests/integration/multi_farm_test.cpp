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

    if (g_fail == 0) {
        std::printf("multi_farm_tests: OK\n");
        return 0;
    }
    std::printf("multi_farm_tests: %d failure(s)\n", g_fail);
    return 1;
}
