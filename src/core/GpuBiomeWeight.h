// GpuBiomeWeight.h - plain POD request for GPU biome weight-grid computation.
//
// Shared by SlimeEngine.h (GpuScan::chunkWeights), the GPU adapter/session and
// the multi-farm planners (no Qt / cubiomes / OpenCL types in this header).
#pragma once

#include <cstdint>

namespace slime {

// v3.19.x (strict-biome): request for a grid of chunk weights computed entirely
// on the GPU. Each output cell i = iz*w + ix corresponds to block coordinates
//   bx = originBlockX + ix*stepX, bz = originBlockZ + iz*stepZ, by = weightY
// and is evaluated like the CPU callback
//   BiomeMap::biomeAtY(bx, weightY, bz, scale) -> spawnWeight(id, platform)
// then quantised to the planner's 1e9 fixed-point scale with llround().
//
// Multi-farm uses scale=1, weightY=-63, originBlockX=cx0*16+8, stepX=16 (chunk
// centres), worldGenType 0/1/2 (default-or-amplified / large / single biome).
// The request is also usable for the ring's scale=4 weight grids.
struct ChunkWeightRequest {
    int javaVersionId = -1;   // BiomeMap::javaVersionOptions() id; must be Java 1.18+
    int64_t seed = 0;
    int worldGenType = 0;     // 0=DefaultOrAmplified, 1=LargeBiomes, 2=SingleBiome
    int singleBiomeId = 1;    // only used when worldGenType==2
    int weightY = -63;        // block Y passed to BiomeMap::biomeAtY
    int scale = 1;            // 1 or 4 (BiomeMap::biomeAtY scale)
    int originBlockX = 0;     // block coordinate of cell (0,0)
    int originBlockZ = 0;
    int w = 0;                // cells along X (x fastest)
    int h = 0;                // cells along Z
    int stepX = 16;           // block stride between cells
    int stepZ = 16;
    int weightPlatform = 0;   // 0=Java (spawnWeight Java table), 1=Bedrock (Bedrock table)
};

} // namespace slime
