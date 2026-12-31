#include "core/FarmProjection.h"
#include "core/SlimeEngine.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace slime {
namespace {

constexpr int kAfkRadius = 128;
constexpr int kPortalHeight = 3;
constexpr int kLayers = 6; // F .. F+5
// Turtle eggs exist since 1.13 (Update Aquatic), wither roses since 1.14
// (Village & Pillage), so the piglin trap needs BOTH: first supported profile
// is 1.14.4 (DataVersion 1976). 1.12.2 and 1.13.2 exports get no trap blocks.
constexpr int kFirstPiglinTrapDataVersion = 1976;

constexpr int kPaletteAir = 0;

int floorDiv(int a, int b)
{
    int q = a / b;
    int r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) --q;
    return q;
}

bool chunkTouchesCircle(int cx, int cz, double px, double pz, int radius)
{
    const double minX = static_cast<double>(cx) * 16.0;
    const double maxX = minX + 16.0;
    const double minZ = static_cast<double>(cz) * 16.0;
    const double maxZ = minZ + 16.0;
    const double dx = px < minX ? minX - px : (px > maxX ? px - maxX : 0.0);
    const double dz = pz < minZ ? minZ - pz : (pz > maxZ ? pz - maxZ : 0.0);
    return dx * dx + dz * dz <= static_cast<double>(radius) * radius + 1e-9;
}

// ------------------------------------------------------------------ gzip
// Minimal gzip writer using stored DEFLATE blocks. This is a valid gzip
// stream and is what Litematica expects (gzip-compressed NBT), without
// adding a new compression dependency to the core library.
uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t n)
{
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i)
        c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

void appendLe16(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void appendLe32(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void appendGzipStored(std::vector<uint8_t>& out, const std::vector<uint8_t>& raw)
{
    out.insert(out.end(), {0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00,
                           0x00, 0xff});
    size_t off = 0;
    while (off < raw.size() || off == 0) {
        size_t n = std::min<size_t>(65535, raw.size() - off);
        const bool finalBlock = (off + n == raw.size());
        out.push_back(finalBlock ? 0x01 : 0x00);
        appendLe16(out, static_cast<uint16_t>(n));
        appendLe16(out, static_cast<uint16_t>(~n & 0xFFFFu));
        out.insert(out.end(), raw.begin() + static_cast<long>(off),
                   raw.begin() + static_cast<long>(off + n));
        off += n;
        if (n == 0) break;
    }
    appendLe32(out, crc32Update(0, raw.data(), raw.size()));
    appendLe32(out, static_cast<uint32_t>(raw.size()));
}

// ------------------------------------------------------------------ NBT
void appendBe16(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void appendBe32(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void appendBe64(std::vector<uint8_t>& out, uint64_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 56) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 48) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 40) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 32) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void nbtStr(std::vector<uint8_t>& out, const std::string& s)
{
    appendBe16(out, static_cast<uint16_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}

void nbtTag(std::vector<uint8_t>& out, uint8_t type, const char* name,
            const std::vector<uint8_t>& payload)
{
    out.push_back(type);
    nbtStr(out, name);
    out.insert(out.end(), payload.begin(), payload.end());
}

std::vector<uint8_t> i32Payload(int32_t v)
{
    std::vector<uint8_t> p;
    appendBe32(p, static_cast<uint32_t>(v));
    return p;
}

std::vector<uint8_t> i32Triple(int32_t a, int32_t b, int32_t c)
{
    std::vector<uint8_t> body;
    nbtTag(body, 3, "x", i32Payload(a));
    nbtTag(body, 3, "y", i32Payload(b));
    nbtTag(body, 3, "z", i32Payload(c));
    body.push_back(0);
    return body;
}

std::vector<uint8_t> emptyCompound()
{
    return {0};
}

std::vector<uint8_t> emptyList()
{
    std::vector<uint8_t> p;
    p.push_back(10); // TAG_Compound element type
    appendBe32(p, 0);
    return p;
}

struct PaletteEntry {
    std::string name;
    std::vector<std::pair<std::string, std::string>> props;
};

std::vector<uint8_t> paletteEntryPayload(const PaletteEntry& e)
{
    std::vector<uint8_t> body;
    std::vector<uint8_t> np;
    nbtStr(np, e.name);
    nbtTag(body, 8, "Name", np);
    if (!e.props.empty()) {
        std::vector<uint8_t> pbody;
        for (const auto& kv : e.props) {
            std::vector<uint8_t> vv;
            nbtStr(vv, kv.second);
            nbtTag(pbody, 8, kv.first.c_str(), vv);
        }
        pbody.push_back(0);
        nbtTag(body, 10, "Properties", pbody);
    }
    body.push_back(0);
    return body;
}

// Legacy 1.12.2 block-state translation (pre-flattening IDs/properties).
PaletteEntry legacy112Entry(const std::string& block)
{
    static const char* kColors[] = {
        "white", "orange", "magenta", "light_blue", "yellow", "lime", "pink",
        "gray", "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"
    };
    std::string name = block;
    if (name.rfind("minecraft:", 0) == 0) name = name.substr(10);
    for (const char* color : kColors) {
        const std::string prefix = std::string(color) + "_";
        if (name.rfind(prefix, 0) != 0) continue;
        const std::string suffix = name.substr(prefix.size());
        std::string legacy;
        if (suffix == "stained_glass") legacy = "minecraft:stained_glass";
        else if (suffix == "wool") legacy = "minecraft:wool";
        else if (suffix == "concrete") legacy = "minecraft:concrete";
        else if (suffix == "carpet") legacy = "minecraft:carpet";
        else if (suffix == "terracotta") legacy = "minecraft:stained_hardened_clay";
        else if (suffix == "hardened_clay") legacy = "minecraft:stained_hardened_clay";
        if (!legacy.empty()) return {legacy, {{"color", color}}};
    }
    if (name == "terracotta") return {"minecraft:hardened_clay", {}};
    if (name == "grass_block") return {"minecraft:grass", {}};
    if (name == "magma_block") return {"minecraft:magma", {}};
    if (name == "nether_portal") return {"minecraft:portal", {}};
    if (name == "white_carpet") return {"minecraft:carpet", {{"color", "white"}}};
    if (name == "white_stained_glass") return {"minecraft:stained_glass", {{"color", "white"}}};
    return {"minecraft:" + name, {}};
}

std::vector<uint8_t> i64Payload(int64_t v)
{
    std::vector<uint8_t> p;
    appendBe64(p, static_cast<uint64_t>(v));
    return p;
}

bool writeProjectionFile(const std::string& outPath,
                         const std::vector<PaletteEntry>& palette,
                         std::vector<uint8_t>& states,
                         int width, int depth,
                         int totalBlocks,
                         int slimeChunks, int builtChunks, int portalCount, int doorCount,
                         int fallbackCount, int fallbackBlocks, int portalGroups,
                         bool piglinTrapSupported, int piglinTraps, int piglinTrapRoses,
                         int piglinTrapEggs, int piglinTrapCoveredCells,
                         int piglinTrapTargetCells,
                         int usableSpawnBlocks, double usableSpawnPercent,
                         int64_t seed, int afkX, int afkY, int afkZ,
                         int placementX, int placementY, int placementZ,
                         const FarmProjectionProfile& profile,
                         const std::string& architecture,
                         const std::string& portalAxis,
                         const std::string& fillBlock,
                         const WorldGenOptions& worldGen,
                         int64_t fileBytesOut,
                         std::string* err)
{
    const bool legacy112 = (profile.formatVersion <= 4);
    const int volume = width * depth * kLayers;
    int bits = 1;
    while ((1 << bits) < static_cast<int>(palette.size())) ++bits;
    const int nLongs = (volume * bits + 63) / 64;
    std::vector<uint64_t> longs(static_cast<size_t>(nLongs), 0);
    for (int i = 0; i < volume; ++i) {
        const uint64_t v = states[static_cast<size_t>(i)];
        const int bit = i * bits;
        const int w = bit >> 6;
        const int sh = bit & 63;
        longs[static_cast<size_t>(w)] |= v << sh;
        if (sh + bits > 64)
            longs[static_cast<size_t>(w + 1)] |= v >> (64 - sh);
    }

    std::vector<uint8_t> root;
    nbtTag(root, 3, "MinecraftDataVersion", i32Payload(profile.dataVersion));
    nbtTag(root, 3, "Version", i32Payload(profile.formatVersion));
    if (profile.formatSubVersion >= 0)
        nbtTag(root, 3, "SubVersion", i32Payload(profile.formatSubVersion));

    const int64_t nowMs = static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    // Metadata.Name is the compact human-readable placement label shown in
    // Litematica's info panel. It is intentionally decoupled from the shorter
    // on-disk filename (`x_y_z.litematic`); full details stay in Description.
    const std::string name = std::to_string(placementX) + "," + std::to_string(placementY) +
                             "," + std::to_string(placementZ);
    std::string desc = "SlimeFinder Java " + profile.label + " farm projection";
    desc += "; seed=" + std::to_string(seed);
    desc += "; afk=" + std::to_string(afkX) + "," + std::to_string(afkY) + "," + std::to_string(afkZ);
    desc += "; placement=" + std::to_string(placementX) + "," + std::to_string(placementY) + "," + std::to_string(placementZ);
    desc += "; fill=" + fillBlock;
    desc += "; worldgen=" + std::string(worldGenTypeId(worldGen.type));
    if (worldGen.type == WorldGenType::SingleBiome)
        desc += "; singleBiome=" + std::string(BiomeMap::nameFor(worldGen.singleBiomeId));
    desc += "; sphere=minihud-topcentre-feet";
    desc += "; afkCenter=blockXZ+feetY";
    desc += "; inner=24(usableOpen)";
    desc += "; outer=128(inclusive)";
    desc += "; walkApronOuter=8(sphereCrossSection+8)";
    desc += "; inner24=fillOrMagma(noAir)";
    desc += "; platformMask=slimeChunks&24<r<=128(excludesInner24)";
    desc += "; magmaSurround=platformRing";
    desc += "; portalSupport=obsidianOrMagma";
    desc += "; outerRim=fill(all)";
    desc += "; slimeChunks=" + std::to_string(slimeChunks);
    desc += "; builtChunks=" + std::to_string(builtChunks);
    desc += "; portalBlocks=" + std::to_string(portalCount);
    desc += "; doors=" + std::to_string(doorCount);
    desc += "; fallbackPortals=" + std::to_string(fallbackCount);
    desc += "; fallbackBlocks=" + std::to_string(fallbackBlocks);
    desc += "; portalGroups=" + std::to_string(portalGroups);
    desc += "; piglinTrapSupport=" +
            std::string(piglinTrapSupported ? "java1.14+" : "requiresJava1.14+");
    desc += "; piglinTraps=" + std::to_string(piglinTraps);
    if (piglinTrapSupported) {
        desc += "; piglinTrapRoses=" + std::to_string(piglinTrapRoses);
        desc += "; piglinTrapEggs=" + std::to_string(piglinTrapEggs);
        desc += "; piglinTrapNetherrack=" + std::to_string(piglinTraps);
        desc += "; piglinTrapCovered=" + std::to_string(piglinTrapCoveredCells) +
                "/" + std::to_string(piglinTrapTargetCells);
        desc += "; piglinTrapShape=1x1Column(netherrack@F,rose@F+1,egg@F+2)";
        desc += "; piglinTrapTerritory=nonSlimeChunksOnly";
        desc += "; piglinTrapAttract=23h/3v(47x7x47)";
    }
    desc += "; usableSpawnBlocks=" + std::to_string(usableSpawnBlocks);
    {
        char ubuf[32];
        std::snprintf(ubuf, sizeof(ubuf), "%.2f", usableSpawnPercent);
        desc += "; usableSpawnPercent=" + std::string(ubuf);
    }
    desc += "; spawnCheck=attempt>24+2.08^3(1.20.5+)";
    desc += "; arch=" + architecture;
    desc += "; portalAxis=" + portalAxis;
    if (architecture == "regular_stacked" || architecture == "cut")
        desc += "; portalLength=15";
    desc += legacy112 ? "; legacy=pre-flattening" : "";
    desc += "; localY0=" + std::to_string(profile.baseY);
    desc += "; dataVersion=" + std::to_string(profile.dataVersion);
    desc += "; format=" + std::to_string(profile.formatVersion) +
            (profile.formatSubVersion >= 0 ? "." + std::to_string(profile.formatSubVersion) : std::string());

    std::vector<uint8_t> meta;
    {
        std::vector<uint8_t> np; nbtStr(np, name); nbtTag(meta, 8, "Name", np);
        // Litematica draws "Schematic by: " + Author on a single ~170 px line.
        // Keep the in-game author summary short enough to fit; full attribution
        // and every detail remain in Description.
        const std::string archShort = (architecture == "regular_stacked") ? "堆"
                                    : (architecture == "cut") ? "切" : "棋";
        const std::string author = "s" + std::to_string(seed) + " " + archShort + " " + profile.label;
        std::vector<uint8_t> ap; nbtStr(ap, author); nbtTag(meta, 8, "Author", ap);
        std::vector<uint8_t> dp; nbtStr(dp, desc); nbtTag(meta, 8, "Description", dp);
        nbtTag(meta, 3, "RegionCount", i32Payload(1));
        if (profile.formatVersion <= 4) {
            nbtTag(meta, 4, "TotalVolume", i64Payload(volume));
            nbtTag(meta, 4, "TotalBlocks", i64Payload(totalBlocks));
        } else {
            nbtTag(meta, 3, "TotalVolume", i32Payload(volume));
            nbtTag(meta, 3, "TotalBlocks", i32Payload(totalBlocks));
        }
        nbtTag(meta, 10, "EnclosingSize", i32Triple(width, kLayers, depth));
        std::vector<uint8_t> tc; appendBe64(tc, static_cast<uint64_t>(nowMs));
        nbtTag(meta, 4, "TimeCreated", tc);
        nbtTag(meta, 4, "TimeModified", tc);
        meta.push_back(0);
    }
    nbtTag(root, 10, "Metadata", meta);

    std::vector<uint8_t> region;
    {
        std::vector<uint8_t> pal;
        pal.push_back(10); // list element type: compound
        appendBe32(pal, static_cast<uint32_t>(palette.size()));
        for (const auto& e : palette) {
            auto b = paletteEntryPayload(e);
            pal.insert(pal.end(), b.begin(), b.end());
        }
        nbtTag(region, 9, "BlockStatePalette", pal);

        std::vector<uint8_t> bs;
        appendBe32(bs, static_cast<uint32_t>(nLongs));
        for (uint64_t v : longs) appendBe64(bs, v);
        nbtTag(region, 12, "BlockStates", bs);

        nbtTag(region, 9, "TileEntities", emptyList());
        nbtTag(region, 9, "Entities", emptyList());
        nbtTag(region, 9, "PendingBlockTicks", emptyList());
        if (profile.formatVersion >= 5)
            nbtTag(region, 9, "PendingFluidTicks", emptyList());
        nbtTag(region, 10, "Position", i32Triple(0, 0, 0));
        nbtTag(region, 10, "Size", i32Triple(width, kLayers, depth));
        region.push_back(0);
    }
    std::vector<uint8_t> regions;
    nbtTag(regions, 10, "slime_farm", region);
    regions.push_back(0);
    nbtTag(root, 10, "Regions", regions);

    std::vector<uint8_t> raw;
    raw.push_back(10); // root TAG_Compound
    nbtStr(raw, "");
    raw.insert(raw.end(), root.begin(), root.end());
    raw.push_back(0);

    std::vector<uint8_t> gz;
    appendGzipStored(gz, raw);
    // Windows std::ofstream(std::string) uses the ANSI code page; use a
    // filesystem path so UTF-8 paths containing Chinese directories work.
    const std::filesystem::path fsPath = std::filesystem::u8path(outPath);
    std::ofstream f(fsPath, std::ios::binary | std::ios::trunc);
    if (!f) {
        if (err) *err = "无法创建投影文件";
        return false;
    }
    f.write(reinterpret_cast<const char*>(gz.data()), static_cast<std::streamsize>(gz.size()));
    if (!f) {
        if (err) *err = "写入投影文件失败";
        return false;
    }
    (void)fileBytesOut;
    return true;
}

} // namespace

namespace {

struct ProjectionProfileRow {
    const char* label;
    int dataVersion;
    int formatVersion;
    int formatSubVersion;
    int baseY;
};

// Data versions from Mojang/mcmeta for the app's release list. Formats follow
// Litematica's data-version breakpoints: v4 = 1.12.2; v5 = 1.13.2..1.17.1;
// v6 = 1.18..1.20.4; v7 = 1.20.5+. SubVersion is omitted before 1.19.2.
const ProjectionProfileRow kProjectionProfiles[] = {
    {"26.4",    5136, 7, 1, -64},
    {"26.3",    5023, 7, 1, -64},
    {"26.2",    4903, 7, 1, -64},
    {"26.1",    4786, 7, 1, -64},
    {"1.21.11", 4671, 7, 1, -64},
    {"1.21.9",  4554, 7, 1, -64},
    {"1.21.6",  4435, 7, 1, -64},
    {"1.21.5",  4325, 7, 1, -64},
    {"1.21.4",  4189, 7, 1, -64},
    {"1.21.3",  4082, 7, 1, -64},
    {"1.21.1",  3955, 7, 1, -64},
    {"1.20.6",  3839, 7, 1, -64},
    {"1.19.4",  3337, 6, 1, -64},
    {"1.19.2",  3120, 6, 1, -64},
    {"1.18.2",  2975, 6, -1, -64},
    {"1.17.1",  2730, 5, -1, 0},
    {"1.16.5",  2586, 5, -1, 0},
    {"1.16.1",  2567, 5, -1, 0},
    {"1.15.2",  2230, 5, -1, 0},
    {"1.14.4",  1976, 5, -1, 0},
    {"1.13.2",  1631, 5, -1, 0},
    {"1.12.2",  1343, 4, -1, 0},
};

    constexpr int kOuterRadius = 128;
    constexpr int kInnerRadius = 24;
    constexpr int kWalkApronOuter = 8; // full outer walk apron: 128..136
    // Outer rim is entirely platform/fill material; only the platform edge gets
    // the 8-neighbour magma surround.
    constexpr int kGridExtent = kOuterRadius + kWalkApronOuter; // 136
    constexpr int kGridSize = kGridExtent * 2 + 1;
constexpr int kDoorLocalX[6] = {0, 3, 6, 9, 12, 15};

// Block-center distance from the AFK block center. For block center (gx+0.5)
// and AFK center (afkX+0.5), the difference is exactly gx-afkX.
bool inAnnulus(int gx, int gz, int afkX, int afkZ)
{
    const long long dx = static_cast<long long>(gx) - afkX;
    const long long dz = static_cast<long long>(gz) - afkZ;
    const long long d2 = dx * dx + dz * dz;
    return d2 >= static_cast<long long>(kInnerRadius) * kInnerRadius &&
           d2 <= static_cast<long long>(kOuterRadius) * kOuterRadius;
}

// Platform/door core is one block inside both ring boundaries; the magma rim
// then occupies the outermost annulus cells, so EVERY block stays inside
// 24..128 (no outer rim outside the game's 128 range, no inner protrusion).
bool inBuildZone(int gx, int gz, int afkX, int afkZ)
{
    const long long dx = static_cast<long long>(gx) - afkX;
    const long long dz = static_cast<long long>(gz) - afkZ;
    const long long d2 = dx * dx + dz * dz;
    const long long inner = static_cast<long long>(kInnerRadius + 1) * (kInnerRadius + 1);
    const long long outer = static_cast<long long>(kOuterRadius - 1) * (kOuterRadius - 1);
    return d2 >= inner && d2 <= outer;
}

// Real spawn/despawn range is a 3D spherical shell around the AFK point. Use
// block centers on both sides: differences are exactly (gx-afkX, gy-afkY, gz-afkZ).
bool inShell(int gx, int gy, int gz, int afkX, int afkY, int afkZ)
{
    const long long dx = static_cast<long long>(gx) - afkX;
    const long long dy = static_cast<long long>(gy) - afkY;
    const long long dz = static_cast<long long>(gz) - afkZ;
    const long long d2 = dx * dx + dy * dy + dz * dz;
    return d2 >= static_cast<long long>(kInnerRadius) * kInnerRadius &&
           d2 <= static_cast<long long>(kOuterRadius) * kOuterRadius;
}

// MiniHUD / vanilla spawn-sphere boundary used for the projection clip.
//   * Test point = TOP CENTRE of the floor block: (x+0.5, floorY+1, z+0.5)
//   * Horizontal centre = the AFK BLOCK CENTRE (afkX+0.5, afkZ+0.5); the AFK
//     coordinate is a block coordinate, as agreed for the AFK point.
//   * Vertical centre = player feet Y (afkY), per MiniHUD issue #164.
//   => dx = gx - afkX, dy = floorY+1 - afkY, dz = gz - afkZ.
//   Inner "Can Spawn Sphere": radius 24, margin 0; d2 <= 24^2 is NOT allowed.
//   Outer hard game boundary: d2 <= 128^2 (128 included).
//   Platform covers selected slime chunks through r<=128 (including inner 24);
//   inside24 the non-platform floor is magma. Fill/glass occupies 24..136;
//   portal structures may overrun the 128 shell by at most 4 cells.
bool inTrueSpawnShell(int gx, int gz, int floorY, int afkX, int afkY, int afkZ)
{
    const double dx = static_cast<double>(gx) - static_cast<double>(afkX);
    const double dy = (static_cast<double>(floorY) + 1.0) - static_cast<double>(afkY);
    const double dz = static_cast<double>(gz) - static_cast<double>(afkZ);
    const double d2 = dx * dx + dy * dy + dz * dz;
    return d2 > static_cast<double>(kInnerRadius) * kInnerRadius &&
           d2 <= static_cast<double>(kOuterRadius) * kOuterRadius;
}

// Door/fallback planning envelope: up to 4 cells past the 128 shell.
bool inStackedDoorEnvelope(int gx, int gz, int floorY, int afkX, int afkY, int afkZ)
{
    const double dx = static_cast<double>(gx) - static_cast<double>(afkX);
    const double dy = (static_cast<double>(floorY) + 1.0) - static_cast<double>(afkY);
    const double dz = static_cast<double>(gz) - static_cast<double>(afkZ);
    const double d2 = dx * dx + dy * dy + dz * dz;
    constexpr int kOverrun = 4;
    const double inner = static_cast<double>(kInnerRadius - kOverrun);
    const double outer = static_cast<double>(kOuterRadius + kOverrun);
    return d2 > inner * inner && d2 <= outer * outer;
}

bool inInner24(int gx, int gz, int floorY, int afkX, int afkY, int afkZ)
{
    const double dx = static_cast<double>(gx) - static_cast<double>(afkX);
    const double dy = (static_cast<double>(floorY) + 1.0) - static_cast<double>(afkY);
    const double dz = static_cast<double>(gz) - static_cast<double>(afkZ);
    const double d2 = dx * dx + dy * dy + dz * dz;
    return d2 <= static_cast<double>(kInnerRadius) * kInnerRadius;
}

// Outer walk apron: horizontal crop radius = CROSS-SECTION radius of the
// 128 sphere at the platform level + a FIXED 8 blocks. That radius varies with
// the AFK height H: R_walk = sqrt(128^2 - H^2) + 8 (not sqrt(136^2 - H^2)).
// Those cells NEVER count as spawnable endpoints;
// they only give the random spawn-walk start position a chance to select the
// platform-level air block y=F+1 (the start y is chosen from the start column's
// WORLD_SURFACE before the horizontal -5..+5 walk). The search / usable area
// stays strictly 24..128.
bool inWalkApron(int gx, int gz, int floorY, int afkX, int afkY, int afkZ)
{
    const double dx = static_cast<double>(gx) - static_cast<double>(afkX);
    const double dy = (static_cast<double>(floorY) + 1.0) - static_cast<double>(afkY);
    const double dz = static_cast<double>(gz) - static_cast<double>(afkZ);
    const double d2 = dx * dx + dy * dy + dz * dz;
    const double hard2 = static_cast<double>(kOuterRadius) * kOuterRadius - dy * dy;
    if (hard2 < 0.0) return false;
    const double hardR = std::sqrt(hard2);
    const double outerR = hardR + static_cast<double>(kWalkApronOuter);
    const double h2 = dx * dx + dz * dz;
    return h2 > hard2 && h2 <= outerR * outerR;
}

struct ProjectionBuild {
    std::vector<PaletteEntry> palette;
    std::vector<uint8_t> states;
    int width = 0;
    int depth = 0;
    int height = kLayers;
    int placeX = 0;
    int placeY = 0;
    int placeZ = 0;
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
    int totalBlocks = 0;
};

bool buildProjection(int64_t seed, int afkX, int afkY, int afkZ,
                     const FarmProjectionProfile& profile,
                     FarmArchitecture arch,
                     const std::string& portalAxis,
                     const std::string& fillBlockIn,
                     ProjectionBuild& out, std::string* err)
{
    out = ProjectionBuild{};
    std::string fillBlock = fillBlockIn.empty() ? "minecraft:white_stained_glass" : fillBlockIn;
    // v3.18.2.x: the "air fill" option was removed. An apron must be a solid
    // heightmap surface (walking starts select y=F+1 from the start column's
    // WORLD_SURFACE), so an air request is normalised to white glass.
    if (fillBlock == "air" || fillBlock == "minecraft:air")
        fillBlock = "minecraft:white_stained_glass";
    const bool fillIsAir = false;
    const bool axisZ = (portalAxis != "x");
    const int baseY = profile.baseY;

    const int baseGX = afkX - kGridExtent;
    const int baseGZ = afkZ - kGridExtent;
    auto gi = [&](int gx, int gz) {
        return (gz - baseGZ) * kGridSize + (gx - baseGX);
    };
    auto inGrid = [&](int gx, int gz) {
        return gx >= baseGX && gz >= baseGZ &&
               gx < baseGX + kGridSize && gz < baseGZ + kGridSize;
    };

    const size_t cellCount = static_cast<size_t>(kGridSize) * kGridSize;
    std::vector<uint8_t> boundaryMask(cellCount, 0);
    std::vector<uint8_t> innerMask(cellCount, 0);
    std::vector<uint8_t> doorMask(cellCount, 0);
    std::vector<uint8_t> apronMask(cellCount, 0);

    // ---- 1. Clip the platform to the 24..128 hard shell (annulus). ----
    // Top-centre point (x+0.5, F+1, z+0.5) vs the AFK block centre in X/Z and
    // player feet Y. Selected chunks fill 24<r<=128 only; everything inside
    // the inner 24 sphere is fill/magma (no obsidian). The outer walk apron is
    // sqrt(128^2-H^2)+8 horizontally. Stacked complete
    // framed doors may protrude by <=4 cells (doorMask); cut/checker fallback
    // portals are added as 2x2 patches near the boundary.
    for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
        for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
            const size_t idx = static_cast<size_t>(gi(gx, gz));
            if (inTrueSpawnShell(gx, gz, baseY, afkX, afkY, afkZ))
                boundaryMask[idx] = 1;
            if (inInner24(gx, gz, baseY, afkX, afkY, afkZ))
                innerMask[idx] = 1;
            if (inWalkApron(gx, gz, baseY, afkX, afkY, afkZ))
                apronMask[idx] = 1;
            if (inStackedDoorEnvelope(gx, gz, baseY, afkX, afkY, afkZ))
                doorMask[idx] = 1;
        }
    }

    std::vector<int> selectedCx, selectedCz;
    const int cxMin = floorDiv(afkX - kGridExtent, 16);
    const int cxMax = floorDiv(afkX + kGridExtent, 16);
    const int czMin = floorDiv(afkZ - kGridExtent, 16);
    const int czMax = floorDiv(afkZ + kGridExtent, 16);
    for (int cz = czMin; cz <= czMax; ++cz) {
        for (int cx = cxMin; cx <= cxMax; ++cx) {
            if (!SlimeEngine::isSlimeChunkJava(seed, cx, cz)) continue;
            bool any = false;
            for (int lz = 0; lz < 16 && !any; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    const int gx = cx * 16 + lx;
                    const int gz = cz * 16 + lz;
                    if (!inGrid(gx, gz)) continue;
                    if (boundaryMask[static_cast<size_t>(gi(gx, gz))]) { any = true; break; }
                }
            }
            if (any) { selectedCx.push_back(cx); selectedCz.push_back(cz); }
        }
    }
    out.slimeChunks = static_cast<int>(selectedCx.size());
    if (selectedCx.empty()) {
        if (err) *err = "球壳范围内没有史莱姆区块";
        return false;
    }

    std::vector<uint8_t> platform(cellCount, 0);
    std::vector<uint8_t> chunkBuilt(selectedCx.size(), 0);
    for (size_t i = 0; i < selectedCx.size(); ++i) {
        for (int gz = selectedCz[i] * 16; gz < selectedCz[i] * 16 + 16; ++gz) {
            for (int gx = selectedCx[i] * 16; gx < selectedCx[i] * 16 + 16; ++gx) {
                if (!inGrid(gx, gz)) continue;
                const size_t idx = static_cast<size_t>(gi(gx, gz));
                if (!boundaryMask[idx]) continue;
                platform[idx] = 1;
                chunkBuilt[i] = 1;
            }
        }
    }
    for (uint8_t b : chunkBuilt) out.builtChunks += b;
    if (out.builtChunks == 0) {
        if (err) *err = "球壳范围内没有可用平台";
        return false;
    }

    std::vector<uint8_t> portalMask(cellCount, 0);
    std::vector<uint8_t> blockedY1(cellCount, 0);
    std::vector<uint8_t> solid(cellCount, 0);
    std::vector<uint8_t> ring(cellCount, 0);

    int doorBand[16];
    for (int c = 0; c < 16; ++c) {
        int best = 0;
        for (int di = 1; di < 6; ++di)
            if (std::abs(c - kDoorLocalX[di]) < std::abs(c - kDoorLocalX[best])) best = di;
        doorBand[c] = best;
    }

    struct DoorRun { int line; int u; int v; };
    std::vector<DoorRun> doorRuns;

    // ---- 2. Main portal pattern: strictly on platform / inside the shell. ----
    if (arch == FarmArchitecture::RegularStackedPortals) {
        for (size_t ci = 0; ci < selectedCx.size(); ++ci) {
            const int cx = selectedCx[ci], cz = selectedCz[ci];
            const int chunkMinX = cx * 16, chunkMinZ = cz * 16;
            const int alongLo = axisZ ? chunkMinZ : chunkMinX;
            const int alongHi = alongLo + 15;
            for (int di = 0; di < 6; ++di) {
                const int line = axisZ ? chunkMinX + kDoorLocalX[di]
                                       : chunkMinZ + kDoorLocalX[di];
                auto lineCell = [&](int along, int* gxOut, int* gzOut) {
                    const int gx = axisZ ? line : along;
                    const int gz = axisZ ? along : line;
                    if (gxOut) *gxOut = gx;
                    if (gzOut) *gzOut = gz;
                    // Door frames/bottoms are NOT the spawn platform: they may
                    // overrun the cropped platform (24..128) by <=4 cells and
                    // share a frame at the chunk boundary for length-15 portals.
                    return inGrid(gx, gz) && doorMask[static_cast<size_t>(gi(gx, gz))];
                };
                int start = alongLo;
                while (start <= alongHi) {
                    if (!lineCell(start, nullptr, nullptr)) { ++start; continue; }
                    int end = start;
                    while (end + 1 <= alongHi && lineCell(end + 1, nullptr, nullptr)) ++end;

                    int a = 0x7fffffff, b = -0x7fffffff;
                    for (int c = 0; c < 16; ++c) {
                        if (doorBand[c] != di) continue;
                        for (int t = 0; t < 16; ++t) {
                            const int gx = axisZ ? chunkMinX + c : chunkMinX + t;
                            const int gz = axisZ ? chunkMinZ + t : chunkMinZ + c;
                            if (!inGrid(gx, gz)) continue;
                            if (!platform[static_cast<size_t>(gi(gx, gz))]) continue;
                            const int along = alongLo + t;
                            if (along < start || along > end) continue;
                            a = std::min(a, along);
                            b = std::max(b, along);
                        }
                    }
                    if (a <= b) {
                        int u = a, v = b;
                        // Length-15 portal: grow to 15 interior portal columns.
                        // The far frame may sit one cell past the chunk end and
                        // is shared with the next selected chunk's near frame.
                        while (v - u - 1 < 15) {
                            if (v < alongHi + 1 && lineCell(v + 1, nullptr, nullptr)) ++v;
                            else if (u > start && lineCell(u - 1, nullptr, nullptr)) --u;
                            else break;
                        }
                        if (v - u - 1 >= 2) {
                            doorRuns.push_back({line, u, v});
                            out.portalCount += (v - u - 1) * 3;
                            ++out.doorCount;
                            for (int t = u + 1; t < v; ++t) {
                                const int gx = axisZ ? line : t;
                                const int gz = axisZ ? t : line;
                                portalMask[static_cast<size_t>(gi(gx, gz))] = 1;
                            }
                            // y=1 side frames are not available for fallback portals.
                            for (int t : {u, v}) {
                                const int gx = axisZ ? line : t;
                                const int gz = axisZ ? t : line;
                                blockedY1[static_cast<size_t>(gi(gx, gz))] = 1;
                            }
                        }
                    }
                    start = end + 1;
                }
            }
        }
    } else if (arch == FarmArchitecture::CutPortals) {
        // Main cut portals: six door lines, length-15 strips at t=0..14 (row 0
        // covers the former boundary gap; row 15 stays open so adjacent chunks
        // do not merge into a 32-long >21 portal). Candidates are laid across
        // every selected chunk cell; the support filter keeps obsidian/magma.
        for (size_t ci = 0; ci < selectedCx.size(); ++ci) {
            const int cx = selectedCx[ci], cz = selectedCz[ci];
            const int chunkMinX = cx * 16, chunkMinZ = cz * 16;
            for (int di = 0; di < 6; ++di) {
                for (int t = 0; t <= 14; ++t) {
                    const int gx = axisZ ? chunkMinX + kDoorLocalX[di] : chunkMinX + t;
                    const int gz = axisZ ? chunkMinZ + t : chunkMinZ + kDoorLocalX[di];
                    if (!inGrid(gx, gz)) continue;
                    const size_t idx = static_cast<size_t>(gi(gx, gz));
                    portalMask[idx] = 1;
                    ++out.portalCount;
                }
            }
        }
    } else {
        // Sparse checker pattern strictly on platform cells.
        for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
            for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
                const size_t idx = static_cast<size_t>(gi(gx, gz));
                if (!platform[idx]) continue;
                const int phase = axisZ ? (gx - 2 * gz) : (gz - 2 * gx);
                if (((phase % 4) + 4) % 4 != 0) continue;
                portalMask[idx] = 1;
                ++out.portalCount;
            }
        }
    }
    if (out.portalCount == 0) {
        if (err) *err = "球壳范围内没有可用的传送门空间";
        return false;
    }

    // Snapshot the main pattern: after support filtering, only cells outside
    // this snapshot count as fallback blocks.
    std::vector<uint8_t> mainPortalMask = portalMask;

    // ---- 3. Boundary-only coverage repair. ----
    // Interior platform cells are covered by the main pattern. Only platform
    // cells touching the shell boundary may lack a nearby portal; add the
    // minimum set of fallback portals next to those uncovered boundary cells.
    std::vector<uint8_t> boundaryPlatform(cellCount, 0);
    for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
        for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
            const size_t idx = static_cast<size_t>(gi(gx, gz));
            if (!platform[idx]) continue;
            for (int nz = -1; nz <= 1; ++nz) {
                for (int nx = -1; nx <= 1; ++nx) {
                    const int nxx = gx + nx, nzz = gz + nz;
                    if (!inGrid(nxx, nzz) || !boundaryMask[static_cast<size_t>(gi(nxx, nzz))]) {
                        boundaryPlatform[idx] = 1;
                        break;
                    }
                }
                if (boundaryPlatform[idx]) break;
            }
        }
    }
    auto nearPortal = [&](int gx, int gz) {
        for (int nz = -1; nz <= 1; ++nz) {
            for (int nx = -1; nx <= 1; ++nx) {
                const int nxx = gx + nx, nzz = gz + nz;
                if (!inGrid(nxx, nzz)) continue;
                if (portalMask[static_cast<size_t>(gi(nxx, nzz))]) return true;
            }
        }
        return false;
    };
    std::vector<uint8_t> uncovered(cellCount, 0);
    int remaining = 0;
    for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
        for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
            const size_t idx = static_cast<size_t>(gi(gx, gz));
            if (!platform[idx]) continue;
            if (!nearPortal(gx, gz)) { uncovered[idx] = 1; ++remaining; }
        }
    }
    if (arch == FarmArchitecture::RegularStackedPortals) {
        // Expanded doorMask (hard shell +2) should cover all boundary platform
        // cells with COMPLETE framed doors; no single-block portal fallback.
        // Platform is cropped ONLY by the 24..128 annulus — do not trim it
        // because of door coverage, and do not crop door frames.
    } else {
        // Boundary fallback = MORE / LARGER portal structures, not lone cells
        // and not magma. Greedily place 2x2 portal patches in the boundary
        // reserve / slight overrun zone (hard shell +2) around the nearest
        // uncovered boundary platform cell. Patches may overlap main strips.
        while (remaining > 0) {
            int bestAx = 0, bestAz = 0;
            bool haveBest = false;
            int bestCover = 0, bestNewOnPlatform = 0, bestNewBlocks = 0;
            for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
                for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
                    const size_t idx = static_cast<size_t>(gi(gx, gz));
                    if (!uncovered[idx]) continue;
                    for (int az = gz - 2; az <= gz + 1; ++az) {
                        for (int ax = gx - 2; ax <= gx + 1; ++ax) {
                            if (!inGrid(ax, az) || !inGrid(ax + 1, az + 1)) continue;
                            bool valid = true;
                            for (int ozi = 0; ozi < 2 && valid; ++ozi)
                                for (int oxi = 0; oxi < 2; ++oxi)
                                    if (!doorMask[static_cast<size_t>(gi(ax + oxi, az + ozi))]) {
                                        valid = false; break;
                                    }
                            if (!valid) continue;
                            int cover = 0, newOnP = 0, newBlocks = 0;
                            for (int nz = -1; nz <= 2; ++nz)
                                for (int nx = -1; nx <= 2; ++nx) {
                                    const int nxx = ax + nx, nzz = az + nz;
                                    if (!inGrid(nxx, nzz)) continue;
                                    if (uncovered[static_cast<size_t>(gi(nxx, nzz))]) ++cover;
                                }
                            if (cover <= 0) continue;
                            for (int ozi = 0; ozi < 2; ++ozi)
                                for (int oxi = 0; oxi < 2; ++oxi) {
                                    const size_t pidx = static_cast<size_t>(gi(ax + oxi, az + ozi));
                                    if (!portalMask[pidx]) {
                                        ++newBlocks;
                                        if (platform[pidx]) ++newOnP;
                                    }
                                }
                            // Prefer more uncovered cells covered, then fewer
                            // new spawn-platform cells lost, then fewer blocks,
                            // then lexicographically lower anchor.
                            const bool better = !haveBest || cover > bestCover ||
                                (cover == bestCover && (newOnP < bestNewOnPlatform ||
                                 (newOnP == bestNewOnPlatform && newBlocks < bestNewBlocks)));
                            if (better) {
                                haveBest = true;
                                bestAx = ax;
                                bestAz = az;
                                bestCover = cover;
                                bestNewOnPlatform = newOnP;
                                bestNewBlocks = newBlocks;
                            }
                        }
                    }
                }
            }
            if (!haveBest) {
                if (err) *err = "球壳边界平台无法用 2x2 传送门补齐覆盖";
                return false;
            }
            for (int ozi = 0; ozi < 2; ++ozi)
                for (int oxi = 0; oxi < 2; ++oxi) {
                    const size_t pidx = static_cast<size_t>(gi(bestAx + oxi, bestAz + ozi));
                    if (!portalMask[pidx]) {
                        portalMask[pidx] = 1;
                        ++out.portalCount;
                        ++out.fallbackBlocks;
                    }
                }
            ++out.fallbackCount;
            for (int nz = -1; nz <= 2; ++nz)
                for (int nx = -1; nx <= 2; ++nx) {
                    const int nxx = bestAx + nx, nzz = bestAz + nz;
                    if (!inGrid(nxx, nzz)) continue;
                    const size_t nidx = static_cast<size_t>(gi(nxx, nzz));
                    if (uncovered[nidx]) { uncovered[nidx] = 0; --remaining; }
                }
        }
    }

    // Count contiguous portal groups for cut mode: portals that already touch
    // without moving any block are one cut operation (up to the 21-cell limit).
    auto countPortalGroups = [&]() {
        std::vector<uint8_t> seen(cellCount, 0);
        int groups = 0;
        for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
            for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
                const size_t idx = static_cast<size_t>(gi(gx, gz));
                if (!portalMask[idx] || seen[idx]) continue;
                ++groups;
                std::vector<int> stack; stack.push_back(static_cast<int>(idx));
                seen[idx] = 1;
                while (!stack.empty()) {
                    const int cur = stack.back(); stack.pop_back();
                    const int x = baseGX + cur % kGridSize;
                    const int z = baseGZ + cur / kGridSize;
                    for (int d = 0; d < 4; ++d) {
                        const int nxx = x + (d == 0) - (d == 1);
                        const int nzz = z + (d == 2) - (d == 3);
                        if (!inGrid(nxx, nzz)) continue;
                        const size_t nidx = static_cast<size_t>(gi(nxx, nzz));
                        if (!portalMask[nidx] || seen[nidx]) continue;
                        seen[nidx] = 1;
                        stack.push_back(static_cast<int>(nidx));
                    }
                }
            }
        }
        return groups;
    };
    // ---- 4. Solid base (platform + stacked door bottom frames).
    // Magma surround rule (round 10 final optimization):
    //   * ONLY the actual spawn platform gets an 8-neighbour 1-block magma
    //     ring. Door-frame/door-bottom obsidian that overhangs the platform
    //     does NOT get its own second magma layer behind the frame row.
    //   * normal platform edges (all architectures) still keep their full
    //     1-block ring; this is not a general removal of perimeter magma.
    //   * the outermost fill ring is ALL platform/fill material, NOT magma.
    // ------------------------------------------------------------------------
    solid = platform;
    if (arch == FarmArchitecture::RegularStackedPortals) {
        for (const auto& door : doorRuns) {
            for (int t = door.u; t <= door.v; ++t) {
                const int gx = axisZ ? door.line : t;
                const int gz = axisZ ? t : door.line;
                if (inGrid(gx, gz)) solid[static_cast<size_t>(gi(gx, gz))] = 1;
            }
        }
    }
    for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
        for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
            const size_t idx = static_cast<size_t>(gi(gx, gz));
            if (solid[idx]) continue;
            bool touch = false;
            for (int nz = -1; nz <= 1 && !touch; ++nz) {
                for (int nx = -1; nx <= 1; ++nx) {
                    if (!nx && !nz) continue;
                    const int nxx = gx + nx, nzz = gz + nz;
                    if (!inGrid(nxx, nzz)) continue;
                    const size_t nidx = static_cast<size_t>(gi(nxx, nzz));
                    // Ring source is the spawn platform ONLY (not door frames
                    // or overhanging door bottoms).
                    if (platform[nidx]) { touch = true; break; }
                }
            }
            if (touch) ring[idx] = 1;
        }
    }

    // ---- 4b. Support filter: every portal column must stand on obsidian or
    // magma at y0. Portals on fill/glass are removed (round-7 pipeline step 6).
    // Magma-supported portals (including those beyond r=128) are KEPT.
    for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
        for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
            const size_t idx = static_cast<size_t>(gi(gx, gz));
            if (portalMask[idx] && !solid[idx] && !ring[idx]) portalMask[idx] = 0;
        }
    }
    out.portalCount = 0;
    out.fallbackBlocks = 0;
    for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
        for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
            const size_t idx = static_cast<size_t>(gi(gx, gz));
            if (!portalMask[idx]) continue;
            out.portalCount += (arch == FarmArchitecture::RegularStackedPortals) ? 3 : 1;
            if (!mainPortalMask[idx]) ++out.fallbackBlocks;
        }
    }
    {
        std::vector<uint8_t> seen(cellCount, 0);
        out.fallbackCount = 0;
        for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
            for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
                const size_t idx = static_cast<size_t>(gi(gx, gz));
                if (!portalMask[idx] || mainPortalMask[idx] || seen[idx]) continue;
                ++out.fallbackCount;
                std::vector<int> stack; stack.push_back(static_cast<int>(idx));
                seen[idx] = 1;
                while (!stack.empty()) {
                    const int cur = stack.back(); stack.pop_back();
                    const int x = baseGX + cur % kGridSize;
                    const int z = baseGZ + cur / kGridSize;
                    for (int d = 0; d < 4; ++d) {
                        const int nxx = x + (d == 0) - (d == 1);
                        const int nzz = z + (d == 2) - (d == 3);
                        if (!inGrid(nxx, nzz)) continue;
                        const size_t nidx = static_cast<size_t>(gi(nxx, nzz));
                        if (!portalMask[nidx] || mainPortalMask[nidx] || seen[nidx]) continue;
                        seen[nidx] = 1; stack.push_back(static_cast<int>(nidx));
                    }
                }
            }
        }
    }
    out.portalGroups = countPortalGroups();
    if (arch == FarmArchitecture::CutPortals) out.doorCount = out.portalGroups;

    // Fixed 273 x 273 region, centred on the AFK block coordinate. Hard shell
    // 128 + full walk apron 8 = 136; the AFK point is local (136,136).
    // Search/usable area still only uses 24..128.
    out.width = kGridSize;
    out.depth = kGridSize;
    out.placeX = baseGX;
    out.placeY = baseY;
    out.placeZ = baseGZ;
    out.height = kLayers;

    out.palette.push_back({"minecraft:air", {}});
    int idxFill = -1;
    const bool legacy112 = (profile.formatVersion <= 4);
    if (!fillIsAir) {
        idxFill = static_cast<int>(out.palette.size());
        out.palette.push_back(legacy112 ? legacy112Entry(fillBlock)
                                        : PaletteEntry{fillBlock, {}});
    }
    const int idxObsidian = static_cast<int>(out.palette.size());
    out.palette.push_back({"minecraft:obsidian", {}});
    const int idxMagma = static_cast<int>(out.palette.size());
    out.palette.push_back(legacy112 ? PaletteEntry{"minecraft:magma", {}}
                                    : PaletteEntry{"minecraft:magma_block", {}});
    const int idxPortal = static_cast<int>(out.palette.size());
    out.palette.push_back(legacy112 ? PaletteEntry{"minecraft:portal", {}}
                                    : PaletteEntry{"minecraft:nether_portal", {{"axis", axisZ ? "z" : "x"}}});
    const int idxCarpet = static_cast<int>(out.palette.size());
    out.palette.push_back(legacy112 ? PaletteEntry{"minecraft:carpet", {{"color", "white"}}}
                                    : PaletteEntry{"minecraft:white_carpet", {}});
    const bool piglinTrapSupported = profile.dataVersion >= kFirstPiglinTrapDataVersion;
    out.piglinTrapSupported = piglinTrapSupported;
    int idxNetherrack = -1;
    int idxWitherRose = -1;
    int idxTurtleEgg = -1;
    if (piglinTrapSupported) {
        // Wither rose: 1.14+; turtle egg: 1.13+ (here both exist). Netherrack
        // is the F-layer base of the 1x1 column. Turtle eggs need no support
        // (wiki); eggs=1,hatch=0.
        idxNetherrack = static_cast<int>(out.palette.size());
        out.palette.push_back({"minecraft:netherrack", {}});
        idxWitherRose = static_cast<int>(out.palette.size());
        out.palette.push_back({"minecraft:wither_rose", {}});
        idxTurtleEgg = static_cast<int>(out.palette.size());
        out.palette.push_back({"minecraft:turtle_egg", {{"eggs", "1"}, {"hatch", "0"}}});
    }

    const size_t layerSize = static_cast<size_t>(out.width) * out.depth;
    out.states.assign(layerSize * kLayers, 0);
    auto at = [&](int gx, int gz, int y) -> uint8_t& {
        const int lx = gx - out.placeX;
        const int lz = gz - out.placeZ;
        return out.states[static_cast<size_t>(y) * layerSize +
                          static_cast<size_t>(lz) * out.width + lx];
    };

    // Bottom layer:
    //   * selected slime-chunk obsidian platform is strictly in 24<r<=128;
    //   * inner 24 disk is fill or magma (never obsidian, never air; d2<=24^2);
    //   * 24..128 outside platform/ring is fill;
    //   * outer walk apron is fill (horizontal cross-section radius of the 128
    //     sphere + 8); the outermost ring is all fill.
    // Magma = 8-neighbour surround of platform/solid only.
    for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
        for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
            const size_t idx = static_cast<size_t>(gi(gx, gz));
            if (solid[idx]) at(gx, gz, 0) = static_cast<uint8_t>(idxObsidian);
            else if (ring[idx]) at(gx, gz, 0) = static_cast<uint8_t>(idxMagma);
            else if (innerMask[idx] || boundaryMask[idx] || apronMask[idx])
                at(gx, gz, 0) = static_cast<uint8_t>(idxFill);
        }
    }

    if (arch == FarmArchitecture::RegularStackedPortals) {
        for (const auto& door : doorRuns) {
            if (axisZ) {
                const int gx = door.line;
                for (int gz = door.u; gz <= door.v; ++gz) {
                    at(gx, gz, 0) = static_cast<uint8_t>(idxObsidian);
                    at(gx, gz, 4) = static_cast<uint8_t>(idxObsidian);
                    at(gx, gz, 5) = static_cast<uint8_t>(idxCarpet);
                }
                for (int y = 1; y <= 3; ++y) {
                    at(gx, door.u, y) = static_cast<uint8_t>(idxObsidian);
                    at(gx, door.v, y) = static_cast<uint8_t>(idxObsidian);
                    for (int gz = door.u + 1; gz < door.v; ++gz)
                        at(gx, gz, y) = static_cast<uint8_t>(idxPortal);
                }
            } else {
                const int gz = door.line;
                for (int gx = door.u; gx <= door.v; ++gx) {
                    at(gx, gz, 0) = static_cast<uint8_t>(idxObsidian);
                    at(gx, gz, 4) = static_cast<uint8_t>(idxObsidian);
                    at(gx, gz, 5) = static_cast<uint8_t>(idxCarpet);
                }
                for (int y = 1; y <= 3; ++y) {
                    at(door.u, gz, y) = static_cast<uint8_t>(idxObsidian);
                    at(door.v, gz, y) = static_cast<uint8_t>(idxObsidian);
                    for (int gx = door.u + 1; gx < door.v; ++gx)
                        at(gx, gz, y) = static_cast<uint8_t>(idxPortal);
                }
            }
        }
    }
    // Paint all portal cells (main portals + boundary fallback portals).
    for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
        for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
            if (portalMask[static_cast<size_t>(gi(gx, gz))])
                at(gx, gz, 1) = static_cast<uint8_t>(idxPortal);
        }
    }

    // ---- 5. Usable spawn area (game-accurate model) ----
    // 24 is an ATTEMPT-POINT check: the spawn air block at (x+0.5, F+1, z+0.5)
    // must be strictly farther than 24 from the player feet (block-centre X/Z).
    // Independently, 1.20.5+ slime spawning checks the 4x-scaled spawn AABB
    // (2.08^3) against blocks at the SAME anchor. Portal blocks have no collision;
    // obsidian frames do. Portal cells are VALID spawn surface: mob spawning no
    // longer requires an air attempt block, and slimes can spawn inside nether
    // portal blocks (MC-79212, still confirmed in 26.3). Only collision blocks
    // (e.g. obsidian frames) in the 3x3x3 spawn volume remove a platform cell.
    {
        const int h = afkY - (baseY + 1);
        const double hd = static_cast<double>(h);
        const double rOut2 = 128.0 * 128.0 - hd * hd;
        const double rIn2 = 24.0 * 24.0 - hd * hd;
        const double shellArea = 3.14159265358979323846 *
            ((rOut2 > 0.0 ? rOut2 : 0.0) - (rIn2 > 0.0 ? rIn2 : 0.0));
        int blocked = 0;
        for (int gz = baseGZ; gz < baseGZ + kGridSize; ++gz) {
            for (int gx = baseGX; gx < baseGX + kGridSize; ++gx) {
                const size_t idx = static_cast<size_t>(gi(gx, gz));
                if (!platform[idx]) continue;
                const double dx = static_cast<double>(gx - afkX);
                const double dy = static_cast<double>(baseY + 1 - afkY);
                const double dz = static_cast<double>(gz - afkZ);
                const double d2 = dx * dx + dy * dy + dz * dz;
                if (d2 <= 576.0 || d2 > 16384.0) { ++blocked; continue; }
                bool collide = false;
                for (int oy = 1; oy <= 3 && !collide; ++oy) {
                    for (int oz = -1; oz <= 1 && !collide; ++oz) {
                        for (int ox = -1; ox <= 1; ++ox) {
                            const int nxx = gx + ox, nzz = gz + oz;
                            if (!inGrid(nxx, nzz)) continue;
                            const uint8_t sv = at(nxx, nzz, oy);
                            if (sv == 0 || sv == idxPortal) continue; // air / portal: no collision
                            collide = true;
                            break;
                        }
                    }
                }
                if (collide) ++blocked;
                else ++out.usableSpawnBlocks;
            }
        }
        out.usableSpawnPercent = shellArea > 1.0
            ? static_cast<double>(out.usableSpawnBlocks) / shellArea * 100.0 : 0.0;
        (void)blocked;
    }

    // ---- 6. Zombified-piglin lure/kill trap columns (Java 1.14.4+) --------
    // Structure per site: a 1x1 vertical column in a NON-slime chunk:
    //   F   : netherrack (replaces the centre fill block at base layer F)
    //   F+1 : wither rose
    //   F+2 : turtle egg (eggs=1,hatch=0; no support needed, 2 air above)
    //   F+3..F+5: air.
    // The egg attracts zombified piglins within 23 horizontal / 3 vertical
    // blocks (47x7x47 detection box). Single-cell sites need no 3x3 floor
    // footprint, but the centre must still be plain fill / non-slime and the
    // surrounding 8 cells remain untouched (platform/magma/door masks intact).
    // We greedily pick sites until every spawn-platform cell is covered.
    if (piglinTrapSupported) {
        std::vector<uint8_t> uncovered = platform;
        int remaining = 0;
        for (uint8_t v : uncovered) remaining += v;
        out.piglinTrapTargetCells = remaining;

        auto nonSlimeChunkCell = [&](int gx, int gz) {
            return !SlimeEngine::isSlimeChunkJava(seed, floorDiv(gx, 16), floorDiv(gz, 16));
        };
        std::vector<int> candidates;
        for (int lz = 1; lz < kGridSize - 1; ++lz) {
            for (int lx = 1; lx < kGridSize - 1; ++lx) {
                const int gx = baseGX + lx, gz = baseGZ + lz;
                const long long dx = static_cast<long long>(gx) - afkX;
                const long long dz = static_cast<long long>(gz) - afkZ;
                const long long h2 = dx * dx + dz * dz;
                // Lure stations live in the 24..128 annulus (horizontal
                // placement band); the single column never enters a slime
                // chunk and never touches the platform, ring or doors.
                if (h2 <= static_cast<long long>(kInnerRadius) * kInnerRadius ||
                    h2 > static_cast<long long>(kOuterRadius) * kOuterRadius) continue;
                const size_t idx = static_cast<size_t>(lz) * kGridSize + lx;
                // The single column must sit inside the true 24..128 hard shell
                // (boundaryMask), not in the outer walk apron: the apron stays
                // all-fill/magma, exactly as in the pre-column layout.
                if (solid[idx] || ring[idx] || !boundaryMask[idx] ||
                    !nonSlimeChunkCell(gx, gz)) continue;
                // Only the single centre column is used. A plain-fill cell
                // cannot be 8-adjacent to the obsidian platform (that ring is
                // magma), so its F+2 egg can never collide with platform spawns.
                bool ok = (out.states[idx] != 0); // base-layer fill must exist
                for (int y = 1; y <= 5 && ok; ++y) {
                    if (out.states[static_cast<size_t>(y) * layerSize + idx] != 0) ok = false;
                }
                if (ok) candidates.push_back(lz * kGridSize + lx);
            }
        }

        std::vector<int> prefix(static_cast<size_t>(kGridSize + 1) * (kGridSize + 1), 0);
        std::vector<int> centers;
        while (remaining > 0) {
            std::fill(prefix.begin(), prefix.end(), 0);
            for (int z = 0; z < kGridSize; ++z) {
                int row = 0;
                for (int x = 0; x < kGridSize; ++x) {
                    row += uncovered[static_cast<size_t>(z) * kGridSize + x];
                    prefix[static_cast<size_t>(z + 1) * (kGridSize + 1) + (x + 1)] =
                        prefix[static_cast<size_t>(z) * (kGridSize + 1) + (x + 1)] + row;
                }
            }
            auto rectSum = [&](int x0, int z0, int x1, int z1) {
                const size_t s = static_cast<size_t>(kGridSize + 1);
                return prefix[static_cast<size_t>(z1 + 1) * s + (x1 + 1)] -
                       prefix[static_cast<size_t>(z0) * s + (x1 + 1)] -
                       prefix[static_cast<size_t>(z1 + 1) * s + x0] +
                       prefix[static_cast<size_t>(z0) * s + x0];
            };
            int bestCover = 0, bestCand = -1;
            for (int c : candidates) {
                const int cx = c % kGridSize, cz = c / kGridSize;
                const int x0 = std::max(0, cx - 23), x1 = std::min(kGridSize - 1, cx + 23);
                const int z0 = std::max(0, cz - 23), z1 = std::min(kGridSize - 1, cz + 23);
                const int cover = rectSum(x0, z0, x1, z1);
                if (cover > bestCover) { bestCover = cover; bestCand = c; }
            }
            if (bestCand < 0 || bestCover <= 0) break;
            centers.push_back(bestCand);
            const int bx = bestCand % kGridSize, bz = bestCand / kGridSize;
            for (int z = std::max(0, bz - 23); z <= std::min(kGridSize - 1, bz + 23); ++z) {
                for (int x = std::max(0, bx - 23); x <= std::min(kGridSize - 1, bx + 23); ++x) {
                    uint8_t& u = uncovered[static_cast<size_t>(z) * kGridSize + x];
                    if (u) { u = 0; --remaining; }
                }
            }
            std::vector<int> next;
            next.reserve(candidates.size());
            for (int c : candidates) {
                const int cx = c % kGridSize, cz = c / kGridSize;
                if (std::abs(cx - bx) > 2 || std::abs(cz - bz) > 2) next.push_back(c);
            }
            candidates.swap(next);
        }
        out.piglinTraps = static_cast<int>(centers.size());
        out.piglinTrapRoses = out.piglinTraps;
        out.piglinTrapEggs = out.piglinTraps;
        out.piglinTrapCoveredCells = out.piglinTrapTargetCells - remaining;
        for (int c : centers) {
            const int tx = baseGX + c % kGridSize, tz = baseGZ + c / kGridSize;
            at(tx, tz, 0) = static_cast<uint8_t>(idxNetherrack);
            at(tx, tz, 1) = static_cast<uint8_t>(idxWitherRose);
            at(tx, tz, 2) = static_cast<uint8_t>(idxTurtleEgg);
        }
    }

    out.totalBlocks = 0;
    for (uint8_t state : out.states) if (state != 0) ++out.totalBlocks;
    return true;
}

} // namespace

bool farmProjectionProfileForJavaVersion(const std::string& label, FarmProjectionProfile* out)
{
    for (const auto& row : kProjectionProfiles) {
        if (label == row.label) {
            if (out) {
                out->label = row.label;
                out->dataVersion = row.dataVersion;
                out->formatVersion = row.formatVersion;
                out->formatSubVersion = row.formatSubVersion;
                out->baseY = row.baseY;
            }
            return true;
        }
    }
    return false;
}

bool isFarmProjectionSupportedJavaVersion(const std::string& label)
{
    return farmProjectionProfileForJavaVersion(label, nullptr);
}

bool farmArchitectureFromId(const std::string& id, FarmArchitecture* out)
{
    FarmArchitecture arch;
    if (id == "regular_stacked" || id == "stacked") arch = FarmArchitecture::RegularStackedPortals;
    else if (id == "cut" || id == "cut_portal") arch = FarmArchitecture::CutPortals;
    else if (id == "checker" || id == "sparse_checkerboard") arch = FarmArchitecture::SparseCheckerboard;
    else return false;
    if (out) *out = arch;
    return true;
}

std::string farmArchitectureId(FarmArchitecture arch)
{
    switch (arch) {
    case FarmArchitecture::CutPortals: return "cut";
    case FarmArchitecture::SparseCheckerboard: return "checker";
    case FarmArchitecture::RegularStackedPortals:
    default: return "regular_stacked";
    }
}

std::string farmArchitectureDisplayName(FarmArchitecture arch)
{
    switch (arch) {
    case FarmArchitecture::CutPortals: return "切门式";
    case FarmArchitecture::SparseCheckerboard: return "稀疏棋盘式";
    case FarmArchitecture::RegularStackedPortals:
    default: return "堆门式";
    }
}

std::string farmArchitectureDisplayNameFromId(const std::string& id)
{
    FarmArchitecture arch;
    if (!farmArchitectureFromId(id, &arch)) return id;
    return farmArchitectureDisplayName(arch);
}

std::string farmFillDisplayName(const std::string& fillBlockIn)
{
    std::string f = fillBlockIn;
    if (f.empty()) f = "minecraft:white_stained_glass";
    if (f == "air" || f == "minecraft:air") return "空气";
    if (f == "minecraft:white_stained_glass" || f == "white_stained_glass") return "白色染色玻璃";
    if (f == "minecraft:glass" || f == "glass") return "普通玻璃";
    if (f == "minecraft:bedrock" || f == "bedrock") return "基岩";
    return f;
}

std::string currentProjectionTimestamp()
{
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char buf[32] = {0};
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
    return std::string(buf);
}

std::string slimeFarmProjectionFileName(const std::string& javaVersion,
                                        int64_t worldSeed,
                                        const std::string& architectureId,
                                        const std::string& portalAxis,
                                        int placementX,
                                        int placementY,
                                        int placementZ,
                                        const std::string& fillBlock,
                                        const std::string& timestamp)
{
    // Decimal placement coordinates in a compact underscore form. Commas were
    // removed because Litematica's file-list column is very narrow and clips
    // the tail; Y is kept here too (it is still a pure decimal coordinate).
    // The full human-readable placement is also stored as Metadata.Name.
    (void)javaVersion;
    (void)worldSeed;
    (void)architectureId;
    (void)portalAxis;
    (void)fillBlock;
    (void)timestamp;
    return std::to_string(placementX) + "_" + std::to_string(placementY) + "_" +
           std::to_string(placementZ) + ".litematic";
}

bool computeSlimeFarmProjectionPlacement(int64_t worldSeed,
                                         int afkBlockX,
                                         int afkBlockZ,
                                         const std::string& javaVersion,
                                         FarmProjectionPlacement* out,
                                         std::string* err)
{
    (void)worldSeed;
    if (err) err->clear();
    if (!out) {
        if (err) *err = "无效的输出参数";
        return false;
    }
    FarmProjectionProfile profile;
    if (!farmProjectionProfileForJavaVersion(javaVersion, &profile)) {
        if (err) *err = "该 Java 版本暂不支持 Litematica 投影导出";
        return false;
    }
    out->x = afkBlockX - kGridExtent;
    out->y = profile.baseY;
    out->z = afkBlockZ - kGridExtent;
    return true;
}

bool previewSlimeFarmProjection(int64_t worldSeed,
                                int afkBlockX,
                                int afkBlockZ,
                                int afkBlockY,
                                const std::string& javaVersion,
                                const std::string& architectureId,
                                const std::string& portalAxis,
                                FarmProjectionPreview* out,
                                std::string* err)
{
    if (err) err->clear();
    if (!out) {
        if (err) *err = "无效的输出参数";
        return false;
    }
    *out = FarmProjectionPreview{};
    FarmProjectionProfile profile;
    if (!farmProjectionProfileForJavaVersion(javaVersion, &profile)) {
        out->reasonCode = "unsupported_version";
        if (err) *err = "该 Java 版本暂不支持 Litematica 投影导出";
        return false;
    }
    out->profile = profile;
    FarmArchitecture arch;
    if (!farmArchitectureFromId(architectureId, &arch)) {
        out->reasonCode = "invalid_architecture";
        if (err) *err = "未知的农场架构";
        return false;
    }
    out->architecture = arch;
    if (portalAxis != "x" && portalAxis != "z") {
        out->reasonCode = "invalid_portal_axis";
        if (err) *err = "未知的地狱门朝向";
        return false;
    }
    out->portalAxis = portalAxis;
    out->afkY = afkBlockY;
    ProjectionBuild build;
    if (!buildProjection(worldSeed, afkBlockX, afkBlockY, afkBlockZ, profile, arch, portalAxis,
                         "minecraft:white_stained_glass", build, err)) {
        out->reasonCode = "no_slime_chunks";
        return false;
    }
    out->supported = true;
    out->slimeChunks = build.slimeChunks;
    out->builtChunks = build.builtChunks;
    out->portalCount = build.portalCount;
    out->doorCount = build.doorCount;
    out->portalGroups = build.portalGroups;
    out->fallbackCount = build.fallbackCount;
    out->fallbackBlocks = build.fallbackBlocks;
    out->piglinTrapSupported = build.piglinTrapSupported;
    out->piglinTraps = build.piglinTraps;
    out->piglinTrapRoses = build.piglinTrapRoses;
    out->piglinTrapEggs = build.piglinTrapEggs;
    out->piglinTrapCoveredCells = build.piglinTrapCoveredCells;
    out->piglinTrapTargetCells = build.piglinTrapTargetCells;
    out->usableSpawnBlocks = build.usableSpawnBlocks;
    out->usableSpawnPercent = build.usableSpawnPercent;
    out->width = build.width;
    out->depth = build.depth;
    out->height = build.height;
    out->placement = {build.placeX, build.placeY, build.placeZ};
    out->fileName = slimeFarmProjectionFileName(
        profile.label, worldSeed, farmArchitectureId(arch), portalAxis,
        build.placeX, build.placeY, build.placeZ,
        "minecraft:white_stained_glass", currentProjectionTimestamp());
    return true;
}

bool exportSlimeFarmProjection(int64_t worldSeed,
                               int afkBlockX,
                               int afkBlockZ,
                               int afkBlockY,
                               const std::string& javaVersion,
                               const std::string& architectureId,
                               const std::string& portalAxis,
                               const std::string& fillBlockIn,
                               const std::string& outPath,
                               FarmProjectionStats* stats,
                               std::string* err,
                               WorldGenOptions worldGen)
{
    if (err) err->clear();
    FarmProjectionProfile profile;
    if (!farmProjectionProfileForJavaVersion(javaVersion, &profile)) {
        if (err) *err = "该 Java 版本暂不支持 Litematica 投影导出";
        return false;
    }
    FarmArchitecture arch;
    if (!farmArchitectureFromId(architectureId, &arch)) {
        if (err) *err = "未知的农场架构";
        return false;
    }
    if (portalAxis != "x" && portalAxis != "z") {
        if (err) *err = "未知的地狱门朝向";
        return false;
    }
    const std::string fillBlock = fillBlockIn.empty() ? "minecraft:white_stained_glass" : fillBlockIn;
    ProjectionBuild build;
    if (!buildProjection(worldSeed, afkBlockX, afkBlockY, afkBlockZ, profile, arch, portalAxis, fillBlock, build, err))
        return false;

    if (!writeProjectionFile(outPath, build.palette, build.states, build.width, build.depth,
                             build.totalBlocks, build.slimeChunks, build.builtChunks,
                             build.portalCount, build.doorCount,
                             build.fallbackCount, build.fallbackBlocks, build.portalGroups,
                             build.piglinTrapSupported, build.piglinTraps,
                             build.piglinTrapRoses, build.piglinTrapEggs,
                             build.piglinTrapCoveredCells, build.piglinTrapTargetCells,
                             build.usableSpawnBlocks, build.usableSpawnPercent,
                             worldSeed, afkBlockX, afkBlockY, afkBlockZ,
                             build.placeX, build.placeY, build.placeZ,
                             profile, farmArchitectureId(arch), portalAxis, fillBlock, worldGen, 0, err))
        return false;

    if (stats) {
        stats->slimeChunks = build.slimeChunks;
        stats->builtChunks = build.builtChunks;
        stats->portalCount = build.portalCount;
        stats->doorCount = build.doorCount;
        stats->portalGroups = build.portalGroups;
        stats->fallbackCount = build.fallbackCount;
        stats->fallbackBlocks = build.fallbackBlocks;
        stats->piglinTrapSupported = build.piglinTrapSupported;
        stats->piglinTraps = build.piglinTraps;
        stats->piglinTrapRoses = build.piglinTrapRoses;
        stats->piglinTrapEggs = build.piglinTrapEggs;
        stats->piglinTrapCoveredCells = build.piglinTrapCoveredCells;
        stats->piglinTrapTargetCells = build.piglinTrapTargetCells;
        stats->usableSpawnBlocks = build.usableSpawnBlocks;
        stats->usableSpawnPercent = build.usableSpawnPercent;
        stats->width = build.width;
        stats->depth = build.depth;
        stats->height = build.height;
        stats->totalBlocks = build.totalBlocks;
        stats->placement = {build.placeX, build.placeY, build.placeZ};
        stats->profile = profile;
        stats->architecture = arch;
        std::ifstream f(std::filesystem::u8path(outPath), std::ios::binary | std::ios::ate);
        stats->fileBytes = f ? static_cast<int64_t>(f.tellg()) : 0;
    }
    return true;
}

} // namespace slime
