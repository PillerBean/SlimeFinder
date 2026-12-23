#pragma once

#include <cstdint>
#include <string>

namespace slime {

// Version-isolated .litematic / Minecraft profile. 1.13.2+ share the flat
// palette format; 1.12.2 uses the legacy v4/pre-flattening block names and
// Long metadata totals. Header version, SubVersion, and world minimum Y differ.
struct FarmProjectionProfile {
    std::string label;
    int dataVersion = 0;
    int formatVersion = 0;
    int formatSubVersion = -1; // -1 = omit SubVersion tag
    int baseY = 0;             // world Y of the bottom layer
};

// Supported: Java 1.12.2 .. 26.3.
// Java 1.11.2 and older have no Litematica mod; Bedrock has none either.
bool farmProjectionProfileForJavaVersion(const std::string& label, FarmProjectionProfile* out);
bool isFarmProjectionSupportedJavaVersion(const std::string& label);

// Farm architectures (only Overworld farm structure; no Nether collection).
enum class FarmArchitecture {
    RegularStackedPortals, // 堆门式
    CutPortals,            // 切门式
    SparseCheckerboard,    // 稀疏棋盘式
};

bool farmArchitectureFromId(const std::string& id, FarmArchitecture* out);
std::string farmArchitectureId(FarmArchitecture arch);
std::string farmArchitectureDisplayName(FarmArchitecture arch);
std::string farmArchitectureDisplayNameFromId(const std::string& id);
std::string farmFillDisplayName(const std::string& fillBlock);

// World position of the Litematica placement origin (local 0,0,0) required
// to place this projection. Positive-size schematics are placed from one
// corner, so this is the outer build-region's minimum X/Y/Z corner.
struct FarmProjectionPlacement {
    int x = 0;
    int y = -64;
    int z = 0;
};

struct FarmProjectionPreview {
    bool supported = false;
    std::string reasonCode; // unsupported_version | no_slime_chunks | invalid_afk
    FarmProjectionProfile profile;
    FarmArchitecture architecture = FarmArchitecture::RegularStackedPortals;
    int slimeChunks = 0;  // slime chunks intersecting the 128 circle
    int builtChunks = 0;  // chunks contributing at least one clipped platform cell
    int portalCount = 0;  // portal BLOCKS (not doors)
    int doorCount = 0;    // stacked: shortened doors; cut: door slots with portals
    int width = 0;
    int depth = 0;
    int height = 6;
    std::string portalAxis = "z";
    int afkY = 0; // AFK point Y used for the 3D spherical shell
    FarmProjectionPlacement placement;
    std::string fileName;
};

struct FarmProjectionStats {
    int slimeChunks = 0;
    int builtChunks = 0;
    int portalCount = 0;
    int doorCount = 0;
    int width = 0;
    int depth = 0;
    int height = 6;
    int totalBlocks = 0;
    int64_t fileBytes = 0;
    FarmProjectionPlacement placement;
    FarmProjectionProfile profile;
    FarmArchitecture architecture = FarmArchitecture::RegularStackedPortals;
};

// Annulus build rule (v3.18.1.11):
//   distance is measured between block centers and the AFK block center:
//   dx = blockX - afkBlockX, dz = blockZ - afkBlockZ;
//   build only 24 <= sqrt(dx^2 + dz^2) <= 128.
// All base fill / platforms are clipped to that annulus. Magma still wraps the
// clipped platform union (it may occupy the one-block rim just outside the
// annulus). Only inside selected slime chunks is platform obsidian built.
bool exportSlimeFarmProjection(int64_t worldSeed,
                               int afkBlockX,
                               int afkBlockZ,
                               int afkBlockY,
                               const std::string& javaVersion,
                               const std::string& architectureId,
                               const std::string& portalAxis,
                               const std::string& fillBlock,
                               const std::string& outPath,
                               FarmProjectionStats* stats,
                               std::string* err);

// Computes the placement origin (build-region min X/Z, profile.baseY). The
// annulus/fill/magma bounds do not depend on the selected architecture.
bool computeSlimeFarmProjectionPlacement(int64_t worldSeed,
                                         int afkBlockX,
                                         int afkBlockZ,
                                         const std::string& javaVersion,
                                         FarmProjectionPlacement* out,
                                         std::string* err);

// Lightweight preview used by the export UI (geometry counts only).
bool previewSlimeFarmProjection(int64_t worldSeed,
                                int afkBlockX,
                                int afkBlockZ,
                                int afkBlockY,
                                const std::string& javaVersion,
                                const std::string& architectureId,
                                const std::string& portalAxis,
                                FarmProjectionPreview* out,
                                std::string* err);

// Local generation timestamp yyyyMMdd-HHmmss for filenames.
std::string currentProjectionTimestamp();

// New naming format (Windows-safe fullwidth bar):
// 堆门式｜放置-264,-64,-152｜种子12345｜版本26.3｜替换为白色染色玻璃｜朝向Z｜20261223-224500.litematic
std::string slimeFarmProjectionFileName(const std::string& javaVersion,
                                        int64_t worldSeed,
                                        const std::string& architectureId,
                                        const std::string& portalAxis,
                                        int placementX,
                                        int placementY,
                                        int placementZ,
                                        const std::string& fillBlock,
                                        const std::string& timestamp);

} // namespace slime
