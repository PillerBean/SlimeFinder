#pragma once

// v3.16.x - Bedrock layered slime farm model (Qt-free)
//
// v3.18.3 "棋盘多层式" (Bedrock 1.18+):
//   * platform floors -64,-60,...,-4 (16 layers), 4-block pitch (3 air blocks)
//   * each layer has single-block nether portals at floorY+1 in a full X-Z
//     checkerboard: world (x+z) even = portal, odd = spawnable platform
//   * capped at portal Y=-3 (<= Y0): in Bedrock, portal blocks above Y=0 can
//     randomly spawn zombified piglins, so the farm stops at the Y=0 boundary
//   * full layer area is the efficiency basis (the checkerboard changes the
//     portal layout, not the area accounting)
// <1.18: legacy layered model (floors 0..36, 10 layers, no checkerboard)
//   * the checkerboard architecture is not available before 1.18
//
// Both models:
//   * per-layer 3D biome allow mask + sulfur-cave weight competition
//   * active region = 24..R sphere/annulus AND simulated-chunk mask
//   * AFK point is recomputed from the final layered efficiency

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
    std::string architectureId;      // "checker_layered" (1.18+) / "classic_layered"
    std::string architectureName;    // 棋盘多层式 / 旧版多层式
    int layerPitch = 4;              // platform-to-platform distance in Y
    int lowestFloorY = 0;
    int highestFloorY = 0;
    int lowestPortalY = 0;
    int highestPortalY = 0;
};

class BedrockFarmAnalyzer {
public:
    static BedrockFarmVersion parseVersion(const std::string& label);

    // active chunk mask from simulation distance; player chunk around afk.
    static bool chunkSimulated(int playerChunkX, int playerChunkZ, int chunkX, int chunkZ,
                               int simDistance);

    // R_max for the current Bedrock simulation distance.
    static int spawnRadiusForSimDistance(int simDistance);

    // Checkerboard anchor: global world X/Z, (x+z) even = portal block.
    // The 1.18+ "棋盘多层式" places a portal at floorY+1 for every such column.
    static bool checkerPortalAt(int worldX, int worldZ);

    // 1.18+: -64,-60,...,-4 (16 floors; top portal Y=-3).
    // <1.18:   0, 4,...,36 (10 floors, legacy model).
    static std::vector<int> layerFloorYs(const BedrockFarmVersion& ver);

    static BedrockFarmResult analyze(const BedrockFarmOptions& opt, const BiomeMap& biome,
                                     const std::function<bool(int, int)>& isSlime);
};

} // namespace slime
