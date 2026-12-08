#include "core/HeightRefiner.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace slime {
namespace {
struct LocalBlock {
    int rx = 0;
    int rz = 0;
    double w = 1.0;
};

struct AreaAt {
    double area = 0.0;
    int64_t blocks = 0;
    int h = 0;
};
} // namespace

int afkBaseYForVersion(int javaVersionId, bool bedrock) noexcept
{
    // v3.5.8：洞穴更新前世界倒数第二层为 y=1；1.18+ 为 y=-63。
    // 基岩版当前按现代世界底部处理（与 AfkDialog 旧逻辑一致）。
    if (bedrock) return -63;
    for (const auto& v : javaVersionOptions()) {
        if (v.id != javaVersionId) continue;
        int major = 0, minor = 0;
        if (std::sscanf(v.label, "%d.%d", &major, &minor) == 2)
            return (major > 1 || (major == 1 && minor >= 18)) ? -63 : 1;
    }
    return -63;
}

HeightRefiner::HeightRefiner(Version version, int64_t seed, int javaVersionId,
                             Platform platform, bool useBiome, int biomeSampleY)
    : m_version(version), m_platform(platform), m_seed(seed), m_biomeSampleY(biomeSampleY)
{
    // v3.14.1：群系权重改为双平台默认；Bedrock 1.18+ 与 Java 同种子群系一致，
    // 旧版 Bedrock 由调用方传入 useBiome=false 回退纯方块数。
    m_useBiome = useBiome;
    m_valid = true;
    if (m_useBiome) m_valid = m_biome.init(javaVersionId, seed);
}

// v3.15.x（质量优化 Q2）：chunk 级高度近似面积（见头文件说明）。
double approximateHeightArea(int chunkX, int chunkZ, int innerRadius, int outerRadius,
                             const std::function<bool(int, int)>& isSlime,
                             const std::function<double(int, int)>& weightAt)
{
    if (!isSlime || !weightAt || innerRadius < 0 || outerRadius <= innerRadius) return 0.0;
    const int radiusChunks = (outerRadius + 15) / 16;
    const int bx = chunkX * 16 + 8;
    const int bz = chunkZ * 16 + 8;
    const int inner2 = innerRadius * innerRadius;
    const int outer2 = outerRadius * outerRadius;
    double diff[32] = {};
    for (int dz = -radiusChunks; dz <= radiusChunks; ++dz) {
        for (int dx = -radiusChunks; dx <= radiusChunks; ++dx) {
            const int cx = chunkX + dx, cz = chunkZ + dz;
            if (!isSlime(cx, cz)) continue;
            const double w = weightAt(bx + dx * 16, bz + dz * 16);
            if (w <= 0.0) continue;
            const int rho2 = dx * dx * 256 + dz * dz * 256;
            int lo2 = inner2 - rho2;
            if (lo2 < 0) lo2 = 0;
            const int hi2 = outer2 - rho2;
            if (hi2 < lo2) continue;
            int lo = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(lo2))));
            int hi = static_cast<int>(std::floor(std::sqrt(static_cast<double>(hi2))));
            if (lo < 0) lo = 0;
            if (hi > 24) hi = 24;   // H>24 由 H=24 支配
            if (lo > hi) continue;
            const double area = w * 256.0;
            diff[lo] += area;
            diff[hi + 1] -= area;
        }
    }
    double cur = 0.0, best = 0.0;
    for (int h = 0; h <= 24; ++h) {
        cur += diff[h];
        if (cur > best) best = cur;
    }
    return best;
}

HeightResult HeightRefiner::refine(int blockX, int blockZ, int innerRadius,
                                   int outerRadius, int neighborhoodRadius)
{
    HeightResult out;
    if (!m_valid || innerRadius < 0 || outerRadius <= innerRadius || neighborhoodRadius < 0)
        return out;

    const int rad = neighborhoodRadius;
    const int win = outerRadius + rad;
    const int baseX = blockX, baseZ = blockZ;
    // v3.16.x CPU：先把窗口内每个 chunk 判一次，块循环只查表。
    //   原实现对 257x257 个方块逐个调用 isSlimeChunk，同一 chunk 被重复判 ~256 次；
    //   Bedrock 版每点重建 MT19937，这里能省掉绝大部分判定开销。
    const auto floorDiv16 = [](int v) noexcept { return v >= 0 ? v / 16 : -((-v + 15) / 16); };
    const int chunkMinX = floorDiv16(baseX - win);
    const int chunkMaxX = floorDiv16(baseX + win);
    const int chunkMinZ = floorDiv16(baseZ - win);
    const int chunkMaxZ = floorDiv16(baseZ + win);
    const int chunkW = chunkMaxX - chunkMinX + 1;
    const int chunkH = chunkMaxZ - chunkMinZ + 1;
    std::vector<uint8_t> slimeChunks(static_cast<size_t>(chunkW) * static_cast<size_t>(chunkH), 0);
    for (int cz = chunkMinZ; cz <= chunkMaxZ; ++cz) {
        uint8_t* row = slimeChunks.data() + static_cast<size_t>(cz - chunkMinZ) * static_cast<size_t>(chunkW);
        for (int cx = chunkMinX; cx <= chunkMaxX; ++cx) {
            row[cx - chunkMinX] = SlimeEngine::isSlimeChunk(m_version, m_seed, cx, cz) ? 1u : 0u;
        }
    }
    // v3.16.x CPU：Biome 权重按 4×4 方块格批量生成；同一 4×4 格内
    // biomeAtY(...,4) 完全相同，原实现逐方块加锁查询是高度阶段的主要开销。
    const auto floorDiv4 = [](int v) noexcept { return v >= 0 ? v / 4 : -((-v + 3) / 4); };
    const int biomeCellMinX = floorDiv4(baseX - win);
    const int biomeCellMaxX = floorDiv4(baseX + win);
    const int biomeCellMinZ = floorDiv4(baseZ - win);
    const int biomeCellMaxZ = floorDiv4(baseZ + win);
    const int biomeCellW = biomeCellMaxX - biomeCellMinX + 1;
    const int biomeCellH = biomeCellMaxZ - biomeCellMinZ + 1;
    std::vector<int> biomeIds;
    bool biomeBatchOk = false;
    if (m_useBiome) {
        biomeBatchOk = m_biome.genAreaAtY(4, biomeCellMinX * 4, m_biomeSampleY, biomeCellMinZ * 4,
                                           biomeCellW, biomeCellH, biomeIds);
        if (!biomeBatchOk) biomeIds.clear();
    }
    std::vector<LocalBlock> blocks;
    blocks.reserve(static_cast<size_t>(win) * 2 * 32);
    for (int dz = -win; dz <= win; ++dz) {
        for (int dx = -win; dx <= win; ++dx) {
            const int wx = baseX + dx, wz = baseZ + dz;
            const int cx = floorDiv16(wx);
            const int cz = floorDiv16(wz);
            const uint8_t sv = slimeChunks[static_cast<size_t>(cz - chunkMinZ) * static_cast<size_t>(chunkW) +
                                           static_cast<size_t>(cx - chunkMinX)];
            if (!sv) continue;
            double w = 1.0;
            if (m_useBiome) {
                const int bix = floorDiv4(wx) - biomeCellMinX;
                const int biz = floorDiv4(wz) - biomeCellMinZ;
                const int id = (biomeBatchOk && bix >= 0 && biz >= 0 && bix < biomeCellW && biz < biomeCellH)
                                   ? biomeIds[static_cast<size_t>(biz) * biomeCellW + bix]
                                   : m_biome.biomeAtY(wx, m_biomeSampleY, wz, 4);
                w = spawnWeight(id, m_platform);
                if (w <= 0.0) continue;
            }
            blocks.push_back(LocalBlock{ dx, dz, w });
        }
    }

    auto eval = [&](int ox, int oz, int& outH) {
        double diff[32] = {};
        for (const auto& b : blocks) {
            const int rx = b.rx - ox, rz = b.rz - oz;
            const int rho2 = rx * rx + rz * rz;
            if (rho2 > outerRadius * outerRadius) continue;
            int lo2 = innerRadius * innerRadius - rho2;
            if (lo2 < 0) lo2 = 0;
            const int hi2 = outerRadius * outerRadius - rho2;
            if (hi2 < lo2) continue;
            int lo = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(lo2))));
            int hi = static_cast<int>(std::floor(std::sqrt(static_cast<double>(hi2))));
            if (lo < 0) lo = 0;
            if (hi > 24) hi = 24;
            if (lo <= hi) {
                diff[lo] += b.w;
                diff[hi + 1] -= b.w;
            }
        }
        double cur = 0.0, best = 0.0;
        int bh = 0;
        for (int h = 0; h <= 24; ++h) {
            cur += diff[h];
            if (cur > best) {
                best = cur;
                bh = h;
            }
        }
        outH = bh;
        return best;
    };

    int bestOx = 0, bestOz = 0, bestH = 0;
    double bestArea = -1.0;
    for (int oz = -rad; oz <= rad; oz += 4) {
        for (int ox = -rad; ox <= rad; ox += 4) {
            int h = 0;
            const double a = eval(ox, oz, h);
            if (a > bestArea) {
                bestArea = a;
                bestH = h;
                bestOx = ox;
                bestOz = oz;
            }
        }
    }
    for (int oz = std::max(-rad, bestOz - 4); oz <= std::min(rad, bestOz + 4); ++oz) {
        for (int ox = std::max(-rad, bestOx - 4); ox <= std::min(rad, bestOx + 4); ++ox) {
            int h = 0;
            const double a = eval(ox, oz, h);
            if (a > bestArea) {
                bestArea = a;
                bestH = h;
                bestOx = ox;
                bestOz = oz;
            }
        }
    }

    // Recompute the full H profile at the final center for the band/blocks.
    double diff[32] = {};
    int64_t count[32] = {};
    for (const auto& b : blocks) {
        const int rx = b.rx - bestOx, rz = b.rz - bestOz;
        const int rho2 = rx * rx + rz * rz;
        if (rho2 > outerRadius * outerRadius) continue;
        int lo2 = innerRadius * innerRadius - rho2;
        if (lo2 < 0) lo2 = 0;
        const int hi2 = outerRadius * outerRadius - rho2;
        if (hi2 < lo2) continue;
        int lo = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(lo2))));
        int hi = static_cast<int>(std::floor(std::sqrt(static_cast<double>(hi2))));
        if (lo < 0) lo = 0;
        if (hi > 24) hi = 24;
        if (lo <= hi) {
            diff[lo] += b.w;
            diff[hi + 1] -= b.w;
            count[lo]++;
            count[hi + 1]--;
        }
    }
    double cur = 0.0, finalBest = 0.0;
    int64_t curCount = 0, finalCount = 0;
    int finalH = 0;
    for (int h = 0; h <= 24; ++h) {
        cur += diff[h];
        curCount += count[h];
        if (cur > finalBest) {
            finalBest = cur;
            finalCount = curCount;
            finalH = h;
        }
    }
    int bandLo = finalH, bandHi = finalH;
    cur = 0.0;
    std::vector<double> prof(25, 0.0);
    for (int h = 0; h <= 24; ++h) {
        cur += diff[h];
        prof[h] = cur;
    }
    while (bandLo > 0 && std::abs(prof[bandLo - 1] - finalBest) <= 1e-9) --bandLo;
    while (bandHi < 24 && std::abs(prof[bandHi + 1] - finalBest) <= 1e-9) ++bandHi;

    out.valid = true;
    out.x = baseX + bestOx;
    out.z = baseZ + bestOz;
    out.bestHeight = finalH;
    out.bandLo = bandLo;
    out.bandHi = bandHi;
    out.effectiveArea = finalBest;
    out.coveredBlocks = finalCount;
    return out;
}

} // namespace slime
