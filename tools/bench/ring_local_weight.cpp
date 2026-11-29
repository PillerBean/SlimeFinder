// Fixed-height 2D annulus weighted coverage local search (community metric).
// Usage: ring_local_weight <seed> <blockX> <blockZ> <radiusBlocks> <step>
//   env RING_INNER / RING_OUTER override 24 / 128.
// For each candidate center in a +/-radius window, sums biome-weighted slime blocks
// whose horizontal distance is inside the annulus [inner, outer] at fixed height (H=0).
#include "core/BiomeMap.h"
#include "core/SlimeEngine.h"
#include "core/SpawnWeights.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace slime;

int main(int argc, char** argv)
{
    if (argc < 6) {
        std::fprintf(stderr, "usage: %s <seed> <blockX> <blockZ> <radiusBlocks> <step>\n", argv[0]);
        return 2;
    }
    const int64_t seed = std::strtoll(argv[1], nullptr, 10);
    const int baseX = std::atoi(argv[2]);
    const int baseZ = std::atoi(argv[3]);
    const int rad = std::max(1, std::atoi(argv[4]));
    const int step = std::max(1, std::atoi(argv[5]));
    const int inner = std::max(0, std::atoi(std::getenv("RING_INNER") ? std::getenv("RING_INNER") : "24"));
    const int outer = std::max(1, std::atoi(std::getenv("RING_OUTER") ? std::getenv("RING_OUTER") : "128"));

    BiomeMap biome;
    if (!biome.init(defaultJavaVersionId(), seed)) {
        std::fprintf(stderr, "biome init failed\n");
        return 1;
    }
    const int win = outer + rad;
    struct B { int rx, rz; double w; };
    std::vector<B> blocks;
    blocks.reserve(static_cast<size_t>(win) * 2 * 64);
    for (int dz = -win; dz <= win; ++dz) {
        for (int dx = -win; dx <= win; ++dx) {
            const int wx = baseX + dx, wz = baseZ + dz;
            const int cx = wx >= 0 ? wx / 16 : -((-wx + 15) / 16);
            const int cz = wz >= 0 ? wz / 16 : -((-wz + 15) / 16);
            if (!SlimeEngine::isSlimeChunk(Version::Java, seed, cx, cz)) continue;
            const double w = spawnWeight(biome.biomeAt(wx, wz), Platform::Java);
            if (w <= 0.0) continue;
            blocks.push_back(B{ dx, dz, w });
        }
    }
    std::fprintf(stderr, "slime blocks=%zu win=%d inner=%d outer=%d\n", blocks.size(), win, inner, outer);

    const int inner2 = inner * inner;
    const int outer2 = outer * outer;
    struct Hit { double area; int ox, oz; };
    std::vector<Hit> hits;
    hits.reserve(static_cast<size_t>((2 * rad / step + 1) * (2 * rad / step + 1)));
    for (int oz = -rad; oz <= rad; oz += step) {
        for (int ox = -rad; ox <= rad; ox += step) {
            double area = 0.0;
            for (const auto& b : blocks) {
                const int rx = b.rx - ox, rz = b.rz - oz;
                const int rho2 = rx * rx + rz * rz;
                if (rho2 < inner2 || rho2 > outer2) continue;
                area += b.w;
            }
            hits.push_back(Hit{ area, ox, oz });
        }
    }
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.area > b.area; });
    std::printf("LOCAL_2D seed=%lld center=(%d,%d) radius=%d step=%d best=(%d,%d) area=%.3f\n",
                static_cast<long long>(seed), baseX, baseZ, rad, step, baseX + hits.front().ox,
                baseZ + hits.front().oz, hits.front().area);
    const size_t top = std::min<size_t>(hits.size(), 5);
    for (size_t i = 0; i < top; ++i) {
        std::printf("RANK rank=%zu bx=%d bz=%d area=%.3f\n", i + 1, baseX + hits[i].ox,
                    baseZ + hits[i].oz, hits[i].area);
    }
    return 0;
}
