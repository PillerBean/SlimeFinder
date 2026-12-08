// Exact block-level planner microbenchmark (round speed comparison).
#include "core/AfkPlanner.h"
#include "core/SlimeEngine.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
using namespace slime;
using Clock = std::chrono::steady_clock;
int main()
{
    AfkPlanOptions o;
    o.area = Rect{ -64, 63, -64, 63 };
    o.radius = 128;
    o.innerRadius = 24;
    o.topN = 8;
    o.minSeparation = 24;
    o.coarseStep = 4;
    o.maxWindowBlocks = 2048;
    o.scanStride = 1;
    double best = 1e30;
    std::vector<AfkCandidate> res;
    for (int rep = 0; rep < 3; ++rep) {
        const auto t0 = Clock::now();
        res = AfkPlanner::planForSeed(o, Version::Java, 42);
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        best = (std::min)(best, ms);
        std::printf("rep=%d ms=%.1f candidates=%zu\n", rep, ms, res.size());
    }
    long long sum = 0;
    for (const auto& c : res) sum += static_cast<long long>(c.x) * 1315423911LL + c.z + c.coveredBlocks;
    std::printf("BEST ms=%.1f candidates=%zu checksum=%lld\n", best, res.size(), sum);
    return 0;
}
