#pragma once

#include <cstdint>
#include <string>

namespace slime {

struct FarmProjectionStats {
    int selectedChunks = 0;
    int portalCount = 0;
    int width = 0;
    int depth = 0;
    int height = 6;
    int totalBlocks = 0;
    int64_t fileBytes = 0;
};

// Java 26.3 only. Generates a native Litematica v7.1 .litematic projection
// for the "regular stacked portals" farm architecture.
//
// fillBlock: a namespaced block id, or "air" / "minecraft:air".
// The file is written to outPath; parent directories are not created here.
bool exportSlimeFarmProjection26_3(int64_t worldSeed,
                                   int afkBlockX,
                                   int afkBlockZ,
                                   int suggestedX,
                                   int suggestedY,
                                   int suggestedZ,
                                   const std::string& fillBlock,
                                   const std::string& outPath,
                                   FarmProjectionStats* stats,
                                   std::string* err);

// Suggested ASCII file name without directory:
// SlimeFinder-26.3-<seed>-<x>-<y>-<z>.litematic
std::string slimeFarmProjectionFileName26_3(int64_t worldSeed,
                                            int suggestedX,
                                            int suggestedY,
                                            int suggestedZ);

} // namespace slime
