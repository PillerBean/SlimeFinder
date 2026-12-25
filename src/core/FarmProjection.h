#pragma once

#include <cstdint>
#include <string>

#include "core/BiomeMap.h" // WorldGenOptions (metadata only; geometry is world-type independent)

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
    int doorCount = 0;    // stacked: complete framed doors; cut: merged touching portal strips
    int portalGroups = 0; // 4-connected portal groups (no block movement)
    int fallbackCount = 0; // cut/checker boundary-only repair portals (stacked = 0)
    int fallbackBlocks = 0; // new portal blocks added by fallback patches
    bool piglinTrapSupported = false; // both turtle eggs (1.13+) and wither roses (1.14+) exist
    int piglinTraps = 0;       // 1x1 column trap sites (netherrack + rose + turtle egg)
    int piglinTrapRoses = 0;   // 1 per trap (F+1)
    int piglinTrapEggs = 0;    // 1 per trap
    int piglinTrapCoveredCells = 0; // spawn-platform cells within 23 horizontal blocks of an egg
    int piglinTrapTargetCells = 0;  // total spawn-platform cells targeted for attraction
    int usableSpawnBlocks = 0; // platform cells passing 24-point + 2.08^3 collision test
    double usableSpawnPercent = 0.0;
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
    int fallbackBlocks = 0;
    bool piglinTrapSupported = false;
    int piglinTraps = 0;
    int piglinTrapRoses = 0;
    int piglinTrapEggs = 0;
    int piglinTrapCoveredCells = 0;
    int piglinTrapTargetCells = 0;
    int usableSpawnBlocks = 0;
    double usableSpawnPercent = 0.0;
    int width = 0;
    int depth = 0;
    int height = 6;
    int totalBlocks = 0;
    int64_t fileBytes = 0;
    FarmProjectionPlacement placement;
    FarmProjectionProfile profile;
    FarmArchitecture architecture = FarmArchitecture::RegularStackedPortals;
};

// Projection build rule (v3.18.3.0 local, round 7):
//   Test point = floor block TOP CENTRE (x+0.5, floorY+1, z+0.5).
//   Centre = AFK block centre in X/Z (afk+0.5) and player feet Y (afkY), so
//   dx = gx-afkX, dy = floorY+1-afkY, dz = gz-afkZ.
//   Hard game shell: 24^2 < d2 <= 128^2 (24 excluded, 128 included).
//   Platform / fill / stacked door frames stay strictly inside the hard shell.
//   Platform: selected slime chunks strictly inside the 24<r<=128 annulus.
//   Inside 24 is fill/magma only (no obsidian, no air). 24 still only limits
//   usable spawn endpoints (24<r<=128 + 2.08^3 AABB). Outer walk apron is
//   the 128-sphere cross-section radius + fixed 8 blocks (H dependent).
//   Only the actual spawn platform gets an 8-neighbour 1-block magma ring;
//   overhanging door frames/bottoms do NOT get an extra second layer. Every portal
//   column must stand on obsidian or magma (glass-backed portals are removed;
//   magma-backed portals, including beyond 128, are kept). Stacked/cut portal
//   length is 15: stacked doors share end frames, cut strips are denser.
//   Only the spawn-platform obsidian is clipped to 24..128; door frames are
//   NOT cropped and may overrun the platform (within the bm+/-4 door envelope).
//   Portal structures may exceed the hard shell by at most 4 cells. Air fill
//   is removed.
//   Stacked uses complete framed doors only (NO single-block portal fallback);
//   boundary platform that cannot fit a framed door is trimmed.
//   Cut/checker main pattern is platform-only; fallback portals cover only
//   shell-boundary uncovered platform cells. Every built platform cell is in a
//   portal's 3x3 area. Cut merges already-touching portal strips without moving
//   any block; a merged group bbox stays <=21.
//   Round 12 (Java 1.14.4+ only; turtle egg 1.13+, wither rose 1.14+):
//   3x3 piglin traps, footprint wholly in non-slime chunks on plain fill:
//   F+1 = 8-neighbour wither-rose ring with centre air; F+2 = centre turtle
//   egg (eggs=1,hatch=0) with F+3/F+4 air above. Sites are greedily placed
//   for full 47x7x47 lure coverage of every spawn-platform cell; no footprint
//   overlap, no platform/portal/magma changes. 1.13.2/1.12.2 get no trap.
//   Fill preset also supports minecraft:bedrock. Java 1.14.4+ trap blocks add
//   9 non-air blocks per site (8 roses + 1 egg) on otherwise-air layers.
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
                               std::string* err,
                               WorldGenOptions worldGen = WorldGenOptions{});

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

// Local generation timestamp yyyyMMdd-HHmmss (preview/API compatibility; filenames no longer use it).
std::string currentProjectionTimestamp();

// Decimal placement name: x_y_z.litematic (e.g. -135_-64_-135.litematic).
// Metadata.Name = x,y,z (readable placement label), Metadata.Author = compact
// "s<seed> <arch> <version>", Metadata.Description = all details.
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
