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
    int doorCount = 0;    // stacked: shortened doors; cut: merged touching portal strips
    int portalGroups = 0; // 4-connected portal groups (no block movement)
    int fallbackCount = 0; // boundary-only coverage repair portal blocks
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
    int portalGroups = 0;
    int fallbackCount = 0;
    int width = 0;
    int depth = 0;
    int height = 6;
    int totalBlocks = 0;
    int64_t fileBytes = 0;
    FarmProjectionPlacement placement;
    FarmProjectionProfile profile;
    FarmArchitecture architecture = FarmArchitecture::RegularStackedPortals;
};

// Projection build rule (v3.18.2.1 local):
//   MiniHUD / vanilla spawn sphere: test point = block TOP CENTRE
//   (x+0.5, floorY+1, z+0.5), sphere centre = AFK feet (integer AFK coords).
//   Inner "Can Spawn Sphere": radius 24, margin 0, inside (<=24) excluded.
//   Outer MiniHUD "Despawn Sphere": radius 128 + margin 1.5, with horizontal
//   delta clamped to +/-1.5 before the distance test.
//   Platform / fill stay inside that boundary. Outside it only magma and a small
//   number of fallback portal blocks are allowed; stacked door frames/carpet are
//   kept inside. Every platform cell is covered by a portal in its 3x3 area;
//   only shell-boundary uncovered cells get fallback portals.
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

// Compact naming format (~40-47 display columns):
// 堆门式Z_12345_-268,-64,-156_26.3.litematic
// Material, generation time and full details live in Metadata/Description.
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
