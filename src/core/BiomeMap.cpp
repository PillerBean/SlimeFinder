// v3.5.2（任务 2/3 的公共底座）：群系地图 —— 实现（cubiomes，MIT）
#include "core/BiomeMap.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

extern "C" {
#include "generator.h"
}

namespace slime {
namespace {

struct BiomeColorEntry {
    int id;
    const char* name;
    uint32_t rgb;
};

#include "core/BiomePalette.inc"

// v3.14.2：cubiomes 的变异群系使用 base+128 规则，旧调色板部分历史 ID 不匹配
// （例如 140 被标成 dark_forest_hills，160/163/165 缺失）。这些 override 优先于旧表，
// 否则高版本地图会把 ice_spikes/old_growth_* 显示成错误名称，甚至「未知群系」。
struct BiomeOverride {
    int id;
    const char* name;
    uint32_t rgb;
};
const BiomeOverride kBiomeOverrides[] = {
    { 140, "ice_spikes", 0xDFF2FA },
    { 149, "modified_jungle", 0x2C7A3F },
    { 151, "modified_jungle_edge", 0x3F8A50 },
    { 155, "old_growth_birch_forest", 0x5E9A5A },
    { 156, "tall_birch_hills", 0x548E52 },
    { 157, "dark_forest_hills", 0x2A5B3A },
    { 158, "snowy_taiga_mountains", 0x4C7C7A },
    { 160, "old_growth_spruce_taiga", 0x3F6B4A },
    { 161, "giant_spruce_taiga_hills", 0x37603F },
    { 162, "windswept_gravelly_hills", 0xA8A8A8 },
    { 163, "windswept_savanna", 0xC9A75B },
    { 164, "shattered_savanna_plateau", 0xBF9C4E },
    { 165, "eroded_badlands", 0xD98B45 },
    { 166, "modified_wooded_badlands_plateau", 0xB5763A },
    { 167, "modified_badlands_plateau", 0xCC7F3D },
};
const int kBiomeOverrideCount = (int)(sizeof(kBiomeOverrides) / sizeof(kBiomeOverrides[0]));

// 版本表（cubiomes 枚举值只在 .cpp 内出现，避免把 C 头暴露给 GUI）
struct VersionRow {
    int id;
    const char* label;
    int mc;
};

const VersionRow kVersions[] = {
    // v3.14.1：更新到 2026 正式版命名（Minecraft 26.x，2026-03 起 Java 版本号改为年份.次版本）。
    // 26.3 为当前正式版；26.4 尚未正式发布，暂不加入。旧 id 保持不变以兼容已有 config.json。
    { 34, "26.3",    MC_26_3 },
    { 33, "26.2",    MC_26_2 },
    { 32, "26.1",    MC_26_1 },
    { 31, "1.21.11", MC_1_21_11 },
    { 30, "1.21.9",  MC_1_21_9 },
    { 29, "1.21.6",  MC_1_21_6 },
    { 28, "1.21.5",  MC_1_21_5 },
    { 27, "1.21.4",  MC_1_21_4 },   // 旧 id 27 = 1.21 WD；同一枚举，仅更新显示名
    { 0,  "1.21.3",  MC_1_21_3 },
    { 1,  "1.21.1",  MC_1_21_1 },
    { 2,  "1.20.6",  MC_1_20_6 },
    { 3,  "1.19.4",  MC_1_19_4 },
    { 4,  "1.19.2",  MC_1_19_2 },
    { 5,  "1.18.2",  MC_1_18_2 },
    { 6,  "1.17.1",  MC_1_17_1 },
    { 7,  "1.16.5",  MC_1_16_5 },
    { 8,  "1.16.1",  MC_1_16_1 },
    { 9,  "1.15.2",  MC_1_15_2 },
    { 10, "1.14.4",  MC_1_14_4 },
    { 11, "1.13.2",  MC_1_13_2 },
    { 12, "1.12.2",  MC_1_12_2 },
    { 13, "1.11.2",  MC_1_11_2 },
    { 14, "1.10.2",  MC_1_10_2 },
    { 15, "1.9.4",   MC_1_9_4 },
    { 16, "1.8.9",   MC_1_8_9 },
    { 17, "1.7.10",  MC_1_7_10 },
    { 18, "1.6.4",   MC_1_6_4 },
    { 19, "1.5.2",   MC_1_5_2 },
    { 20, "1.4.7",   MC_1_4_7 },
    { 21, "1.3.2",   MC_1_3_2 },
    { 22, "1.2.5",   MC_1_2_5 },
    { 23, "1.1",     MC_1_1_0 },
    { 24, "1.0",     MC_1_0_0 },
    { 25, "Beta 1.8", MC_B1_8 },
    { 26, "Beta 1.7", MC_B1_7 },
};const int kVersionCount = static_cast<int>(sizeof(kVersions) / sizeof(kVersions[0]));

const VersionRow* rowForId(int id)
{
    for (int i = 0; i < kVersionCount; ++i)
        if (kVersions[i].id == id) return &kVersions[i];
    return nullptr;
}

constexpr int kSurfaceY = 63; // 地表附近的群系（cubiomes 对 1.18+ 用 y 选择垂直层）

// 方块坐标 → 采样格坐标（scale>1 时 cubiomes 期望 biome/格坐标，y 也是 1:4）
inline int cellCoord(int block, int scale)
{
    if (scale <= 1) return block;
    return block >= 0 ? block / scale : -((-block + scale - 1) / scale);
}
inline int cellY(int scale) { return scale <= 1 ? kSurfaceY : (kSurfaceY >> 2); }

// Curated Overworld single-biome candidates. IDs follow cubiomes; the min
// version fields are the first Java release where that biome can be selected.
// Labels are bilingual (canonical English + 中文) because biome names are not
// in the QML i18n catalogue. Order is roughly classic -> newer.
struct SingleBiomeDef {
    int id;
    const char* name;
    const char* label;
    int minMajor, minMinor, minPatch;
};
const SingleBiomeDef kSingleBiomeDefs[] = {
    { 0, "ocean", "ocean · 海洋", 1, 0, 0 },
    { 1, "plains", "plains · 平原", 1, 0, 0 },
    { 2, "desert", "desert · 沙漠", 1, 0, 0 },
    { 3, "mountains", "mountains/windswept_hills · 山地/风袭丘陵", 1, 0, 0 },
    { 4, "forest", "forest · 森林", 1, 0, 0 },
    { 5, "taiga", "taiga · 针叶林", 1, 0, 0 },
    { 6, "swamp", "swamp · 沼泽", 1, 0, 0 },
    { 7, "river", "river · 河流", 1, 0, 0 },
    { 10, "frozen_ocean", "frozen_ocean · 冻洋", 1, 0, 0 },
    { 11, "frozen_river", "frozen_river · 冻河", 1, 0, 0 },
    { 12, "snowy_tundra", "snowy_tundra/snowy_plains · 雪原", 1, 0, 0 },
    { 13, "snowy_mountains", "snowy_mountains · 雪山", 1, 0, 0 },
    { 14, "mushroom_fields", "mushroom_fields · 蘑菇岛", 1, 0, 0 },
    { 15, "mushroom_field_shore", "mushroom_field_shore · 蘑菇岛岸", 1, 0, 0 },
    { 16, "beach", "beach · 沙滩", 1, 0, 0 },
    { 17, "desert_hills", "desert_hills · 沙漠丘陵", 1, 0, 0 },
    { 18, "wooded_hills", "wooded_hills · 繁茂丘陵", 1, 0, 0 },
    { 19, "taiga_hills", "taiga_hills · 针叶林丘陵", 1, 0, 0 },
    { 20, "mountain_edge", "mountain_edge · 山地边缘", 1, 0, 0 },
    { 21, "jungle", "jungle · 丛林", 1, 0, 0 },
    { 22, "jungle_hills", "jungle_hills · 丛林丘陵", 1, 0, 0 },
    { 23, "jungle_edge", "jungle_edge · 丛林边缘", 1, 0, 0 },
    { 24, "deep_ocean", "deep_ocean · 深海", 1, 0, 0 },
    { 25, "stone_shore", "stone_shore · 石岸", 1, 0, 0 },
    { 26, "snowy_beach", "snowy_beach · 雪滩", 1, 0, 0 },
    { 27, "birch_forest", "birch_forest · 桦木森林", 1, 0, 0 },
    { 28, "birch_forest_hills", "birch_forest_hills · 桦木森林丘陵", 1, 0, 0 },
    { 29, "dark_forest", "dark_forest · 黑森林", 1, 0, 0 },
    { 30, "snowy_taiga", "snowy_taiga · 积雪针叶林", 1, 0, 0 },
    { 31, "snowy_taiga_hills", "snowy_taiga_hills · 积雪针叶林丘陵", 1, 0, 0 },
    { 32, "giant_tree_taiga", "giant_tree_taiga · 巨型针叶林", 1, 0, 0 },
    { 33, "giant_tree_taiga_hills", "giant_tree_taiga_hills · 巨型针叶林丘陵", 1, 0, 0 },
    { 34, "wooded_mountains", "wooded_mountains · 繁茂山地", 1, 0, 0 },
    { 35, "savanna", "savanna · 热带草原", 1, 0, 0 },
    { 36, "savanna_plateau", "savanna_plateau · 热带高原", 1, 0, 0 },
    { 37, "badlands", "badlands · 恶地", 1, 0, 0 },
    { 38, "wooded_badlands_plateau", "wooded_badlands_plateau · 繁茂恶地高原", 1, 0, 0 },
    { 39, "badlands_plateau", "badlands_plateau · 恶地高原", 1, 0, 0 },
    { 129, "sunflower_plains", "sunflower_plains · 向日葵平原", 1, 0, 0 },
    { 132, "flower_forest", "flower_forest · 繁花森林", 1, 0, 0 },
    { 44, "warm_ocean", "warm_ocean · 暖水海洋", 1, 13, 0 },
    { 45, "lukewarm_ocean", "lukewarm_ocean · 温水海洋", 1, 13, 0 },
    { 46, "cold_ocean", "cold_ocean · 冷水海洋", 1, 13, 0 },
    { 47, "deep_warm_ocean", "deep_warm_ocean · 暖水深海", 1, 13, 0 },
    { 48, "deep_lukewarm_ocean", "deep_lukewarm_ocean · 温水深海", 1, 13, 0 },
    { 49, "deep_cold_ocean", "deep_cold_ocean · 冷水深海", 1, 13, 0 },
    { 50, "deep_frozen_ocean", "deep_frozen_ocean · 冻洋深海", 1, 13, 0 },
    { 168, "bamboo_jungle", "bamboo_jungle · 竹林", 1, 14, 0 },
    { 169, "bamboo_jungle_hills", "bamboo_jungle_hills · 竹林丘陵", 1, 14, 0 },
    { 174, "dripstone_caves", "dripstone_caves · 溶洞", 1, 18, 0 },
    { 175, "lush_caves", "lush_caves · 繁茂洞穴", 1, 18, 0 },
    { 177, "meadow", "meadow · 草甸", 1, 18, 0 },
    { 178, "grove", "grove · 雪林", 1, 18, 0 },
    { 179, "snowy_slopes", "snowy_slopes · 积雪山坡", 1, 18, 0 },
    { 180, "jagged_peaks", "jagged_peaks · 尖峭山峰", 1, 18, 0 },
    { 181, "frozen_peaks", "frozen_peaks · 冰封山峰", 1, 18, 0 },
    { 182, "stony_peaks", "stony_peaks · 裸岩山峰", 1, 18, 0 },
    { 183, "deep_dark", "deep_dark · 深暗之域", 1, 19, 0 },
    { 184, "mangrove_swamp", "mangrove_swamp · 红树林沼泽", 1, 19, 0 },
    { 185, "cherry_grove", "cherry_grove · 樱花树林", 1, 20, 0 },
    { 186, "pale_garden", "pale_garden · 苍白花园", 1, 21, 4 },
    { 187, "sulfur_caves", "sulfur_caves · 硫磺洞穴", 26, 2, 0 },
    { 188, "dappled_forest", "dappled_forest · 斑驳森林", 26, 2, 0 },
};

bool versionAtLeast(const VersionRow* row, int major, int minor, int patch)
{
    if (!row) return false;
    int a = 0, b = 0, c = 0;
    const int n = std::sscanf(row->label, "%d.%d.%d", &a, &b, &c);
    if (n < 2) return false; // Beta labels are not supported here
    if (a != major) return a > major;
    if (b != minor) return b > minor;
    return c >= patch;
}


} // namespace

struct BiomeMap::Impl {
    Generator g{};
    bool ready = false;
    uint32_t flags = 0;
};

const std::vector<JavaVersionOption>& javaVersionOptions()
{
    static const std::vector<JavaVersionOption> opts = [] {
        std::vector<JavaVersionOption> v;
        for (int i = 0; i < kVersionCount; ++i)
            v.push_back(JavaVersionOption{ kVersions[i].id, kVersions[i].label, kVersions[i].mc });
        return v;
    }();
    return opts;
}

int defaultJavaVersionId()
{
    return kVersions[0].id; // 26.3
}

// v3.19.x（strict-ring-gpu）：GPU 群系权重只支持 Java 1.18+ multi-noise（cubiomes MC_1_18 起）。
bool gpuBiomeWeightSupportedForVersion(int versionId) noexcept
{
    const VersionRow* row = rowForId(versionId);
    return row != nullptr && row->mc >= MC_1_18;
}

const char* worldGenTypeId(WorldGenType type)
{
    switch (type) {
    case WorldGenType::LargeBiomes: return "large_biomes";
    case WorldGenType::SingleBiome: return "single_biome";
    case WorldGenType::DefaultOrAmplified:
    default: return "default_or_amplified";
    }
}

bool worldGenTypeFromId(const std::string& id, WorldGenType* out)
{
    WorldGenType t;
    if (id == "default_or_amplified" || id == "default" || id == "amplified")
        t = WorldGenType::DefaultOrAmplified;
    else if (id == "large_biomes" || id == "large")
        t = WorldGenType::LargeBiomes;
    else if (id == "single_biome" || id == "single")
        t = WorldGenType::SingleBiome;
    else
        return false;
    if (out) *out = t;
    return true;
}

std::string worldGenKey(const WorldGenOptions& wg)
{
    std::string key = worldGenTypeId(wg.type);
    if (wg.type == WorldGenType::SingleBiome)
        key += ":" + std::to_string(wg.singleBiomeId);
    return key;
}

bool isWorldGenSupportedForVersion(int versionId, WorldGenType type)
{
    const VersionRow* row = rowForId(versionId);
    if (!row) return false;
    switch (type) {
    case WorldGenType::DefaultOrAmplified: return true;
    case WorldGenType::LargeBiomes: return versionAtLeast(row, 1, 3, 0);
    case WorldGenType::SingleBiome: return versionAtLeast(row, 1, 13, 0);
    default: return false;
    }
}

std::vector<SingleBiomeChoice> singleBiomeChoicesForVersion(int versionId)
{
    std::vector<SingleBiomeChoice> out;
    const VersionRow* row = rowForId(versionId);
    if (!row || !versionAtLeast(row, 1, 13, 0)) return out;
    for (const auto& d : kSingleBiomeDefs) {
        if (!versionAtLeast(row, d.minMajor, d.minMinor, d.minPatch)) continue;
        out.push_back(SingleBiomeChoice{d.id, d.name, d.label,
                                        d.minMajor, d.minMinor, d.minPatch});
    }
    return out;
}

bool isSingleBiomeValidForVersion(int versionId, int biomeId)
{
    for (const auto& c : singleBiomeChoicesForVersion(versionId))
        if (c.id == biomeId) return true;
    return false;
}

const char* singleBiomeChoiceName(int versionId, int biomeId)
{
    for (const auto& c : singleBiomeChoicesForVersion(versionId))
        if (c.id == biomeId) return c.name;
    return "";
}

bool isJavaVersion118OrLater(int versionId)
{
    // 与 HeightRefiner::afkBaseYForVersion 同一标签口径：1.18+ 世界最低层 -64，
    // 更早版本为 0。Beta 标签（"Beta 1.8"）无法解析主/次版本 → 视为不支持。
    const VersionRow* row = rowForId(versionId);
    if (!row) return false;
    int major = 0;
    int minor = 0;
    if (std::sscanf(row->label, "%d.%d", &major, &minor) != 2) return false;
    return major > 1 || (major == 1 && minor >= 18);
}

BiomeMap::~BiomeMap()
{
    reset();
}

void BiomeMap::reset()
{
    std::lock_guard<std::mutex> lk(m_mu);
    delete m_impl;
    m_impl = nullptr;
    m_valid = false;
    m_worldGen = WorldGenOptions{};
}

bool BiomeMap::init(int versionId, int64_t seed, WorldGenOptions worldGen)
{
    reset();
    const VersionRow* row = rowForId(versionId);
    if (!row) {
        std::fprintf(stderr, "[群系] 不支持的版本 id=%d\n", versionId);
        return false;
    }
    if (!isWorldGenSupportedForVersion(versionId, worldGen.type)) {
        std::fprintf(stderr, "[群系] 版本 Java %s 不支持世界类型 %s\n", row->label,
                     worldGenTypeId(worldGen.type));
        return false;
    }
    if (worldGen.type == WorldGenType::SingleBiome &&
        !isSingleBiomeValidForVersion(versionId, worldGen.singleBiomeId)) {
        std::fprintf(stderr, "[群系] 单一群系 id=%d 不适用于 Java %s\n",
                     worldGen.singleBiomeId, row->label);
        return false;
    }
    std::lock_guard<std::mutex> lk(m_mu);
    m_impl = new Impl();
    if (worldGen.type != WorldGenType::SingleBiome) {
        m_impl->flags = (worldGen.type == WorldGenType::LargeBiomes) ? LARGE_BIOMES : 0u;
        setupGenerator(&m_impl->g, row->mc, m_impl->flags);
        applySeed(&m_impl->g, DIM_OVERWORLD, static_cast<uint64_t>(seed));
    }
    m_impl->ready = true;
    m_valid = true;
    m_versionId = versionId;
    m_seed = seed;
    m_worldGen = worldGen;
    std::fprintf(stderr, "[群系] 初始化：Java %s（cubiomes mc=%d）种子=%lld 世界类型=%s%s\n",
                 row->label, row->mc, static_cast<long long>(seed),
                 worldGenTypeId(worldGen.type),
                 worldGen.type == WorldGenType::SingleBiome ? " (fixed biome)" : "");
    return true;
}

int BiomeMap::biomeAtY(int blockX, int blockY, int blockZ, int scale) const
{
    if (!m_valid || !m_impl || !m_impl->ready) return -1;
    if (m_worldGen.type == WorldGenType::SingleBiome) return m_worldGen.singleBiomeId;
    const int s = (scale == 1 || scale == 4 || scale == 16 || scale == 64) ? scale : 4;
    const int y = (s == 1) ? blockY : (blockY >= 0 ? blockY / 4 : -(((-blockY) + 3) / 4));
    std::lock_guard<std::mutex> lk(m_mu);
    return getBiomeAt(&m_impl->g, s, cellCoord(blockX, s), y, cellCoord(blockZ, s));
}

int BiomeMap::biomeAt(int blockX, int blockZ, int scale) const
{
    if (!m_valid || !m_impl || !m_impl->ready) return -1;
    if (m_worldGen.type == WorldGenType::SingleBiome) return m_worldGen.singleBiomeId;
    const int s = (scale == 1 || scale == 4 || scale == 16 || scale == 64) ? scale : 4;
    std::lock_guard<std::mutex> lk(m_mu);
    const int id = getBiomeAt(&m_impl->g, s, cellCoord(blockX, s), cellY(s), cellCoord(blockZ, s));
    return id;
}

bool BiomeMap::genArea(int scale, int blockX, int blockZ, int wCells, int hCells, std::vector<int>& out) const
{
    return genAreaAtY(scale, blockX, kSurfaceY, blockZ, wCells, hCells, out);
}

bool BiomeMap::genAreaAtY(int scale, int blockX, int blockY, int blockZ, int wCells, int hCells,
                          std::vector<int>& out) const
{
    out.clear();
    if (wCells <= 0 || hCells <= 0) return false;
    if (!m_valid || !m_impl || !m_impl->ready) return false;
    if (m_worldGen.type == WorldGenType::SingleBiome) {
        out.assign(static_cast<size_t>(wCells) * hCells, m_worldGen.singleBiomeId);
        return true;
    }
    const int s = (scale == 1 || scale == 4 || scale == 16 || scale == 64) ? scale : 4;
    Range r;
    r.scale = s;
    r.x = cellCoord(blockX, s);
    r.z = cellCoord(blockZ, s);
    r.sx = wCells;
    r.sz = hCells;
    r.y = (s == 1) ? blockY
                   : (blockY >= 0 ? blockY / s : -(((-blockY) + s - 1) / s));
    r.sy = 1;
    out.assign(static_cast<size_t>(wCells) * hCells, 0);

    // v3.5.12：1.18+ 的群系直接由噪声采样得到，Generator 里没有堆分配，
    // 因此可以每线程各建一个生成器、按行带并行（1:4 的 13 万格从 ~400ms 降到 ~70ms）。
    // 1.17 及更早是图层链，图层自带堆缓冲，不能跨线程复用同一个生成器，保持串行。
    int mc = 0;
    int64_t seed = 0;
    uint32_t flags = 0;
    {
        std::lock_guard<std::mutex> lk(m_mu);
        if (!m_valid || !m_impl || !m_impl->ready) return false;
        mc = m_impl->g.mc;
        seed = m_seed;
        flags = m_impl->flags;
    }
    int bands = 1;
    const long long cells = static_cast<long long>(wCells) * hCells;
    if (mc >= MC_1_18 && cells >= 1024 && hCells >= 32) bands = (std::min)(16, (std::max)(2, hCells / 12));
    if (bands <= 1) {
        std::lock_guard<std::mutex> lk(m_mu);
        if (!m_valid || !m_impl || !m_impl->ready) return false;
        int* cache = allocCache(&m_impl->g, r);
        if (!cache) return false;
        const int err = genBiomes(&m_impl->g, cache, r);
        if (err != 0) {
            free(cache);
            return false;
        }
        std::copy(cache, cache + static_cast<size_t>(wCells) * hCells, out.begin());
        free(cache);
        return true;
    }
    bool ok = true;
#pragma omp parallel for schedule(static) num_threads(bands)
    for (int b = 0; b < bands; ++b) {
        const int z0 = static_cast<int>(static_cast<long long>(hCells) * b / bands);
        const int z1 = static_cast<int>(static_cast<long long>(hCells) * (b + 1) / bands);
        if (z1 <= z0) continue;
        Generator local;
        setupGenerator(&local, mc, flags);
        applySeed(&local, DIM_OVERWORLD, static_cast<uint64_t>(seed));
        Range br = r;
        br.z = r.z + z0;
        br.sz = z1 - z0;
        int* cache = allocCache(&local, br);
        if (!cache) {
            ok = false;
            continue;
        }
        if (genBiomes(&local, cache, br) != 0) {
            free(cache);
            ok = false;
            continue;
        }
        for (int zz = 0; zz < br.sz; ++zz)
            std::copy(cache + static_cast<size_t>(zz) * wCells, cache + static_cast<size_t>(zz + 1) * wCells,
                      out.begin() + static_cast<size_t>(z0 + zz) * wCells);
        free(cache);
    }
    return ok;
}

uint32_t BiomeMap::colorFor(int biomeId)
{
    for (int i = 0; i < kBiomeOverrideCount; ++i)
        if (kBiomeOverrides[i].id == biomeId) return kBiomeOverrides[i].rgb;
    for (int i = 0; i < kBiomePaletteSize; ++i)
        if (kBiomePalette[i].id == biomeId) return kBiomePalette[i].rgb;
    // v3.6.7：未收录的 ID 用「按 id 散列」的稳定配色 —— 不同群系颜色不同，
    //   不再全部糊成同一种灰（用户反馈：部分群系显示 unknown、颜色也分不出）。
    if (biomeId < 0) return 0x2A2A2A;   // 未知/越界
    const uint32_t h = static_cast<uint32_t>(biomeId) * 2654435761u;
    const int r = 70 + static_cast<int>((h >> 8) % 150);
    const int g = 90 + static_cast<int>((h >> 16) % 130);
    const int b = 70 + static_cast<int>((h >> 24) % 150);
    return (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

const char* BiomeMap::nameFor(int biomeId)
{
    for (int i = 0; i < kBiomeOverrideCount; ++i)
        if (kBiomeOverrides[i].id == biomeId) return kBiomeOverrides[i].name;
    for (int i = 0; i < kBiomePaletteSize; ++i)
        if (kBiomePalette[i].id == biomeId) return kBiomePalette[i].name;
    return "unknown";
}

const char* BiomeMap::labelForVersionId(int versionId)
{
    const VersionRow* row = rowForId(versionId);
    return row ? row->label : "?";
}

// ---------------------------------------------------------------------------
// v3.5.13：按需采样的群系权重网格（严格 1 格统计用）
// ---------------------------------------------------------------------------

bool BiomeWeightGrid::init(const BiomeMap* map, Platform platform, int scale, int blockX, int blockZ,
                           int wCells, int hCells, int blockY)
{
    m_ok = false;
    m_map = nullptr;
    m_gw = m_gh = 0;
    m_samples = 0;
    m_w.clear();
    if (!map || !map->valid() || wCells <= 0 || hCells <= 0) return false;
    m_scale = (scale == 1 || scale == 4 || scale == 16 || scale == 64) ? scale : 4;
    m_platform = platform;
    m_blockY = blockY;
    m_cx0 = cellCoord(blockX, m_scale);
    m_cz0 = cellCoord(blockZ, m_scale);
    m_gw = wCells;
    m_gh = hCells;
    m_w.assign(static_cast<size_t>(wCells) * hCells, -1.0f);
    m_map = map;
    m_ok = true;
    return true;
}

double BiomeWeightGrid::weightAt(int blockX, int blockZ) const
{
    if (!m_ok || !m_map) return 1.0;
    const int ix = cellCoord(blockX, m_scale) - m_cx0;
    const int iz = cellCoord(blockZ, m_scale) - m_cz0;
    if (ix < 0 || iz < 0 || ix >= m_gw || iz >= m_gh) return 1.0;
    float& slot = m_w[static_cast<size_t>(iz) * m_gw + ix];
    if (slot < 0.0f) {
        // 与 genArea 完全同一坐标：格子 (cx,cz) 的采样点就是 (cx*scale, cz*scale)
        const int id = m_map->biomeAtY((m_cx0 + ix) * m_scale, m_blockY,
                                       (m_cz0 + iz) * m_scale, m_scale);
        slot = static_cast<float>(slime::spawnWeight(id, m_platform));
        ++m_samples;
    }
    return static_cast<double>(slot);
}

} // namespace slime
