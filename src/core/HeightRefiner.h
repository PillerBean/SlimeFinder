#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "core/BiomeMap.h"
#include "core/SlimeEngine.h"
#include "core/SpawnWeights.h"

namespace slime {

// v3.15.x: height-aware final scoring for an AFK candidate.
// Platform is the bedrock bottom layer; H is measured above it.
struct HeightResult {
    bool valid = false;
    int x = 0;                 // refined block center
    int z = 0;
    int bestHeight = 0;        // 0..24
    int bandLo = 0;            // contiguous equal-height band
    int bandHi = 0;
    double effectiveArea = 0;  // biome-weighted blocks inside the 3D shell
    int64_t coveredBlocks = 0; // unweighted valid blocks
};

// v3.15.x: 建议挂机点的平台顶面绝对 Y（“基岩层”）：
//   Java 1.18+ / Bedrock = -63；Java 1.18 之前 = 1。
//   建议挂机绝对 Y = afkBaseYForVersion(...) + HeightResult::bestHeight。
//   挂机点对话框与主搜索结果列表共用同一函数，避免两处口径漂移。
int afkBaseYForVersion(int javaVersionId, bool bedrock) noexcept;

// v3.15.x（质量优化 Q2）：chunk 级高度近似面积 —— 对大量预筛种子做“快速高度评分”。
//   每个史莱姆区块按 256 格计，以区块中心到候选区块中心 (cx*16+8, cz*16+8) 的平面距离
//   判断是否落在三维球壳 [inner, outer] 内（H=0..24 取最大），与全图研究工具同口径
//   （相对块级精确值高估约 1%~2%，用于排序筛选足够）。返回加权面积。
double approximateHeightArea(int chunkX, int chunkZ, int innerRadius, int outerRadius,
                             const std::function<bool(int, int)>& isSlime,
                             const std::function<double(int, int)>& weightAt);

class HeightRefiner {
public:
    HeightRefiner(Version version, int64_t seed, int javaVersionId, Platform platform,
                  bool useBiome, int biomeSampleY = 39,
                  WorldGenOptions worldGen = WorldGenOptions{});
    bool valid() const noexcept { return m_valid; }

    // Searches the 16x16 block neighborhood (coarse step 4, fine step 1),
    // H=0..24, and returns the best center and equal-height band.
    HeightResult refine(int blockX, int blockZ, int innerRadius, int outerRadius,
                        int neighborhoodRadius = 16);

private:
    bool m_valid = false;
    bool m_useBiome = false;
    Version m_version = Version::Java;
    Platform m_platform = Platform::Java;
    int64_t m_seed = 0;
    int m_biomeSampleY = 39;
    WorldGenOptions m_worldGen;
    BiomeMap m_biome;
};

} // namespace slime
