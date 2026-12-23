#include "core/FarmProjection.h"
#include "core/SlimeEngine.h"

#include <algorithm>
#include <chrono>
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
                         int selectedChunks, int portalCount,
                         int64_t seed, int afkX, int afkZ,
                         int placementX, int placementY, int placementZ,
                         const FarmProjectionProfile& profile,
                         const std::string& fillBlock,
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
    const std::string name = slimeFarmProjectionFileName(profile.label, seed, placementX, placementY, placementZ);
    std::string desc = "SlimeFinder Java " + profile.label + " farm projection";
    desc += "; seed=" + std::to_string(seed);
    desc += "; afk=" + std::to_string(afkX) + "," + std::to_string(afkZ);
    desc += "; placement=" + std::to_string(placementX) + "," + std::to_string(placementY) + "," + std::to_string(placementZ);
    desc += "; fill=" + fillBlock;
    desc += "; chunks=" + std::to_string(selectedChunks);
    desc += "; doors=" + std::to_string(portalCount);
    desc += "; arch=regular_stacked_portals";
    desc += legacy112 ? "; legacy=pre-flattening" : "";
    desc += "; localY0=" + std::to_string(profile.baseY);
    desc += "; dataVersion=" + std::to_string(profile.dataVersion);
    desc += "; format=" + std::to_string(profile.formatVersion) +
            (profile.formatSubVersion >= 0 ? "." + std::to_string(profile.formatSubVersion) : std::string());

    std::vector<uint8_t> meta;
    {
        std::vector<uint8_t> np; nbtStr(np, name); nbtTag(meta, 8, "Name", np);
        std::vector<uint8_t> ap; nbtStr(ap, "SlimeFinder"); nbtTag(meta, 8, "Author", ap);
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
// Litematica's data-version breakpoints: v5 = 1.13.2..1.17.1 (min Y 0);
// v6 = 1.18..1.20.4; v7 = 1.20.5+. SubVersion is omitted before 1.19.2.
const ProjectionProfileRow kProjectionProfiles[] = {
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

struct ProjectionLayout {
    std::vector<int> selectedCx;
    std::vector<int> selectedCz;
    int pMinX = 0, pMaxX = 0, pMinZ = 0, pMaxZ = 0;
    int sqMinX = 0, sqMinZ = 0;
    int side = 0;
};

bool computeProjectionLayout(int64_t worldSeed, int afkBlockX, int afkBlockZ,
                             ProjectionLayout& out, std::string* err)
{
    out = ProjectionLayout{};
    const double px = static_cast<double>(afkBlockX) + 0.5;
    const double pz = static_cast<double>(afkBlockZ) + 0.5;
    const int cxMin = floorDiv(afkBlockX - kAfkRadius, 16) - 1;
    const int cxMax = floorDiv(afkBlockX + kAfkRadius, 16) + 1;
    const int czMin = floorDiv(afkBlockZ - kAfkRadius, 16) - 1;
    const int czMax = floorDiv(afkBlockZ + kAfkRadius, 16) + 1;
    out.pMinX = 0x7fffffff; out.pMaxX = -0x7fffffff;
    out.pMinZ = 0x7fffffff; out.pMaxZ = -0x7fffffff;
    for (int cz = czMin; cz <= czMax; ++cz) {
        for (int cx = cxMin; cx <= cxMax; ++cx) {
            if (!chunkTouchesCircle(cx, cz, px, pz, kAfkRadius)) continue;
            if (!SlimeEngine::isSlimeChunkJava(worldSeed, cx, cz)) continue;
            out.selectedCx.push_back(cx);
            out.selectedCz.push_back(cz);
            out.pMinX = std::min(out.pMinX, cx * 16);
            out.pMaxX = std::max(out.pMaxX, cx * 16 + 15);
            out.pMinZ = std::min(out.pMinZ, cz * 16);
            out.pMaxZ = std::max(out.pMaxZ, cz * 16 + 15);
        }
    }
    if (out.selectedCx.empty()) {
        if (err) *err = "128 格范围内没有史莱姆区块";
        return false;
    }
    const int bMinX = out.pMinX - 1, bMinZ = out.pMinZ - 1;
    const int bw = out.pMaxX - out.pMinX + 3;
    const int bd = out.pMaxZ - out.pMinZ + 3;
    out.side = std::max(bw, bd);
    out.sqMinX = bMinX - (out.side - bw) / 2;
    out.sqMinZ = bMinZ - (out.side - bd) / 2;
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

std::string slimeFarmProjectionFileName(const std::string& javaVersion,
                                        int64_t worldSeed,
                                        int placementX,
                                        int placementY,
                                        int placementZ)
{
    return "SlimeFinder-" + javaVersion + "-" + std::to_string(worldSeed) + "-" +
           std::to_string(placementX) + "-" + std::to_string(placementY) + "-" +
           std::to_string(placementZ) + ".litematic";
}

bool computeSlimeFarmProjectionPlacement(int64_t worldSeed,
                                         int afkBlockX,
                                         int afkBlockZ,
                                         const std::string& javaVersion,
                                         FarmProjectionPlacement* out,
                                         std::string* err)
{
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
    ProjectionLayout layout;
    if (!computeProjectionLayout(worldSeed, afkBlockX, afkBlockZ, layout, err)) return false;
    out->x = layout.sqMinX;
    out->y = profile.baseY;
    out->z = layout.sqMinZ;
    return true;
}

bool previewSlimeFarmProjection(int64_t worldSeed,
                                int afkBlockX,
                                int afkBlockZ,
                                const std::string& javaVersion,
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
    ProjectionLayout layout;
    if (!computeProjectionLayout(worldSeed, afkBlockX, afkBlockZ, layout, err)) {
        out->reasonCode = "no_slime_chunks";
        return false;
    }
    out->supported = true;
    out->selectedChunks = static_cast<int>(layout.selectedCx.size());
    out->portalCount = out->selectedChunks * 6;
    out->width = layout.side;
    out->depth = layout.side;
    out->height = kLayers;
    out->placement = {layout.sqMinX, profile.baseY, layout.sqMinZ};
    out->fileName = slimeFarmProjectionFileName(profile.label, worldSeed,
                                                out->placement.x, out->placement.y, out->placement.z);
    return true;
}

bool exportSlimeFarmProjection(int64_t worldSeed,
                               int afkBlockX,
                               int afkBlockZ,
                               const std::string& javaVersion,
                               const std::string& fillBlockIn,
                                   const std::string& outPath,
                                   FarmProjectionStats* stats,
                                   std::string* err)
{
    if (err) err->clear();
    FarmProjectionProfile profile;
    if (!farmProjectionProfileForJavaVersion(javaVersion, &profile)) {
        if (err) *err = "该 Java 版本暂不支持 Litematica 投影导出";
        return false;
    }
    std::string fillBlock = fillBlockIn.empty() ? "minecraft:white_stained_glass" : fillBlockIn;
    const bool fillIsAir = (fillBlock == "air" || fillBlock == "minecraft:air");
    if (fillIsAir) fillBlock = "air";

    // The AFK point is the center of the selected block. Result rows store the
    // integer block coordinate (cx*16+8 in chunk coordinates).
    const double px = static_cast<double>(afkBlockX) + 0.5;
    const double pz = static_cast<double>(afkBlockZ) + 0.5;

    std::vector<int> selectedCx;
    std::vector<int> selectedCz;
    const int cxMin = floorDiv(afkBlockX - kAfkRadius, 16) - 1;
    const int cxMax = floorDiv(afkBlockX + kAfkRadius, 16) + 1;
    const int czMin = floorDiv(afkBlockZ - kAfkRadius, 16) - 1;
    const int czMax = floorDiv(afkBlockZ + kAfkRadius, 16) + 1;
    for (int cz = czMin; cz <= czMax; ++cz) {
        for (int cx = cxMin; cx <= cxMax; ++cx) {
            if (!chunkTouchesCircle(cx, cz, px, pz, kAfkRadius)) continue;
            if (!SlimeEngine::isSlimeChunkJava(worldSeed, cx, cz)) continue;
            selectedCx.push_back(cx);
            selectedCz.push_back(cz);
        }
    }
    if (selectedCx.empty()) {
        if (err) *err = "128 格范围内没有史莱姆区块";
        return false;
    }

    int pMinX = 0x7fffffff, pMaxX = -0x7fffffff;
    int pMinZ = 0x7fffffff, pMaxZ = -0x7fffffff;
    for (size_t i = 0; i < selectedCx.size(); ++i) {
        pMinX = std::min(pMinX, selectedCx[i] * 16);
        pMaxX = std::max(pMaxX, selectedCx[i] * 16 + 15);
        pMinZ = std::min(pMinZ, selectedCz[i] * 16);
        pMaxZ = std::max(pMaxZ, selectedCz[i] * 16 + 15);
    }

    // Platform + one-block magma rim outside the selected platform union.
    const int bMinX = pMinX - 1, bMaxX = pMaxX + 1;
    const int bMinZ = pMinZ - 1, bMaxZ = pMaxZ + 1;
    const int bw = bMaxX - bMinX + 1;
    const int bd = bMaxZ - bMinZ + 1;
    std::vector<uint8_t> kind(static_cast<size_t>(bw) * bd, 0); // 0 fill,1 obsidian,2 magma
    for (size_t i = 0; i < selectedCx.size(); ++i) {
        for (int z = selectedCz[i] * 16; z < selectedCz[i] * 16 + 16; ++z) {
            for (int x = selectedCx[i] * 16; x < selectedCx[i] * 16 + 16; ++x) {
                kind[static_cast<size_t>(z - bMinZ) * bw + (x - bMinX)] = 1;
            }
        }
    }
    std::vector<uint8_t> kindCopy = kind;
    for (int z = 0; z < bd; ++z) {
        for (int x = 0; x < bw; ++x) {
            if (kindCopy[static_cast<size_t>(z) * bw + x] != 0) continue;
            bool touch = false;
            for (int dz = -1; dz <= 1 && !touch; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dz == 0) continue;
                    int xx = x + dx, zz = z + dz;
                    if (xx < 0 || zz < 0 || xx >= bw || zz >= bd) continue;
                    if (kindCopy[static_cast<size_t>(zz) * bw + xx] == 1) { touch = true; break; }
                }
            }
            if (touch) kind[static_cast<size_t>(z) * bw + x] = 2;
        }
    }

    // Outer square: take the smallest axis-aligned square enclosing platform+rim.
    const int side = std::max(bw, bd);
    const int extraX = side - bw;
    const int extraZ = side - bd;
    const int sqMinX = bMinX - extraX / 2;
    const int sqMinZ = bMinZ - extraZ / 2;
    const int width = side, depth = side;
    const int placementX = sqMinX;
    const int placementY = profile.baseY;
    const int placementZ = sqMinZ;

    std::vector<PaletteEntry> palette;
    const bool legacy112 = (profile.formatVersion <= 4);
    palette.push_back({"minecraft:air", {}});
    int idxFill = -1;
    if (!fillIsAir) {
        idxFill = static_cast<int>(palette.size());
        palette.push_back(legacy112 ? legacy112Entry(fillBlock) : PaletteEntry{fillBlock, {}});
    }
    const int idxObsidian = static_cast<int>(palette.size());
    palette.push_back(legacy112 ? PaletteEntry{"minecraft:obsidian", {}}
                                : PaletteEntry{"minecraft:obsidian", {}});
    const int idxMagma = static_cast<int>(palette.size());
    palette.push_back(legacy112 ? PaletteEntry{"minecraft:magma", {}}
                                : PaletteEntry{"minecraft:magma_block", {}});
    const int idxPortal = static_cast<int>(palette.size());
    palette.push_back(legacy112 ? PaletteEntry{"minecraft:portal", {}}
                                : PaletteEntry{"minecraft:nether_portal", {{"axis", "z"}}});
    const int idxCarpet = static_cast<int>(palette.size());
    palette.push_back(legacy112 ? PaletteEntry{"minecraft:carpet", {{"color", "white"}}}
                                : PaletteEntry{"minecraft:white_carpet", {}});

    const int volume = width * depth * kLayers;
    std::vector<uint8_t> states(static_cast<size_t>(volume), 0);
    auto at = [&](int x, int z, int y) -> uint8_t& {
        return states[static_cast<size_t>(y) * width * depth + static_cast<size_t>(z) * width + x];
    };

    // Bottom layer: fill outside, obsidian platform, magma rim.
    for (int z = 0; z < bd; ++z) {
        for (int x = 0; x < bw; ++x) {
            const uint8_t k = kind[static_cast<size_t>(z) * bw + x];
            int gx = bMinX + x, gz = bMinZ + z;
            int lx = gx - sqMinX, lz = gz - sqMinZ;
            if (lx < 0 || lz < 0 || lx >= width || lz >= depth) continue;
            if (k == 1) at(lx, lz, 0) = static_cast<uint8_t>(idxObsidian);
            else if (k == 2) at(lx, lz, 0) = static_cast<uint8_t>(idxMagma);
            else at(lx, lz, 0) = fillIsAir ? 0 : static_cast<uint8_t>(idxFill);
        }
    }

    // Strict six-door layout: every selected chunk gets doors at local
    // X = 0,3,6,9,12,15 regardless of adjacency (cross-chunk gaps may be 0).
    int portalCount = 0;
    for (size_t i = 0; i < selectedCx.size(); ++i) {
        const int cx = selectedCx[i], cz = selectedCz[i];
        const int chunkMinX = cx * 16;
        const int chunkMinZ = cz * 16;
        for (int wx = chunkMinX; wx <= chunkMinX + 15; ++wx) {
            if (((wx - chunkMinX) % 3) != 0) continue;
            const int lx = wx - sqMinX;
            if (lx < 0 || lx >= width) continue;
            // Portal interior 14 wide (Z) x 3 high, with 1-block side/top frames inside the chunk.
            for (int yy = 1; yy <= kPortalHeight; ++yy) {
                for (int wz = chunkMinZ + 1; wz <= chunkMinZ + 14; ++wz) {
                    int lz = wz - sqMinZ;
                    if (lz >= 0 && lz < depth) at(lx, lz, yy) = static_cast<uint8_t>(idxPortal);
                }
                int lz0 = chunkMinZ - sqMinZ;
                int lz1 = chunkMinZ + 15 - sqMinZ;
                if (lz0 >= 0 && lz0 < depth) at(lx, lz0, yy) = static_cast<uint8_t>(idxObsidian);
                if (lz1 >= 0 && lz1 < depth) at(lx, lz1, yy) = static_cast<uint8_t>(idxObsidian);
            }
            for (int wz = chunkMinZ; wz <= chunkMinZ + 15; ++wz) {
                int lz = wz - sqMinZ;
                if (lz < 0 || lz >= depth) continue;
                at(lx, lz, 4) = static_cast<uint8_t>(idxObsidian); // top frame
                at(lx, lz, 5) = static_cast<uint8_t>(idxCarpet);   // white carpet
            }
            ++portalCount;
        }
    }

    int totalBlocks = 0;
    for (uint8_t s : states) if (s != kPaletteAir) ++totalBlocks;

    if (!writeProjectionFile(outPath, palette, states, width, depth, totalBlocks,
                             static_cast<int>(selectedCx.size()), portalCount,
                             worldSeed, afkBlockX, afkBlockZ, placementX, placementY, placementZ,
                             profile, fillBlock, 0, err))
        return false;

    if (stats) {
        stats->selectedChunks = static_cast<int>(selectedCx.size());
        stats->portalCount = portalCount;
        stats->width = width;
        stats->depth = depth;
        stats->height = kLayers;
        stats->totalBlocks = totalBlocks;
        stats->placement = {placementX, placementY, placementZ};
        stats->profile = profile;
        std::ifstream f(std::filesystem::u8path(outPath), std::ios::binary | std::ios::ate);
        stats->fileBytes = f ? static_cast<int64_t>(f.tellg()) : 0;
    }
    return true;
}

} // namespace slime
