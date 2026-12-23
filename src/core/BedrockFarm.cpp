#include "core/BedrockFarm.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

#include "core/SpawnWeights.h"

namespace slime {
namespace {

int floorDiv16(int v)
{
    return v >= 0 ? v / 16 : -((-v + 15) / 16);
}

bool parseTwoNumbers(const std::string& label, int& major, int& minor)
{
    major = minor = 0;
    const char* p = label.c_str();
    while (*p && (*p < '0' || *p > '9')) ++p;
    if (!*p) return false;
    char* end = nullptr;
    major = static_cast<int>(std::strtol(p, &end, 10));
    if (end == p) return false;
    p = end;
    while (*p && (*p < '0' || *p > '9')) ++p;
    if (!*p) return false;
    minor = static_cast<int>(std::strtol(p, &end, 10));
    return end != p;
}

struct FarmChunk {
    int cx = 0;
    int cz = 0;
    double area = 0.0;   // area inside the fixed ring footprint
};

struct LayerInfo {
    int floorY = 0;
    int spawnY = 0;
    int sulfurChunks = 0;
    std::vector<std::pair<int, double>> chunks;   // farm-chunk index -> weighted area
};

} // namespace

BedrockFarmVersion BedrockFarmAnalyzer::parseVersion(const std::string& label)
{
    BedrockFarmVersion v;
    int major = 0, minor = 0;
    if (!parseTwoNumbers(label, major, minor)) return v;
    v.valid = true;
    v.hasNegativeY = (major > 1) || (major == 1 && minor >= 18);
    v.threeDimensionalBiomes = v.hasNegativeY;
    // Formal Bedrock 26.30 (26.30 release) is the first full release with sulfur cube.
    v.hasSulfurCube = major >= 26 && minor >= 30;
    return v;
}

bool BedrockFarmAnalyzer::chunkSimulated(int playerChunkX, int playerChunkZ, int chunkX,
                                         int chunkZ, int simDistance)
{
    if (simDistance <= 0) return true;
    const int dx = std::abs(chunkX - playerChunkX);
    const int dz = std::abs(chunkZ - playerChunkZ);
    return dx + dz <= simDistance - 1;
}

int BedrockFarmAnalyzer::spawnRadiusForSimDistance(int simDistance)
{
    return simDistance <= 4 ? 44 : 128;
}

bool BedrockFarmAnalyzer::checkerPortalAt(int worldX, int worldZ)
{
    // Bitwise parity is well-defined for negative coordinates too.
    return ((worldX + worldZ) & 1) == 0;
}

std::vector<int> BedrockFarmAnalyzer::layerFloorYs(const BedrockFarmVersion& ver)
{
    std::vector<int> out;
    if (!ver.valid) return out;
    if (ver.hasNegativeY) {
        // "棋盘多层式": floors -64,-60,...,-4 (16 layers). Portals at floorY+1
        // therefore top out at Y=-3, staying at or below the Bedrock Y=0
        // zombified-piglin portal-spawn boundary.
        for (int floorY = -64; floorY + 1 <= 0; floorY += 4) out.push_back(floorY);
    } else {
        // Pre-1.18 cannot host the new architecture (world bottom is Y=0);
        // keep the legacy 10-layer stack unchanged.
        for (int floorY = 0; floorY <= 36; floorY += 4) out.push_back(floorY);
    }
    return out;
}

BedrockFarmResult BedrockFarmAnalyzer::analyze(const BedrockFarmOptions& opt, const BiomeMap& biome,
                                               const std::function<bool(int, int)>& isSlime)
{
    BedrockFarmResult out;
    if (!biome.valid() || !isSlime) return out;
    const BedrockFarmVersion ver = parseVersion(opt.versionLabel);
    if (!ver.valid) return out;

    // Keep the caller's fixed footprint but never exceed the effective radius.
    const int maxR = spawnRadiusForSimDistance(opt.simDistance);
    const int outer = (std::max)(opt.innerRadius + 1, (std::min)(opt.outerRadius, maxR));
    const int inner = std::max(0, opt.innerRadius);
    if (outer <= inner) return out;

    // ---- fixed footprint: slime chunks intersecting the annulus ----
    const int chunkR = outer / 16 + 2;
    const int pcx = floorDiv16(opt.centerX);
    const int pcz = floorDiv16(opt.centerZ);
    std::vector<FarmChunk> chunks;
    for (int dz = -chunkR; dz <= chunkR; ++dz) {
        for (int dx = -chunkR; dx <= chunkR; ++dx) {
            const int cx = pcx + dx, cz = pcz + dz;
            if (!isSlime(cx, cz)) continue;
            // 16x16 footprint; 8x8 samples give the ring-clipped area (4 blocks^2 each).
            int inside = 0;
            for (int sz = 0; sz < 8; ++sz) {
                for (int sx = 0; sx < 8; ++sx) {
                    const double bx = cx * 16 + sx * 2 + 1;
                    const double bz = cz * 16 + sz * 2 + 1;
                    const double ddx = bx - opt.centerX;
                    const double ddz = bz - opt.centerZ;
                    const double d2 = ddx * ddx + ddz * ddz;
                    if (d2 >= static_cast<double>(inner) * inner &&
                        d2 <= static_cast<double>(outer) * outer)
                        ++inside;
                }
            }
            if (inside > 0)
                chunks.push_back(FarmChunk{ cx, cz, static_cast<double>(inside) * 4.0 });
        }
    }
    if (chunks.empty()) return out;

    // ---- layers: 4-block pitch (3 air blocks) ----
    // 1.18+: 棋盘多层式, floors -64..-4 (16 layers), portals at floorY+1.
    // <1.18: legacy 10-layer stack, floors 0..36.
    std::vector<LayerInfo> layers;
    const std::vector<int> floorYs = layerFloorYs(ver);
    for (int floorY : floorYs) {
        LayerInfo li;
        li.floorY = floorY;
        li.spawnY = floorY + 1;
        layers.push_back(std::move(li));
    }
    out.layers = static_cast<int>(layers.size());
    if (out.layers <= 0) return out;
    out.architectureId = ver.hasNegativeY ? "checker_layered" : "classic_layered";
    out.architectureName = ver.hasNegativeY ? "棋盘多层式" : "旧版多层式";
    out.layerPitch = 4;
    out.lowestFloorY = layers.front().floorY;
    out.highestFloorY = layers.back().floorY;
    out.lowestPortalY = layers.front().spawnY;
    out.highestPortalY = layers.back().spawnY;

    for (auto& layer : layers) {
        for (size_t ci = 0; ci < chunks.size(); ++ci) {
            const auto& fc = chunks[ci];
            const int bx = fc.cx * 16 + 8;
            const int bz = fc.cz * 16 + 8;
            // 1.18 之前 Bedrock 群系生成与 Java 不一致；本项目没有独立旧版
            // Bedrock 群系基准，因此只按 slime chunk 计，不把 Java 3D 群系误用过来。
            double w = 1.0;
            int biomeId = -1;
            if (ver.threeDimensionalBiomes) {
                biomeId = biome.biomeAtY(bx, layer.spawnY, bz, 4);
                if (biomeId < 0) continue;
                w = spawnWeight(biomeId, Platform::Bedrock);
                if (w <= 0.0) continue;
            }
            double p = 1.0;
            if (ver.hasSulfurCube && biomeId >= 0 &&
                std::string(BiomeMap::nameFor(biomeId)) == "sulfur_caves") {
                // Formal 26.30+ Bedrock sulfur caves: sulfur cube weight 150 vs slime 100.
                p = 100.0 / (100.0 + 150.0);
                ++layer.sulfurChunks;
            }
            layer.chunks.emplace_back(static_cast<int>(ci), fc.area * w * p);
        }
        if (!layer.chunks.empty()) ++out.validLayers;
        out.sulfurLayers += layer.sulfurChunks > 0 ? 1 : 0;
    }
    if (out.validLayers == 0) return out;   // no spawnable layer: invalid candidate

    const auto eval = [&](int px, int py, int pz, int& activeLayers) {
        const int playerCx = floorDiv16(px);
        const int playerCz = floorDiv16(pz);
        const double inner2 = static_cast<double>(inner) * inner;
        const double outer2 = static_cast<double>(outer) * outer;
        double total = 0.0;
        int active = 0;
        for (const auto& layer : layers) {
            if (layer.chunks.empty()) continue;
            bool layerActive = false;
            for (const auto& [ci, weightedArea] : layer.chunks) {
                const auto& fc = chunks[static_cast<size_t>(ci)];
                if (!chunkSimulated(playerCx, playerCz, fc.cx, fc.cz, opt.simDistance)) continue;
                const double dx = fc.cx * 16.0 + 8.0 - px;
                const double dz = fc.cz * 16.0 + 8.0 - pz;
                const double dy = static_cast<double>(layer.spawnY - py);
                const double d2 = dx * dx + dy * dy + dz * dz;
                if (d2 < inner2 || d2 > outer2) continue;
                total += weightedArea;
                layerActive = true;
            }
            if (layerActive) ++active;
        }
        activeLayers = active;
        return total;
    };

    // Coarse AFK search around the fixed farm center, then refine near the best.
    const int span = (std::min)(64, outer);
    const int step = 16;
    int bestX = opt.centerX, bestZ = opt.centerZ, bestY = layers.front().spawnY;
    int bestActive = 0;
    double bestTotal = -1.0;
    for (const auto& layer : layers) {
        for (int dz = -span; dz <= span; dz += step) {
            for (int dx = -span; dx <= span; dx += step) {
                const int px = opt.centerX + dx;
                const int pz = opt.centerZ + dz;
                int active = 0;
                const double t = eval(px, layer.spawnY, pz, active);
                if (t > bestTotal + 1e-9) {
                    bestTotal = t;
                    bestActive = active;
                    bestX = px;
                    bestY = layer.spawnY;
                    bestZ = pz;
                }
            }
        }
    }
    if (bestTotal < 0.0) return out;

    const int fine = 8;
    for (int sy = -24; sy <= 24; sy += 4) {
        const int py = bestY + sy;
        for (int sz = -fine; sz <= fine; sz += 2) {
            for (int sx = -fine; sx <= fine; sx += 2) {
                const int px = bestX + sx;
                const int pz = bestZ + sz;
                int active = 0;
                const double t = eval(px, py, pz, active);
                if (t > bestTotal + 1e-9) {
                    bestTotal = t;
                    bestActive = active;
                    bestX = px;
                    bestY = py;
                    bestZ = pz;
                }
            }
        }
    }

    out.valid = true;
    out.afkX = bestX;
    out.afkY = bestY;
    out.afkZ = bestZ;
    out.activeLayers = bestActive;
    out.totalEfficiency = bestTotal;
    out.averageEfficiency = bestTotal / static_cast<double>(out.layers);
    return out;
}

} // namespace slime
