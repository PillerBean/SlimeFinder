// v3.15.2：多人农场挂机点（工具人）模型与后处理优化器实现。
//
// 目标格按 16×16 区块掩码存储；所有几何判定都是逐 1×1 格的 3D 距离，
// 同层（ΔY 固定）时球体与刷怪平台层的交是圆，因此评估/贪心收益都只需按区块做位运算。
//
// 确定性：候选网格、目标区块顺序、贪心/收尾顺序全部固定，同输入同输出。

#include "core/MultiFarmTools.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace slime {
namespace {

constexpr int kChunkSide = 16;
constexpr int kToolCell = 128;  // 挂机点空间哈希格边长（block）

using Mask = std::array<uint64_t, 4>;

int floorDiv(int a, int b)
{
    const int q = a / b;
    const int r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
}

int ceilDiv(int a, int b)
{
    return -floorDiv(-a, b);
}

int64_t chunkKey(int cx, int cz)
{
    return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
}

int64_t cellKey(int x, int z)
{
    return (static_cast<int64_t>(floorDiv(x, kToolCell)) << 32) ^
           static_cast<uint32_t>(floorDiv(z, kToolCell));
}

// 非负整数平方根（向下取整）。
int isqrtNonNeg(int64_t v)
{
    if (v <= 0) return 0;
    int r = static_cast<int>(std::sqrt(static_cast<double>(v)));
    while (static_cast<int64_t>(r) * r > v) --r;
    while (static_cast<int64_t>(r + 1) * (r + 1) <= v) ++r;
    return r;
}

void maskClear(Mask& m)
{
    m = Mask{ 0, 0, 0, 0 };
}

void maskOr(Mask& dst, const Mask& src)
{
    dst[0] |= src[0];
    dst[1] |= src[1];
    dst[2] |= src[2];
    dst[3] |= src[3];
}

void maskAnd(Mask& dst, const Mask& src)
{
    dst[0] &= src[0];
    dst[1] &= src[1];
    dst[2] &= src[2];
    dst[3] &= src[3];
}

void maskAndNot(Mask& dst, const Mask& src)
{
    dst[0] &= ~src[0];
    dst[1] &= ~src[1];
    dst[2] &= ~src[2];
    dst[3] &= ~src[3];
}

bool maskAny(const Mask& m)
{
    return (m[0] | m[1] | m[2] | m[3]) != 0;
}

int maskPopcount(const Mask& m)
{
    return static_cast<int>(std::popcount(m[0]) + std::popcount(m[1]) +
                            std::popcount(m[2]) + std::popcount(m[3]));
}

// 区块 16×16 格（1×1 方块坐标）中落在以 (px,pz) 为圆心、平方半径 r2 的圆内的位掩码。
void circleChunkMask(int px, int pz, int cx, int cz, int64_t r2, Mask& out)
{
    maskClear(out);
    if (r2 < 0) return;
    const int baseX = cx * kChunkSide;
    const int baseZ = cz * kChunkSide;
    for (int lz = 0; lz < kChunkSide; ++lz) {
        const int z = baseZ + lz;
        const int64_t dz = static_cast<int64_t>(z) - pz;
        const int64_t rem = r2 - dz * dz;
        if (rem < 0) continue;
        const int r = isqrtNonNeg(rem);
        const int x0 = (std::max)(baseX, px - r);
        const int x1 = (std::min)(baseX + kChunkSide - 1, px + r);
        if (x1 < x0) continue;
        const int lx0 = x0 - baseX;
        const int lx1 = x1 - baseX;
        const uint64_t row = ((~0ULL) >> (63 - (lx1 - lx0))) << lx0;
        out[lz >> 2] |= row << ((lz & 3) * kChunkSide);
    }
}

struct ToolRadii {
    int64_t actR2 = -1;  // 水平激活半径平方；<0 表示该玩家够不到刷怪平台层
    int64_t supR2 = -1;  // 水平禁刷半径平方；<0 表示 24 球够不到刷怪平台层
};

ToolRadii toolRadiiFor(const MultiFarmTool& tool, int spawnPlaneY, const MultiFarmToolOptions& opts)
{
    ToolRadii r;
    const int64_t dy = static_cast<int64_t>(spawnPlaneY) - tool.y;
    const int64_t actR = static_cast<int64_t>(opts.activationRadius);
    const int64_t supR = static_cast<int64_t>(opts.suppressionRadius);
    if (dy * dy <= actR * actR) r.actR2 = actR * actR - dy * dy;
    if (dy * dy <= supR * supR) r.supR2 = supR * supR - dy * dy;
    return r;
}

} // namespace

int resolveMultiFarmToolY(const MultiFarmToolOptions& opts)
{
    const MultiFarmSpawnBand& band = opts.band;
    if (opts.autoToolY) {
        if (band.maxY >= band.minY) return band.maxY;
        return 39;
    }
    int y = opts.toolY;
    if (band.maxY >= band.minY) y = (std::max)(band.minY, (std::min)(band.maxY, y));
    return y;
}

int resolveMultiFarmSpawnPlaneY(const MultiFarmToolOptions& opts, int resolvedToolY)
{
    if (opts.autoSpawnPlaneY) return resolvedToolY;
    int y = opts.spawnPlaneY;
    const MultiFarmSpawnBand& band = opts.band;
    if (band.maxY >= band.minY) y = (std::max)(band.minY, (std::min)(band.maxY, y));
    return y;
}

MultiFarmToolCoverage evaluateMultiFarmToolCoverage(const std::vector<MultiFarmToolChunk>& chunks,
                                                    const std::vector<MultiFarmTool>& tools,
                                                    const MultiFarmToolOptions& opts)
{
    MultiFarmToolCoverage cov;
    cov.toolCount = static_cast<int>(tools.size());
    const int toolY = resolveMultiFarmToolY(opts);
    const int spawnPlaneY = resolveMultiFarmSpawnPlaneY(opts, toolY);
    cov.toolY = toolY;
    cov.spawnPlaneY = spawnPlaneY;

    std::vector<ToolRadii> radii;
    radii.reserve(tools.size());
    for (const MultiFarmTool& t : tools) radii.push_back(toolRadiiFor(t, spawnPlaneY, opts));

    // 挂机点空间哈希：每个挂机点只属于一个格，按格取候选不会重复。
    std::unordered_map<int64_t, std::vector<int>> toolCells;
    toolCells.reserve(tools.size() * 2 + 1);
    for (size_t i = 0; i < tools.size(); ++i)
        toolCells[cellKey(tools[i].x, tools[i].z)].push_back(static_cast<int>(i));

    const int gatherRadius = (std::max)(opts.activationRadius, opts.suppressionRadius) + kChunkSide;
    const int64_t actCenterR2 = static_cast<int64_t>(opts.activationRadius) * opts.activationRadius;

    for (const MultiFarmToolChunk& chunk : chunks) {
        if (chunk.weightScaled <= 0) continue;
        bool anyTarget = false;
        for (uint64_t w : chunk.blocks) anyTarget = anyTarget || w != 0;
        if (!anyTarget) continue;

        Mask act{ 0, 0, 0, 0 };
        Mask sup{ 0, 0, 0, 0 };
        const int baseX = chunk.cx * kChunkSide;
        const int baseZ = chunk.cz * kChunkSide;
        const int centerX = baseX + kChunkSide / 2;
        const int centerZ = baseZ + kChunkSide / 2;
        const int cellXMin = floorDiv(baseX - gatherRadius, kToolCell);
        const int cellXMax = floorDiv(baseX + kChunkSide - 1 + gatherRadius, kToolCell);
        const int cellZMin = floorDiv(baseZ - gatherRadius, kToolCell);
        const int cellZMax = floorDiv(baseZ + kChunkSide - 1 + gatherRadius, kToolCell);
        for (int gz = cellZMin; gz <= cellZMax; ++gz) {
            for (int gx = cellXMin; gx <= cellXMax; ++gx) {
                auto it = toolCells.find(cellKey(gx * kToolCell, gz * kToolCell));
                if (it == toolCells.end()) continue;
                for (int ti : it->second) {
                    const MultiFarmTool& tool = tools[static_cast<size_t>(ti)];
                    const ToolRadii& tr = radii[static_cast<size_t>(ti)];
                    if (tr.actR2 >= 0) {
                        // 原版：目标区块中心与玩家水平距离 ≤128 才会在该区块尝试刷怪。
                        const int64_t dcx = static_cast<int64_t>(tool.x) - centerX;
                        const int64_t dcz = static_cast<int64_t>(tool.z) - centerZ;
                        if (dcx * dcx + dcz * dcz <= actCenterR2) {
                            Mask a;
                            circleChunkMask(tool.x, tool.z, chunk.cx, chunk.cz, tr.actR2, a);
                            maskOr(act, a);
                        }
                    }
                    if (tr.supR2 >= 0) {
                        Mask s;
                        circleChunkMask(tool.x, tool.z, chunk.cx, chunk.cz, tr.supR2, s);
                        maskOr(sup, s);
                    }
                }
            }
        }
        maskAnd(act, chunk.blocks);
        maskAnd(sup, chunk.blocks);

        Mask eff = act;
        maskAndNot(eff, sup);
        const int64_t w = chunk.weightScaled;
        const int blocks = maskPopcount(chunk.blocks);
        const int activated = maskPopcount(act);
        const int effective = maskPopcount(eff);
        const int suppressed = activated - effective;
        cov.rawBlocks += blocks;
        cov.activatedBlocks += activated;
        cov.effectiveBlocks += effective;
        cov.suppressedBlocks += suppressed;
        cov.rawScoreScaled += static_cast<int64_t>(blocks) * w;
        cov.activatedScoreScaled += static_cast<int64_t>(activated) * w;
        cov.effectiveScoreScaled += static_cast<int64_t>(effective) * w;
        cov.suppressedScoreScaled += static_cast<int64_t>(suppressed) * w;
    }
    cov.unactivatedBlocks = cov.rawBlocks - cov.activatedBlocks;
    cov.unactivatedScoreScaled = cov.rawScoreScaled - cov.activatedScoreScaled;
    return cov;
}

MultiFarmToolBuildResult buildMultiFarmTools(const std::vector<MultiFarmToolChunk>& chunks,
                                             const MultiFarmToolOptions& opts)
{
    MultiFarmToolBuildResult out;
    const int toolY = resolveMultiFarmToolY(opts);
    const int spawnPlaneY = resolveMultiFarmSpawnPlaneY(opts, toolY);

    // 目标区块按坐标排序：与输入容器（哈希表）的遍历顺序解耦，保证确定性。
    std::vector<MultiFarmToolChunk> targets;
    targets.reserve(chunks.size());
    for (const MultiFarmToolChunk& c : chunks) {
        if (c.weightScaled <= 0) continue;
        bool any = false;
        for (uint64_t w : c.blocks) any = any || w != 0;
        if (!any) continue;
        targets.push_back(c);
    }
    std::sort(targets.begin(), targets.end(),
              [](const MultiFarmToolChunk& a, const MultiFarmToolChunk& b) {
                  if (a.cz != b.cz) return a.cz < b.cz;
                  return a.cx < b.cx;
              });

    MultiFarmToolCoverage rawOnly;
    rawOnly.toolY = toolY;
    rawOnly.spawnPlaneY = spawnPlaneY;
    for (const MultiFarmToolChunk& c : targets) {
        const int blocks = maskPopcount(c.blocks);
        rawOnly.rawBlocks += blocks;
        rawOnly.rawScoreScaled += static_cast<int64_t>(blocks) * c.weightScaled;
    }
    rawOnly.unactivatedBlocks = rawOnly.rawBlocks;
    rawOnly.unactivatedScoreScaled = rawOnly.rawScoreScaled;
    if (targets.empty()) {
        out.coverage = rawOnly;
        return out;
    }
    if (opts.cancel && opts.cancel->load(std::memory_order_relaxed)) {
        out.coverage = rawOnly;
        return out;
    }

    const ToolRadii probe = toolRadiiFor(MultiFarmTool{ 0, toolY, 0 }, spawnPlaneY, opts);
    if (probe.actR2 < 0) {
        // 挂机点层与刷怪平台层垂直距离超过 128：任何挂机点都无法激活该层。
        out.coverage = rawOnly;
        return out;
    }

    // 规模超限时对目标区块抽样做放置（最终统计仍按全量目标评估），并标记近似。
    bool sampled = false;
    std::vector<MultiFarmToolChunk> placementTargets;
    if (targets.size() > opts.maxTargetChunks) {
        sampled = true;
        const size_t stride = (targets.size() + opts.maxTargetChunks - 1) / opts.maxTargetChunks;
        placementTargets.reserve((targets.size() + stride - 1) / stride);
        for (size_t i = 0; i < targets.size(); i += stride) placementTargets.push_back(targets[i]);
    } else {
        placementTargets = targets;
    }
    const size_t targetCount = placementTargets.size();

    // 候选网格：目标外扩 128 格（任何能激活目标的挂机点都在此范围内）。
    int minX = placementTargets[0].cx * kChunkSide;
    int maxX = placementTargets[0].cx * kChunkSide + kChunkSide - 1;
    int minZ = placementTargets[0].cz * kChunkSide;
    int maxZ = placementTargets[0].cz * kChunkSide + kChunkSide - 1;
    for (const MultiFarmToolChunk& c : placementTargets) {
        minX = (std::min)(minX, c.cx * kChunkSide);
        maxX = (std::max)(maxX, c.cx * kChunkSide + kChunkSide - 1);
        minZ = (std::min)(minZ, c.cz * kChunkSide);
        maxZ = (std::max)(maxZ, c.cz * kChunkSide + kChunkSide - 1);
    }
    const int expand = opts.activationRadius;
    const int originX = minX - expand;
    const int originZ = minZ - expand;
    const int spanX = maxX + expand - originX;
    const int spanZ = maxZ + expand - originZ;

    struct ActEntry {
        int32_t chunk = -1;
        int32_t pIndex = -1;
        Mask a{};
    };
    struct SupEntry {
        int32_t chunk = -1;
        Mask p{};
    };
    struct Candidate {
        int slot = 0;
        int x = 0;
        int z = 0;
    };

    // slot = iz*nx+ix；slotEntries 用连续数组（避免每个方案上万次哈希查找），
    // 候选顺序按 slot 升序（iz 行优先，确定性）。
    std::vector<std::vector<ActEntry>> slotEntries;
    std::vector<SupEntry> supPool;
    int spacing = kChunkSide;
    int nx = 0;
    int nz = 0;
    int64_t slotCount = 0;
    const int64_t actR2 = probe.actR2;
    const int64_t supR2 = probe.supR2;
    const bool hasSup = supR2 >= 0;
    const int64_t centerR2 = static_cast<int64_t>(opts.activationRadius) * opts.activationRadius;
    const size_t maxEntries = (std::max)(opts.maxEntries, static_cast<size_t>(1024));
    const size_t maxCandidates = (std::max)(opts.maxCandidates, static_cast<size_t>(16));

    for (;;) {
        nx = spanX / spacing + 1;
        nz = spanZ / spacing + 1;
        slotCount = static_cast<int64_t>(nx) * static_cast<int64_t>(nz);
        if (slotCount > static_cast<int64_t>(maxCandidates) * 4 && spacing < 4096) {
            spacing *= 2;
            continue;
        }
        slotEntries.assign(static_cast<size_t>(slotCount), std::vector<ActEntry>());
        supPool.clear();
        bool cancelledEarly = false;
        size_t totalEntries = 0;
        for (size_t j = 0; j < targetCount; ++j) {
            if ((j & 255) == 255 && opts.cancel && opts.cancel->load(std::memory_order_relaxed)) {
                cancelledEarly = true;
                break;
            }
            const MultiFarmToolChunk& chunk = placementTargets[j];
            const int centerX = chunk.cx * kChunkSide + kChunkSide / 2;
            const int centerZ = chunk.cz * kChunkSide + kChunkSide / 2;
            const int ix0 = (std::max)(0, ceilDiv(centerX - opts.activationRadius - originX, spacing));
            const int ix1 =
                (std::min)(nx - 1, floorDiv(centerX + opts.activationRadius - originX, spacing));
            const int iz0 = (std::max)(0, ceilDiv(centerZ - opts.activationRadius - originZ, spacing));
            const int iz1 =
                (std::min)(nz - 1, floorDiv(centerZ + opts.activationRadius - originZ, spacing));
            for (int iz = iz0; iz <= iz1; ++iz) {
                const int pz = originZ + iz * spacing;
                const int64_t dzc = static_cast<int64_t>(pz) - centerZ;
                for (int ix = ix0; ix <= ix1; ++ix) {
                    const int px = originX + ix * spacing;
                    const int64_t dxc = static_cast<int64_t>(px) - centerX;
                    if (dxc * dxc + dzc * dzc > centerR2) continue;
                    Mask a;
                    circleChunkMask(px, pz, chunk.cx, chunk.cz, actR2, a);
                    maskAnd(a, chunk.blocks);
                    if (!maskAny(a)) continue;
                    ActEntry e;
                    e.chunk = static_cast<int32_t>(j);
                    e.a = a;
                    if (hasSup) {
                        Mask s;
                        circleChunkMask(px, pz, chunk.cx, chunk.cz, supR2, s);
                        maskAnd(s, chunk.blocks);
                        if (maskAny(s)) {
                            e.pIndex = static_cast<int32_t>(supPool.size());
                            SupEntry se;
                            se.chunk = static_cast<int32_t>(j);
                            se.p = s;
                            supPool.push_back(se);
                        }
                    }
                    const size_t slot = static_cast<size_t>(iz) * static_cast<size_t>(nx) +
                                        static_cast<size_t>(ix);
                    slotEntries[slot].push_back(e);
                    ++totalEntries;
                }
            }
        }
        if (cancelledEarly) {
            out.tools.clear();
            out.coverage = rawOnly;
            return out;
        }
        size_t nonEmpty = 0;
        for (const auto& v : slotEntries) nonEmpty += v.empty() ? 0 : 1;
        if ((totalEntries <= maxEntries && nonEmpty <= maxCandidates) || spacing >= 4096) break;
        spacing *= 2;
    }

    std::vector<Candidate> candidates;
    candidates.reserve(static_cast<size_t>(slotCount));
    for (int slot = 0; slot < static_cast<int>(slotCount); ++slot) {
        if (slotEntries[static_cast<size_t>(slot)].empty()) continue;
        Candidate c;
        c.slot = slot;
        c.x = originX + (slot % nx) * spacing;
        c.z = originZ + (slot / nx) * spacing;
        candidates.push_back(c);
    }

    if (candidates.empty()) {
        out.coverage = rawOnly;
        return out;
    }

    // ---- 贪心选择挂机点：每步最大化「新增激活加权块数 − 新增 24 球禁刷损失」 ----
    const size_t n = targetCount;
    std::vector<Mask> cov(n);
    std::vector<Mask> sup(n);
    std::vector<Mask> eff(n);
    std::vector<Mask> unc(n);
    for (size_t j = 0; j < n; ++j) {
        unc[j] = placementTargets[j].blocks;
    }
    int64_t remainingBlocks = 0;
    for (const MultiFarmToolChunk& c : placementTargets) remainingBlocks += maskPopcount(c.blocks);

    const size_t candCount = candidates.size();
    std::vector<char> used(candCount, 0);
    std::vector<int> selected;
    selected.reserve(static_cast<size_t>((std::min)(opts.maxTools, 4096)));
    while (remainingBlocks > 0 && static_cast<int>(selected.size()) < opts.maxTools) {
        if (opts.cancel && opts.cancel->load(std::memory_order_relaxed)) break;
        int64_t bestGain = std::numeric_limits<int64_t>::min();
        int64_t bestNewAct = 0;
        int bestCi = -1;
        for (size_t ci = 0; ci < candCount; ++ci) {
            if (used[ci]) continue;
            if ((ci & 63) == 63 && opts.cancel && opts.cancel->load(std::memory_order_relaxed)) {
                bestCi = -1;
                break;
            }
            const std::vector<ActEntry>& idxs =
                slotEntries[static_cast<size_t>(candidates[ci].slot)];
            int64_t gain = 0;
            int64_t newAct = 0;
            for (const ActEntry& e : idxs) {
                const size_t cj = static_cast<size_t>(e.chunk);
                int64_t newBlocks;
                {
                    Mask t = e.a;
                    maskAnd(t, unc[cj]);
                    newAct += maskPopcount(t);
                    maskAndNot(t, sup[cj]);
                    newBlocks = maskPopcount(t);
                }
                int64_t lost = 0;
                if (e.pIndex >= 0) {
                    Mask t = eff[cj];
                    maskAnd(t, supPool[static_cast<size_t>(e.pIndex)].p);
                    lost = maskPopcount(t);
                }
                gain += (newBlocks - lost) * placementTargets[cj].weightScaled;
            }
            // 优先更大净收益；净收益相同时优先新增激活更多（用于补齐"零损失但尚未暴露"的目标块）。
            if (gain > bestGain || (gain == bestGain && newAct > bestNewAct)) {
                bestGain = gain;
                bestNewAct = newAct;
                bestCi = static_cast<int>(ci);
            }
        }
        // 只接受：净收益 > 0；或净收益 = 0 但确实新增激活（不损失有效覆盖的前提下补齐暴露）。
        if (bestCi < 0 || bestNewAct <= 0 || bestGain < 0) break;
        const std::vector<ActEntry>& idxs =
            slotEntries[static_cast<size_t>(candidates[static_cast<size_t>(bestCi)].slot)];
        int64_t newlyActivated = 0;
        for (const ActEntry& e : idxs) {
            const size_t cj = static_cast<size_t>(e.chunk);
            Mask t = e.a;
            maskAnd(t, unc[cj]);
            newlyActivated += maskPopcount(t);
            maskAndNot(unc[cj], e.a);
            maskOr(cov[cj], e.a);
        }
        for (const ActEntry& e : idxs) {
            if (e.pIndex < 0) continue;
            maskOr(sup[static_cast<size_t>(e.chunk)],
                   supPool[static_cast<size_t>(e.pIndex)].p);
        }
        for (const ActEntry& e : idxs) {
            const size_t cj = static_cast<size_t>(e.chunk);
            eff[cj] = cov[cj];
            maskAndNot(eff[cj], sup[cj]);
        }
        remainingBlocks -= newlyActivated;
        used[static_cast<size_t>(bestCi)] = 1;
        selected.push_back(bestCi);
    }

    // ---- 收尾：逐点删除冗余挂机点（有效覆盖与激活覆盖都不降低则接受，倒序保证确定性） ----
    struct SetScore {
        int64_t effectiveW = 0;
        int64_t activatedW = 0;
    };
    auto scoreForSet = [&](const std::vector<int>& set) {
        std::vector<Mask> c(n);
        for (auto& m : c) maskClear(m);
        std::vector<Mask> s(n);
        for (auto& m : s) maskClear(m);
        for (int ci : set) {
            for (const ActEntry& e :
                 slotEntries[static_cast<size_t>(candidates[static_cast<size_t>(ci)].slot)]) {
                maskOr(c[static_cast<size_t>(e.chunk)], e.a);
                if (e.pIndex >= 0)
                    maskOr(s[static_cast<size_t>(e.chunk)],
                           supPool[static_cast<size_t>(e.pIndex)].p);
            }
        }
        SetScore score;
        for (size_t j = 0; j < n; ++j) {
            Mask act = placementTargets[j].blocks;
            maskAnd(act, c[j]);
            Mask effective = act;
            maskAndNot(effective, s[j]);
            score.activatedW +=
                static_cast<int64_t>(maskPopcount(act)) * placementTargets[j].weightScaled;
            score.effectiveW +=
                static_cast<int64_t>(maskPopcount(effective)) * placementTargets[j].weightScaled;
        }
        return score;
    };

    SetScore bestScore = scoreForSet(selected);
    for (int pass = 0; pass < 2; ++pass) {
        bool changed = false;
        for (int pos = static_cast<int>(selected.size()) - 1; pos >= 0; --pos) {
            if (opts.cancel && opts.cancel->load(std::memory_order_relaxed)) break;
            std::vector<int> trial = selected;
            trial.erase(trial.begin() + pos);
            const SetScore score = scoreForSet(trial);
            if (score.effectiveW >= bestScore.effectiveW &&
                score.activatedW >= bestScore.activatedW) {
                selected.swap(trial);
                bestScore = score;
                changed = true;
            }
        }
        if (!changed) break;
    }

    out.tools.reserve(selected.size());
    for (int ci : selected) {
        MultiFarmTool t;
        t.x = candidates[static_cast<size_t>(ci)].x;
        t.y = toolY;
        t.z = candidates[static_cast<size_t>(ci)].z;
        out.tools.push_back(t);
    }

    // 最终统计用全量目标做块级精确评估（与 evaluateMultiFarmToolCoverage 完全同口径）。
    MultiFarmToolOptions evalOpts = opts;
    evalOpts.toolY = toolY;
    evalOpts.autoToolY = false;
    evalOpts.spawnPlaneY = spawnPlaneY;
    evalOpts.autoSpawnPlaneY = false;
    out.coverage = evaluateMultiFarmToolCoverage(targets, out.tools, evalOpts);
    out.coverage.exact = !sampled;
    return out;
}

} // namespace slime
