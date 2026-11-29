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
    const int rad = std::max(0, std::atoi(argv[4]));
    const int step = std::max(1, std::atoi(argv[5]));
    const int inner = std::max(0, std::atoi(std::getenv("RING_INNER") ? std::getenv("RING_INNER") : "24"));
    const int outer = std::max(1, std::atoi(std::getenv("RING_OUTER") ? std::getenv("RING_OUTER") : "128"));
    const int fixedH = std::max(0, std::atoi(std::getenv("RING_H") ? std::getenv("RING_H") : "0"));
    // v3.15.x：社区口径对照用变体 —— chunkAny=1：只要区块内任一格落在环内，就把该区块
    //   全部史莱姆方块计入（chunk 级“整区块”口径）；chunkCenter=1：区块中心落在环内才计入。
    const bool chunkAny = std::getenv("RING_CHUNK_ANY") && std::string(std::getenv("RING_CHUNK_ANY")) == "1";
    const bool chunkCenter =
        std::getenv("RING_CHUNK_CENTER") && std::string(std::getenv("RING_CHUNK_CENTER")) == "1";
    const bool countOnly = std::getenv("RING_COUNT") && std::string(std::getenv("RING_COUNT")) == "1";
    const bool centerWeight =
        std::getenv("RING_CENTER_WEIGHT") && std::string(std::getenv("RING_CENTER_WEIGHT")) == "1";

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
            if (chunkAny || chunkCenter) {
                std::vector<std::pair<int, int>> qual;
                qual.reserve(64);
                for (const auto& b : blocks) {
                    const int rx = b.rx - ox, rz = b.rz - oz;
                    const int d2 = rx * rx + rz * rz + fixedH * fixedH;
                    bool in = false;
                    if (chunkCenter) {
                        // 区块中心（相对候选中心）的距离
                        const int wxA = baseX + b.rx, wzA = baseZ + b.rz;
                        const int ccx = (wxA >= 0 ? wxA / 16 : -((-wxA + 15) / 16)) * 16 + 8;
                        const int ccz = (wzA >= 0 ? wzA / 16 : -((-wzA + 15) / 16)) * 16 + 8;
                        const int crx = ccx - (baseX + ox), crz = ccz - (baseZ + oz);
                        in = (crx * crx + crz * crz + fixedH * fixedH) >= inner2 &&
                             (crx * crx + crz * crz + fixedH * fixedH) <= outer2;
                    } else {
                        in = d2 >= inner2 && d2 <= outer2;
                    }
                    if (!in) continue;
                    const int wxA = baseX + b.rx, wzA = baseZ + b.rz;
                    const int cx = wxA >= 0 ? wxA / 16 : -((-wxA + 15) / 16);
                    const int cz = wzA >= 0 ? wzA / 16 : -((-wzA + 15) / 16);
                    qual.emplace_back(cx, cz);
                }
                if (!qual.empty()) {
                    std::sort(qual.begin(), qual.end());
                    qual.erase(std::unique(qual.begin(), qual.end()), qual.end());
                    if (centerWeight) {
                        for (const auto& q : qual)
                            area += 256.0 * spawnWeight(biome.biomeAt(q.first * 16 + 8, q.second * 16 + 8),
                                                        Platform::Java);
                    } else {
                        for (const auto& b : blocks) {
                            const int wxA = baseX + b.rx, wzA = baseZ + b.rz;
                            const int cx = wxA >= 0 ? wxA / 16 : -((-wxA + 15) / 16);
                            const int cz = wzA >= 0 ? wzA / 16 : -((-wzA + 15) / 16);
                            if (std::binary_search(qual.begin(), qual.end(), std::make_pair(cx, cz)))
                                area += countOnly ? 1.0 : b.w;
                        }
                    }
                }
            } else {
                for (const auto& b : blocks) {
                    const int rx = b.rx - ox, rz = b.rz - oz;
                    const int d2 = rx * rx + rz * rz + fixedH * fixedH;
                    if (d2 < inner2 || d2 > outer2) continue;
                    area += countOnly ? 1.0 : b.w;
                }
            }
            hits.push_back(Hit{ area, ox, oz });
        }
    }
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.area > b.area; });
    std::printf("LOCAL_2D seed=%lld center=(%d,%d) radius=%d step=%d h=%d best=(%d,%d) area=%.6f\n",
                static_cast<long long>(seed), baseX, baseZ, rad, step, fixedH, baseX + hits.front().ox,
                baseZ + hits.front().oz, hits.front().area);
    const size_t top = std::min<size_t>(hits.size(), 5);
    for (size_t i = 0; i < top; ++i) {
        std::printf("RANK rank=%zu bx=%d bz=%d area=%.3f\n", i + 1, baseX + hits[i].ox,
                    baseZ + hits[i].oz, hits[i].area);
    }
    return 0;
}
