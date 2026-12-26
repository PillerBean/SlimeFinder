// GpuBiome.h - host-side packing of cubiomes Java 1.18+ biome tables for the
// GPU weight-grid kernel.  Standalone from GpuSession (no OpenCL types here).
#pragma once

#include "core/GpuBiomeWeight.h"

#include <cstdint>
#include <string>
#include <vector>

namespace slimegpu {

// Flattened per-seed data understood by src/gpu/biome_kernel.cl.
// Everything is initialised from the real cubiomes generator (setupGenerator /
// applySeed); the GPU kernel only performs per-sample arithmetic.
struct BiomeGpuData {
    std::vector<uint8_t> perm;      // nOct * 260 (PerlinNoise.d[257] padded)
    std::vector<uint8_t> permH2;    // nOct
    std::vector<double> octData;    // nOct * 8: a,b,c,d2,t2,amp,lac,pad
    std::vector<int32_t> octStart;  // 12: [2*noise + 0/1]
    std::vector<int32_t> octCount;  // 12
    std::vector<double> noiseAmp;   // 6
    std::vector<float> splLoc;      // spline nodes * 12
    std::vector<float> splDer;      // spline nodes * 12
    std::vector<int32_t> splMeta;   // spline nodes * 14: len, typ, val[12]
    int splRoot = -1;
    std::vector<uint32_t> btSteps;  // 8 (zero padded)
    std::vector<int32_t> btParam;
    std::vector<uint64_t> btNodes;
    int btLen = 0;
    int btOrder = 0;
    int btPlus1 = 0;
    uint64_t voronoiSha = 0;
    std::vector<int64_t> weightLut; // 256: llround(spawnWeight(id, platform) * 1e9)
    int singleBiomeId = -1;         // >= 0: worldGenType==SingleBiome, no tables needed
};

// Builds (or validates) the GPU tables for a ChunkWeightRequest. Handles Java
// 1.18+ only (multi-noise); Default/Amplified + LargeBiomes + SingleBiome.
// Returns false with a human-readable error on invalid input / unsupported version.
bool buildBiomeGpuData(const slime::ChunkWeightRequest& req, BiomeGpuData& out,
                       std::string* err);

} // namespace slimegpu
