#pragma once

#include <cstdint>
#include <string>

namespace slime {

// World position of the Litematica placement origin (local 0,0,0) required
// to place this projection. Litematica places positive-size schematics from
// one corner, so this is the outer square's base corner, not the AFK point.
struct FarmProjectionPlacement {
    int x = 0;
    int y = -64;
    int z = 0;
};

struct FarmProjectionStats {
    int selectedChunks = 0;
    int portalCount = 0;
    int width = 0;
    int depth = 0;
    int height = 6;
    int totalBlocks = 0;
    int64_t fileBytes = 0;
    FarmProjectionPlacement placement;
};

// Java 26.3 only. Generates a native Litematica v7.1 .litematic projection
// for the "regular stacked portals" farm architecture.
//
// fillBlock: a namespaced block id, or "air" / "minecraft:air".
// The file is written to outPath; parent directories are not created here.
bool exportSlimeFarmProjection26_3(int64_t worldSeed,
                                   int afkBlockX,
                                   int afkBlockZ,
                                   const std::string& fillBlock,
                                   const std::string& outPath,
                                   FarmProjectionStats* stats,
                                   std::string* err);

// Computes the placement origin (outer square base corner, Y = -64) for the
// same 128-radius selected chunks used by the exporter.
bool computeSlimeFarmProjectionPlacement26_3(int64_t worldSeed,
                                             int afkBlockX,
                                             int afkBlockZ,
                                             FarmProjectionPlacement* out,
                                             std::string* err);

// Suggested ASCII file name without directory:
// SlimeFinder-26.3-<seed>-<placement.x>-<placement.y>-<placement.z>.litematic
std::string slimeFarmProjectionFileName26_3(int64_t worldSeed,
                                            int placementX,
                                            int placementY,
                                            int placementZ);

} // namespace slime
