#pragma once

#include <cstdint>
#include <string>

namespace slime {

// Version-isolated .litematic / Minecraft profile. All supported versions are
// flattened (1.13.2+) and share the same palette format; only the header
// version, SubVersion presence, Metadata number types (Int for v5+) and the
// world's minimum Y differ.
struct FarmProjectionProfile {
    std::string label;
    int dataVersion = 0;
    int formatVersion = 0;
    int formatSubVersion = -1; // -1 = omit SubVersion tag
    int baseY = 0;             // world Y of the bottom layer
};

// Supported: Java 1.13.2 .. 26.3 (all app versions in that range).
// 1.12.2 and older need the legacy Litematica v4/unflattened format; Bedrock
// has no Litematica. Those return false and stay disabled in the UI.
bool farmProjectionProfileForJavaVersion(const std::string& label, FarmProjectionProfile* out);
bool isFarmProjectionSupportedJavaVersion(const std::string& label);

// World position of the Litematica placement origin (local 0,0,0) required
// to place this projection. Litematica places positive-size schematics from
// one corner, so this is the outer square's base corner, not the AFK point.
struct FarmProjectionPlacement {
    int x = 0;
    int y = -64;
    int z = 0;
};

struct FarmProjectionPreview {
    bool supported = false;
    std::string reasonCode; // unsupported_version | no_slime_chunks | invalid_afk
    FarmProjectionProfile profile;
    int selectedChunks = 0;
    int portalCount = 0;
    int width = 0;
    int depth = 0;
    int height = 6;
    FarmProjectionPlacement placement;
    std::string fileName;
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
    FarmProjectionProfile profile;
};

// Generates a native .litematic for the chosen Java version and the current
// "regular stacked portals" architecture.
//
// fillBlock: a namespaced block id, or "air" / "minecraft:air".
// The file is written to outPath; parent directories are not created here.
bool exportSlimeFarmProjection(int64_t worldSeed,
                               int afkBlockX,
                               int afkBlockZ,
                               const std::string& javaVersion,
                               const std::string& fillBlock,
                               const std::string& outPath,
                               FarmProjectionStats* stats,
                               std::string* err);

// Computes the placement origin (outer square base corner, Y = profile.baseY)
// for the same 128-radius selected chunks used by the exporter.
bool computeSlimeFarmProjectionPlacement(int64_t worldSeed,
                                         int afkBlockX,
                                         int afkBlockZ,
                                         const std::string& javaVersion,
                                         FarmProjectionPlacement* out,
                                         std::string* err);

// Lightweight preview used by the export UI (no block grid is built).
bool previewSlimeFarmProjection(int64_t worldSeed,
                                int afkBlockX,
                                int afkBlockZ,
                                const std::string& javaVersion,
                                FarmProjectionPreview* out,
                                std::string* err);

// Suggested ASCII file name without directory:
// SlimeFinder-<version>-<seed>-<placement.x>-<placement.y>-<placement.z>.litematic
std::string slimeFarmProjectionFileName(const std::string& javaVersion,
                                        int64_t worldSeed,
                                        int placementX,
                                        int placementY,
                                        int placementZ);

} // namespace slime
