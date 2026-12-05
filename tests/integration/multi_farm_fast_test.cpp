// v3.15.2（fast-quality）：多人农场「快速全图」档专项测试（不依赖 GUI）。
//
// 覆盖：
// - 预算驱动：0.2s / 2s / 5s 中等范围必须非空、合法、墙钟不超过预算的 1.5 倍；
//   质量随预算单调（不严格保证，但收敛路径上应当成立）；
// - 全图范围 + 小预算：快速返回合法结果（内存/时间都有界）；
// - 取消（预先取消 / 运行中取消）/ 1ms 极小预算：路径都返回已知可行结果，不为空；
// - 不限时（预算 0）逐级加密到 8 格点阵全枚举：并行/串行结果一致，且与精确档同分；
// - 时间预算 0=不限时语义、数小时预算在可收敛范围不会空耗预算；
// - 估计模型：三参数「质量档」为小时级（全图），预算感知版本随预算单调；
// - progress / onBest 回调契约（fraction 单调、elapsed 单调、bestScore 不降）。
#include "core/MultiFarmFastPlanner.h"
#include "core/MultiFarmPlanner.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

using namespace slime;

static int g_fail = 0;
static void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_fail;
    }
}

namespace {

int64_t nowMsSteady()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

uint64_t mix64(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

// 确定性合成世界：约 10% 史莱姆区块 + 平滑可变的群系权重（便宜的回调，测试聚焦核心算法）。
struct SynthWorld {
    int64_t seed = 0;

    bool isSlime(int cx, int cz) const
    {
        const uint64_t h = mix64(static_cast<uint64_t>(static_cast<uint32_t>(cx)) |
                                 (static_cast<uint64_t>(static_cast<uint32_t>(cz)) << 32) ^
                                     static_cast<uint64_t>(seed));
        return (h >> 60) == 0;  // 约 1/16
    }
    double weight(int cx, int cz) const
    {
        const uint64_t h = mix64((static_cast<uint64_t>(static_cast<uint32_t>(cx)) * 0x9E3779B1ULL) ^
                                 (static_cast<uint64_t>(static_cast<uint32_t>(cz)) *
                                  0x85EBCA77ULL) ^
                                 static_cast<uint64_t>(seed * 7919));
        // 低频权重（模拟群系分布），量级 0.2~1.0。
        const double t = static_cast<double>((h >> 40) & 0xffff) / 65535.0;
        return 0.2 + 0.8 * t;
    }
};

MultiFarmOptions synthOptions(const SynthWorld& world, int searchHalf, int scatterHalf, int portalCount,
                              int64_t budgetMs)
{
    MultiFarmOptions o;
    o.version = Version::Java;
    o.seed = world.seed;
    o.centerX = 0;
    o.centerZ = 0;
    o.searchHalf = searchHalf;
    o.scatterHalf = scatterHalf;
    o.portalCount = portalCount;
    o.mode = MultiFarmSearchMode::FastFullMap;
    o.timeBudgetMs = budgetMs;
    o.toolY = -63;
    o.isSlimeChunk = [&world](int cx, int cz) { return world.isSlime(cx, cz); };
    o.chunkWeight = [&world](int cx, int cz) { return world.weight(cx, cz); };
    return o;
}

bool plansWellFormed(const MultiFarmResult& r, int portalCount, int searchHalf, int scatterHalf)
{
    if (!r.ok || r.best.empty()) return false;
    const MultiFarmPlan& p = r.best.front();
    if (static_cast<int>(p.portals.size()) != portalCount) return false;
    if (p.windows.size() != p.portals.size()) return false;
    if (p.portals.empty()) return false;
    for (const auto& port : p.portals) {
        if (port.netherX * 8 != port.overX || port.netherZ * 8 != port.overZ) return false;
        if (port.overX < -searchHalf || port.overX > searchHalf) return false;
        if (port.overZ < -searchHalf || port.overZ > searchHalf) return false;
    }
    int minX = 1 << 30, maxX = -(1 << 30), minZ = 1 << 30, maxZ = -(1 << 30);
    for (const auto& port : p.portals) {
        minX = (std::min)(minX, port.overX);
        maxX = (std::max)(maxX, port.overX);
        minZ = (std::min)(minZ, port.overZ);
        maxZ = (std::max)(maxZ, port.overZ);
    }
    if (maxX - minX > 2 * scatterHalf) return false;
    if (maxZ - minZ > 2 * scatterHalf) return false;
    if (p.smallMaxX < p.smallMinX || p.smallMaxZ < p.smallMinZ) return false;
    for (const auto& b : r.best) {
        if (b.scoreScaled != p.scoreScaled) return false;
    }
    return true;
}

bool samePlan(const MultiFarmPlan& a, const MultiFarmPlan& b)
{
    if (a.scoreScaled != b.scoreScaled) return false;
    if (a.smallMinX != b.smallMinX || a.smallMinZ != b.smallMinZ ||
        a.smallMaxX != b.smallMaxX || a.smallMaxZ != b.smallMaxZ)
        return false;
    if (a.portals.size() != b.portals.size()) return false;
    for (size_t i = 0; i < a.portals.size(); ++i) {
        if (a.portals[i].netherX != b.portals[i].netherX ||
            a.portals[i].netherZ != b.portals[i].netherZ)
            return false;
    }
    return true;
}

} // namespace

int main()
{
    const SynthWorld world{ 20261205 };

    // 1) 预算驱动：0.2s / 2s / 5s 中等范围 —— 非空、合法、墙钟 ≤ 预算*1.5；质量随预算单调。
    {
        int64_t scores[3] = { 0, 0, 0 };
        const int64_t budgets[3] = { 200, 2000, 5000 };
        for (int i = 0; i < 3; ++i) {
            MultiFarmOptions o = synthOptions(world, 1024, 128, 2, budgets[i]);
            int progressCount = 0;
            int bestNotifies = 0;
            double lastFraction = 0.0;
            bool fractionMonotone = true;
            bool fractionInRange = true;
            int64_t lastElapsed = 0;
            bool elapsedMonotone = true;
            int64_t lastBest = 0;
            bool bestMonotone = true;
            o.progress = [&](const MultiFarmProgress& p) {
                ++progressCount;
                if (p.fraction + 1e-9 < lastFraction) fractionMonotone = false;
                if (!(p.fraction >= 0.0 && p.fraction <= 1.0)) fractionInRange = false;
                if (p.elapsedMs + 1 < lastElapsed) elapsedMonotone = false;
                if (p.bestScore + 1 < lastBest) bestMonotone = false;
                lastFraction = p.fraction;
                lastElapsed = p.elapsedMs;
                lastBest = p.bestScore;
            };
            o.onBest = [&](const MultiFarmPlan&, int64_t) { ++bestNotifies; };
            const int64_t t0 = nowMsSteady();
            const MultiFarmResult r = planMultiFarm(o);
            const int64_t elapsed = nowMsSteady() - t0;
            char label[128];
            std::snprintf(label, sizeof(label), "budget %lldms: plan valid", static_cast<long long>(budgets[i]));
            check(plansWellFormed(r, 2, 1024, 128), label);
            std::snprintf(label, sizeof(label), "budget %lldms: elapsed <= 1.5x", static_cast<long long>(budgets[i]));
            // 小于 0.5s 的预算额外放宽 150ms：机器被其他进程抢占时，墙钟截止只能保证
            // 「批次边界」响应，操作系统调度延迟不计入算法可控范围（文档中说明）。
            const int64_t grace = budgets[i] <= 500 ? 150 : 0;
            check(elapsed <= budgets[i] * 3 / 2 + grace, label);
            std::snprintf(label, sizeof(label), "budget %lldms: not cancelled", static_cast<long long>(budgets[i]));
            check(!r.cancelled, label);
            check(progressCount > 0, "budget: progress callback fired");
            check(bestNotifies > 0, "budget: onBest callback fired");
            check(fractionMonotone, "budget: progress fraction monotone");
            check(fractionInRange, "budget: progress fraction in [0,1]");
            check(elapsedMonotone, "budget: progress elapsed monotone");
            check(bestMonotone, "budget: progress bestScore monotone");
            if (r.ok && !r.best.empty()) scores[i] = r.best.front().scoreScaled;
        }
        check(scores[0] > 0, "budget: 0.2s positive score");
        check(scores[1] >= scores[0], "budget: 2s score >= 0.2s score");
        check(scores[2] >= scores[1], "budget: 5s score >= 2s score");
        // 不限时在中等范围会收敛（8 格点阵全枚举）并提前完成，不空耗时间。
        MultiFarmOptions o = synthOptions(world, 1024, 128, 2, 0);
        const int64_t t0 = nowMsSteady();
        const MultiFarmResult r = planMultiFarm(o);
        const int64_t elapsed = nowMsSteady() - t0;
        check(r.ok && r.complete && !r.best.empty(), "unlimited medium: converges (complete)");
        check(elapsed < 30000, "unlimited medium: finishes reasonably fast");
    }

    // 2) 全图范围 + 小预算：必须快速返回合法结果（局部栅格/位置批内存有界）。
    {
        MultiFarmOptions o = synthOptions(world, 30000000, 128, 4, 300);
        const int64_t t0 = nowMsSteady();
        const MultiFarmResult r = planMultiFarm(o);
        const int64_t elapsed = nowMsSteady() - t0;
        check(plansWellFormed(r, 4, 30000000, 128), "full map small budget: plan valid");
        check(!r.cancelled, "full map small budget: not cancelled");
        check(elapsed <= 300 * 3 / 2 + 250, "full map small budget: elapsed <= 1.5x + 250ms");
        check(!r.complete, "full map small budget: not complete");
    }

    // 3) 取消路径：预先取消 / 运行中取消 都必须返回已知可行结果、cancelled=true。
    {
        MultiFarmOptions pre = synthOptions(world, 1024, 128, 2, 0);
        std::atomic<bool> cancel{ true };
        pre.cancel = &cancel;
        const MultiFarmResult r = planMultiFarm(pre);
        check(r.ok && !r.best.empty(), "pre-cancel: non-empty plan");
        check(r.cancelled, "pre-cancel: cancelled flag");
    }
    {
        MultiFarmOptions o = synthOptions(world, 1024, 128, 2, 0);
        std::atomic<bool> cancel{ false };
        o.cancel = &cancel;
        std::thread canceller([&cancel]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            cancel.store(true, std::memory_order_relaxed);
        });
        const int64_t t0 = nowMsSteady();
        const MultiFarmResult r = planMultiFarm(o);
        const int64_t elapsed = nowMsSteady() - t0;
        canceller.join();
        check(r.ok && !r.best.empty(), "mid-cancel: non-empty plan");
        check(r.cancelled, "mid-cancel: cancelled flag");
        check(elapsed < 5000, "mid-cancel: responsive");
    }
    {
        // 全图范围 + 运行中取消：位置批/栅格批次都要保证可取消。
        MultiFarmOptions o = synthOptions(world, 30000000, 128, 4, 0);
        std::atomic<bool> cancel{ false };
        o.cancel = &cancel;
        std::thread canceller([&cancel]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            cancel.store(true, std::memory_order_relaxed);
        });
        const int64_t t0 = nowMsSteady();
        const MultiFarmResult r = planMultiFarm(o);
        const int64_t elapsed = nowMsSteady() - t0;
        canceller.join();
        check(r.ok && !r.best.empty(), "full map mid-cancel: non-empty plan");
        check(r.cancelled, "full map mid-cancel: cancelled flag");
        check(elapsed < 5000, "full map mid-cancel: responsive");
    }

    // 4) 极小预算：不阻塞、不为空（初始可行解兜底）。
    {
        MultiFarmOptions o = synthOptions(world, 512, 128, 4, 1);
        const int64_t t0 = nowMsSteady();
        const MultiFarmResult r = planMultiFarm(o);
        const int64_t elapsed = nowMsSteady() - t0;
        check(plansWellFormed(r, 4, 512, 128), "1ms budget: non-empty valid plan");
        check(elapsed < 2000, "1ms budget: returns quickly");
    }

    // 5) 不限时：逐级加密到 8 格点阵全枚举 —— 并行/串行一致，且与精确档最优分一致。
    {
        MultiFarmOptions serial = synthOptions(world, 512, 128, 4, 0);
        serial.threads = 1;
        MultiFarmOptions parallel = serial;
        parallel.threads = 4;
        const MultiFarmResult rs = planMultiFarm(serial);
        const MultiFarmResult rp = planMultiFarm(parallel);
        check(rs.ok && rs.complete && !rs.best.empty(), "unlimited fast: serial complete");
        check(rp.ok && rp.complete && !rp.best.empty(), "unlimited fast: parallel complete");
        check(rs.best.front().scoreScaled > 0, "unlimited fast: positive score");
        check(samePlan(rs.best.front(), rp.best.front()), "unlimited fast: serial == parallel");
        check(plansWellFormed(rp, 4, 512, 128), "unlimited fast: plan valid");

        MultiFarmOptions exact = serial;
        exact.mode = MultiFarmSearchMode::Exhaustive;
        exact.threads = 0;
        const MultiFarmResult re = planMultiFarm(exact);
        check(re.ok && !re.best.empty(), "unlimited fast: exact reference plan");
        if (re.ok && rs.ok && !re.best.empty() && !rs.best.empty()) {
            check(rs.best.front().scoreScaled == re.best.front().scoreScaled,
                  "unlimited fast: score equals exhaustive on medium range");
        }
    }

    // 6) 数小时预算：可收敛范围（中等范围）不应空耗预算，应提前完成。
    {
        MultiFarmOptions o = synthOptions(world, 1024, 128, 2, 3LL * 3600 * 1000);
        const int64_t t0 = nowMsSteady();
        const MultiFarmResult r = planMultiFarm(o);
        const int64_t elapsed = nowMsSteady() - t0;
        check(r.ok && !r.best.empty(), "hour budget: non-empty plan");
        check(r.complete, "hour budget: converges before spending whole budget");
        check(elapsed < 30000, "hour budget: finishes fast on medium range");
    }

    // 7) 估计模型：三参数 = 小时级「质量档」；预算感知版本单调、受预算约束。
    {
        const int bigHalf = 30000000;
        const MultiFarmEstimate quality = estimateMultiFarmFastTime(bigHalf, 128, 4);
        check(quality.ok, "estimate: full map quality mode ok");
        check(quality.seconds >= 1800.0 && quality.seconds <= 3.0 * 3600.0,
              "estimate: full map quality mode is hour-scale");
        check(quality.smallSquareCount > 500000,
              "estimate: full map quality mode samples >> fixed 2400");
        check(quality.lowSeconds > 0.0 && quality.highSeconds > quality.seconds,
              "estimate: quality interval valid");

        const MultiFarmEstimate e200 = estimateMultiFarmFastTime(bigHalf, 128, 4, 200);
        const MultiFarmEstimate e5s = estimateMultiFarmFastTime(bigHalf, 128, 4, 5000);
        check(e200.ok && e5s.ok, "estimate: budget aware ok");
        check(e200.seconds <= 0.25, "estimate: 0.2s budget <= 0.25s");
        check(e5s.seconds <= 5.25, "estimate: 5s budget <= 5.25s");
        check(e200.smallSquareCount <= e5s.smallSquareCount,
              "estimate: samples monotone with budget");
        check(e5s.smallSquareCount < quality.smallSquareCount,
              "estimate: budget mode below quality mode");
        check(e200.smallSquareCount > 0, "estimate: budget mode positive samples");

        const MultiFarmEstimate medium = estimateMultiFarmFastTime(1024, 128, 2);
        check(medium.ok && medium.seconds > 0.0 && medium.seconds < 120.0,
              "estimate: medium range seconds sensible");

        // 老接口（精确档）不变。
        const MultiFarmEstimate legacy = estimateMultiFarmTime(512, 128, 4);
        check(legacy.ok && legacy.smallSquareCount == 9409, "estimate: exhaustive interface unchanged");
    }

    if (g_fail == 0) {
        std::printf("multi_farm_fast_tests: OK\n");
        return 0;
    }
    std::printf("multi_farm_fast_tests: %d failure(s)\n", g_fail);
    return 1;
}
