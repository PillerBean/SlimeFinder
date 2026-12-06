#pragma once

// v3.16.x - Bedrock layered slime farm model (Qt-free)
//
// Fixed farm footprint + full Y<40 stacked layers:
//   * 4-block pitch (3 air blocks per layer)
//   * 1.18+ : floors -64..36 -> 26 layers
//   * <1.18: floors   0..36 -> 10 layers
//   * per-layer 3D biome allow mask + sulfur-cave weight competition
//   * active region = 24..R sphere/annulus AND simulated-chunk mask
//   * returns the AFK point maximizing average active area over all layers

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/BiomeMap.h"
#include "core/SlimeEngine.h"

namespace slime {

struct BedrockFarmVersion {
    bool valid = false;
    bool hasNegativeY = false;       // 1.18+
    bool hasSulfurCube = false;      // formal Bedrock >= 26.30
    bool threeDimensionalBiomes = false;
};

struct BedrockFarmOptions {
    int centerX = 0;                 // fixed farm center (block coords)
    int centerZ = 0;
    int innerRadius = 24;
    int outerRadius = 128;
    int simDistance = 8;             // Bedrock simulation distance (4..12)
    int biomeVersionId = 0;          // BiomeMap version id (Java parity for 1.18+)
    int64_t seed = 0;
    std::string versionLabel;        // Bedrock query label (e.g. "26.60")
};

struct BedrockFarmResult {
    bool valid = false;
    int afkX = 0;
    int afkY = 0;
    int afkZ = 0;
    int layers = 0;
    int validLayers = 0;
    int activeLayers = 0;
    int sulfurLayers = 0;
    double averageEfficiency = 0.0;  // active weighted area / all layers
    double totalEfficiency = 0.0;    // active weighted area summed over layers
};

class BedrockFarmAnalyzer {
public:
    static BedrockFarmVersion parseVersion(const std::string& label);

    // active chunk mask from simulation distance; player chunk around afk.
    static bool chunkSimulated(int playerChunkX, int playerChunkZ, int chunkX, int chunkZ,
                               int simDistance);

    // R_max for the current Bedrock simulation distance.
    static int spawnRadiusForSimDistance(int simDistance);

    static BedrockFarmResult analyze(const BedrockFarmOptions& opt, const BiomeMap& biome,
                                     const std::function<bool(int, int)>& isSlime);
};

} // namespace slime
