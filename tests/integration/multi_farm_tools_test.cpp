// v3.15.2：多人农场挂机点（工具人）模型与后处理优化器单元测试（不依赖 GUI）。
//
// 覆盖：
// - 挂机 Y 自动选择（Java 史莱姆刷怪带内安全高度，默认 39）与可配置回退；
// - 24 格球形禁刷区、128 格球形激活范围、目标区块中心水平 128 规则；
// - 多个挂机点同时存在：禁刷区全局并集（重叠只扣一次）、跨挂机点互相压制；
// - 3D 距离（挂机点层 ≠ 刷怪平台层时 |ΔY| 对激活/禁刷半径的影响）；
// - 后处理优化器：非空、确定性、恒等式、取消路径、规模上限；
// - 与 planMultiFarm 的接线：自动 Y、有效覆盖字段、端到端朴素参考对照。

#include "core/MultiFarmPlanner.h"
#include "core/MultiFarmTools.h"
#include "core/SlimeEngine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <unordered_map>
#include <vector>

using namespace slime;

namespace {

int g_fail = 0;

void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_fail;
    }
}

constexpr int kWeightScale = 1000000000;

int64_t chunkKey(int cx, int cz)
{
    return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
}

using Mask = std::array<uint64_t, 4>;

void setBlock(Mask& m, int lx, int lz)
{
    const int bit = lz * 16 + lx;
    m[bit >> 6] |= 1ULL << (bit & 63);
}

bool getBlock(const Mask& m, int lx, int lz)
{
    const int bit = lz * 16 + lx;
    return ((m[bit >> 6] >> (bit & 63)) & 1ULL) != 0;
}

MultiFarmToolChunk makeChunk(int cx, int cz, int64_t weightScaled, bool full = true)
{
    MultiFarmToolChunk c;
    c.cx = cx;
    c.cz = cz;
    c.weightScaled = weightScaled;
    if (full) {
        c.blocks = Mask{ ~0ULL, ~0ULL, ~0ULL, ~0ULL };
    }
    return c;
}

// 朴素逐 1×1 格参考实现：直接按 3D 距离、原版区块中心水平 128 规则计算。
struct RefCoverage {
    int64_t raw = 0, activated = 0, suppressed = 0, effective = 0, unactivated = 0;
    int64_t rawBlocks = 0, activatedBlocks = 0, suppressedBlocks = 0, effectiveBlocks = 0;
    int64_t unactivatedBlocks = 0;
};

RefCoverage naiveCoverage(const std::vector<MultiFarmToolChunk>& chunks,
                          const std::vector<MultiFarmTool>& tools, int spawnPlaneY,
                          int activationRadius = 128, int suppressionRadius = 24)
{
    RefCoverage ref;
    const int64_t actR2 = static_cast<int64_t>(activationRadius) * activationRadius;
    const int64_t supR2 = static_cast<int64_t>(suppressionRadius) * suppressionRadius;
    for (const MultiFarmToolChunk& c : chunks) {
        for (int lz = 0; lz < 16; ++lz) {
            for (int lx = 0; lx < 16; ++lx) {
                if (!getBlock(c.blocks, lx, lz)) continue;
                const int bx = c.cx * 16 + lx;
                const int bz = c.cz * 16 + lz;
                bool activated = false;
                bool suppressed = false;
                for (const MultiFarmTool& t : tools) {
                    const int64_t dx = bx - t.x;
                    const int64_t dz = bz - t.z;
                    const int64_t dy = spawnPlaneY - t.y;
                    const int64_t d2 = dx * dx + dz * dz + dy * dy;
                    if (d2 <= supR2) suppressed = true;
                    const int64_t dcx = bx - (c.cx * 16 + 8);
                    const int64_t dcz = bz - (c.cz * 16 + 8);
                    const int64_t center2 = dcx * dcx + dcz * dcz;
                    (void)center2;
                    // 目标区块中心与玩家的水平距离（与目标格无关，按区块中心算）。
                    const int64_t tcx = c.cx * 16 + 8 - t.x;
                    const int64_t tcz = c.cz * 16 + 8 - t.z;
                    if (tcx * tcx + tcz * tcz <= actR2 && d2 <= actR2) activated = true;
                }
                const int64_t w = c.weightScaled;
                ++ref.rawBlocks;
                ref.raw += w;
                if (activated) {
                    ++ref.activatedBlocks;
                    ref.activated += w;
                }
                if (activated && suppressed) {
                    ++ref.suppressedBlocks;
                    ref.suppressed += w;
                }
                if (activated && !suppressed) {
                    ++ref.effectiveBlocks;
                    ref.effective += w;
                }
                if (!activated) {
                    ++ref.unactivatedBlocks;
                    ref.unactivated += w;
                }
            }
        }
    }
    return ref;
}

void checkCoverageMatchesNaive(const MultiFarmToolCoverage& got,
                               const std::vector<MultiFarmToolChunk>& chunks,
                               const std::vector<MultiFarmTool>& tools, int spawnPlaneY,
                               const char* what)
{
    const RefCoverage ref = naiveCoverage(chunks, tools, spawnPlaneY);
    if (got.rawScoreScaled != ref.raw || got.activatedScoreScaled != ref.activated ||
        got.suppressedScoreScaled != ref.suppressed ||
        got.effectiveScoreScaled != ref.effective ||
        got.unactivatedScoreScaled != ref.unactivated || got.rawBlocks != ref.rawBlocks ||
        got.activatedBlocks != ref.activatedBlocks ||
        got.suppressedBlocks != ref.suppressedBlocks ||
        got.effectiveBlocks != ref.effectiveBlocks) {
        std::fprintf(stderr,
                     "FAIL: %s coverage mismatch raw=%lld/%lld act=%lld/%lld sup=%lld/%lld eff=%lld/%lld "
                     "unact=%lld/%lld\n",
                     what, static_cast<long long>(got.rawScoreScaled), static_cast<long long>(ref.raw),
                     static_cast<long long>(got.activatedScoreScaled),
                     static_cast<long long>(ref.activated),
                     static_cast<long long>(got.suppressedScoreScaled),
                     static_cast<long long>(ref.suppressed),
                     static_cast<long long>(got.effectiveScoreScaled),
                     static_cast<long long>(ref.effective),
                     static_cast<long long>(got.unactivatedScoreScaled),
                     static_cast<long long>(ref.unactivated));
        ++g_fail;
    }
    check(got.consistent(), what);
}

MultiFarmToolOptions makeToolOptions()
{
    MultiFarmToolOptions o;
    o.autoToolY = true;
    o.autoSpawnPlaneY = true;
    return o;
}

void testResolveY()
{
    {
        MultiFarmToolOptions o = makeToolOptions();
        check(resolveMultiFarmToolY(o) == 39, "auto tool Y = 39");
        check(resolveMultiFarmSpawnPlaneY(o, 39) == 39, "auto spawn plane = tool Y");
    }
    {
        MultiFarmToolOptions o = makeToolOptions();
        o.band.maxY = 20;
        check(resolveMultiFarmToolY(o) == 20, "auto tool Y clamps to band top");
    }
    {
        MultiFarmToolOptions o = makeToolOptions();
        o.autoToolY = false;
        o.toolY = -63;
        check(resolveMultiFarmToolY(o) == -63, "manual tool Y kept inside band");
        o.toolY = 100;
        check(resolveMultiFarmToolY(o) == 39, "manual tool Y clamped to band");
    }
    {
        MultiFarmToolOptions o = makeToolOptions();
        o.autoSpawnPlaneY = false;
        o.spawnPlaneY = 14;
        check(resolveMultiFarmSpawnPlaneY(o, 39) == 14, "explicit spawn plane kept");
    }
}

void testYWithinSpawnBand()
{
    // Java 史莱姆区块刷怪带：1.18+ 世界下限 -64、刷怪位置 y<40 → 39 是合法刷怪高度。
    MultiFarmSpawnBand band;
    check(band.contains(39), "Y=39 in spawn band");
    check(!band.contains(40), "Y=40 outside spawn band");
    check(band.contains(-64), "Y=-64 in spawn band (modern Java)");
    MultiFarmToolOptions o = makeToolOptions();
    const int y = resolveMultiFarmToolY(o);
    check(band.contains(y), "auto tool Y inside spawn band");
}

void testSamePlaneCircleGeometry()
{
    MultiFarmToolOptions o = makeToolOptions();
    std::vector<MultiFarmToolChunk> chunks{ makeChunk(0, 0, kWeightScale) };
    // 挂机点位于区块中心：128 球激活整块；24 球覆盖整块 → 全部禁刷。
    {
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 8, 39, 8 } };
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(chunks, tools, o);
        check(cov.activatedBlocks == 256, "center tool activates whole chunk");
        check(cov.suppressedBlocks == 256, "center tool suppresses whole chunk");
        check(cov.effectiveBlocks == 0, "center tool effective 0");
        checkCoverageMatchesNaive(cov, chunks, tools, 39, "center tool");
    }
    // 距离 24 的方块仍在禁刷球内（原版 distanceSq <= 576 禁用）。
    {
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 24, 39, 8 } };
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(chunks, tools, o);
        check(getBlock(chunks[0].blocks, 0, 8), "target block exists");
        // 方块 (0,8) 与 (24,8) 距离恰为 24 → 禁刷。
        check(cov.suppressedBlocks > 0, "distance 24 suppressed");
        checkCoverageMatchesNaive(cov, chunks, tools, 39, "distance-24 tool");
    }
    // 距离 25 不再禁刷，但仍在 128 激活范围内。
    {
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 25, 39, 8 } };
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(chunks, tools, o);
        check(cov.activatedBlocks == 256, "distance 25 tool activates whole chunk");
        // 24 球 ∩ 区块 = 右边缘一条带：x=1 列 1 格、x=2 列 13 格、x>=3 列全部 16 格。
        check(cov.suppressedBlocks == 222, "distance 25 suppression band");
        checkCoverageMatchesNaive(cov, chunks, tools, 39, "distance-25 tool");
    }
    // 距离 129：区块中心水平距离 >128 → 该区块不会尝试刷怪（即使个别方块在球内）。
    {
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ -129, 39, 8 } };
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(chunks, tools, o);
        check(cov.activatedBlocks == 0, "chunk center rule blocks activation at 129");
        check(cov.effectiveBlocks == 0, "far tool effective 0");
        checkCoverageMatchesNaive(cov, chunks, tools, 39, "far tool");
    }
    // 区块中心 128 内、但边缘方块超出 128 球 → 部分激活。
    {
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ -119, 39, 8 } };
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(chunks, tools, o);
        check(cov.activatedBlocks > 0 && cov.activatedBlocks < 256, "partial activation at edge");
        checkCoverageMatchesNaive(cov, chunks, tools, 39, "edge tool");
    }
}

void testMultiToolSuppressionUnion()
{
    MultiFarmToolOptions o = makeToolOptions();
    std::vector<MultiFarmToolChunk> chunks{ makeChunk(0, 0, kWeightScale) };
    std::vector<MultiFarmTool> one{ MultiFarmTool{ 24, 39, 8 } };
    std::vector<MultiFarmTool> two{ MultiFarmTool{ 24, 39, 8 }, MultiFarmTool{ 30, 39, 8 } };
    const MultiFarmToolCoverage c1 = evaluateMultiFarmToolCoverage(chunks, one, o);
    const MultiFarmToolCoverage c2 = evaluateMultiFarmToolCoverage(chunks, two, o);
    // 两个挂机点相距 6 < 2*24：禁刷区重叠，只扣一次并集（合并后小于单点扣除之和）。
    check(c2.suppressedBlocks < c1.suppressedBlocks * 2, "suppression union not double counted");
    checkCoverageMatchesNaive(c2, chunks, two, 39, "two close tools");
    std::printf("union: tools=1 suppressed=%lld, tools=2 (6 apart) suppressed=%lld (single sum=%lld)\n",
                static_cast<long long>(c1.suppressedBlocks),
                static_cast<long long>(c2.suppressedBlocks),
                static_cast<long long>(c1.suppressedBlocks * 2));

    // 互相压制：目标块在挂机点 B 的 128 激活范围内，但在挂机点 A 的 24 禁刷球内。
    MultiFarmToolChunk chunk;
    chunk.cx = 0;
    chunk.cz = 0;
    chunk.weightScaled = kWeightScale;
    setBlock(chunk.blocks, 15, 8);
    std::vector<MultiFarmToolChunk> single{ chunk };
    std::vector<MultiFarmTool> tools{ MultiFarmTool{ 32, 39, 8 }, MultiFarmTool{ 72, 39, 8 } };
    const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(single, tools, o);
    // (15,8) 与 A=(32,8) 距离 17（<24）→ 被 A 禁刷；B 即使能激活也不能刷。
    check(cov.activatedBlocks == 1, "block activated by far tool");
    check(cov.suppressedBlocks == 1, "block suppressed by other tool");
    check(cov.effectiveBlocks == 0, "cross-tool suppression wins");
    checkCoverageMatchesNaive(cov, single, tools, 39, "cross suppression");
}

void testIndependentSuppression()
{
    MultiFarmToolOptions o = makeToolOptions();
    std::vector<MultiFarmToolChunk> chunks{ makeChunk(0, 0, kWeightScale) };
    // 左/右两个挂机点距目标区块两端均 >24：不互相禁刷，目标整块有效。
    std::vector<MultiFarmTool> clean{ MultiFarmTool{ -40, 39, 8 }, MultiFarmTool{ 72, 39, 8 } };
    const MultiFarmToolCoverage cleanCov = evaluateMultiFarmToolCoverage(chunks, clean, o);
    check(cleanCov.suppressedBlocks == 0, "clean tools suppress nothing");
    check(cleanCov.effectiveBlocks == 256, "clean tools effective whole chunk");
    // 第三个挂机点落在区块中部：它自己造成 24 球禁刷（与右侧挂机点的激活范围无关）。
    std::vector<MultiFarmTool> three = clean;
    three.push_back(MultiFarmTool{ 32, 39, 8 });
    const MultiFarmToolCoverage cov3 = evaluateMultiFarmToolCoverage(chunks, three, o);
    check(cov3.suppressedBlocks > 0, "third tool suppresses overlap area");
    check(cov3.effectiveBlocks < cleanCov.effectiveBlocks, "third tool reduces effective coverage");
    // 方块 (15,8)：在右侧挂机点激活范围（距 57）内，但距第三个挂机点 17 → 禁刷。
    // 这里通过朴素参考确认独立压制语义（禁刷是全局的，不按挂机点分配）。
    checkCoverageMatchesNaive(cov3, chunks, three, 39, "independent suppression");
}

void test3DVerticalOffset()
{
    MultiFarmToolOptions o = makeToolOptions();
    std::vector<MultiFarmToolChunk> chunks{ makeChunk(0, 0, kWeightScale) };

    // 挂机点低 25 格（刷怪平台 Y=39，挂机 Y=14）：24 球够不到平台层 → 不产生禁刷；
    // 激活水平半径收缩到 sqrt(128^2-25^2) ≈ 125.6。
    {
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 8, 14, 8 } };
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(chunks, tools, o);
        check(cov.activatedBlocks == 256, "deltaY=25 activates whole chunk");
        check(cov.suppressedBlocks == 0, "deltaY=25 suppresses nothing");
        checkCoverageMatchesNaive(cov, chunks, tools, 39, "deltaY=25");
    }
    {
        // 距目标列 125 格：3D 距离 sqrt(125^2+25^2)=127.5 ≤128 → 仍激活。
        MultiFarmToolChunk col;
        col.cx = 0;
        col.cz = 0;
        col.weightScaled = kWeightScale;
        setBlock(col.blocks, 0, 8);
        std::vector<MultiFarmToolChunk> one{ col };
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 125, 14, 8 } };
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(one, tools, o);
        check(cov.activatedBlocks == 1, "deltaY=25 activates at horizontal 125");
        check(cov.suppressedBlocks == 0, "deltaY=25 no suppression at horizontal 125");
        checkCoverageMatchesNaive(cov, one, tools, 39, "deltaY=25 horizontal 125");
        // 再加 1 格 → 3D 距离 128.4 > 128，不激活。
        std::vector<MultiFarmTool> far{ MultiFarmTool{ 126, 14, 8 } };
        const MultiFarmToolCoverage farCov = evaluateMultiFarmToolCoverage(one, far, o);
        check(farCov.activatedBlocks == 0, "deltaY=25 horizontal 126 not activated");
        checkCoverageMatchesNaive(farCov, one, far, 39, "deltaY=25 horizontal 126");
    }
    // ΔY=24 时禁刷半径退化为 0：只有正好同列会被禁用（距离 24 亦禁用）。
    {
        MultiFarmToolChunk col;
        col.cx = 0;
        col.cz = 0;
        col.weightScaled = kWeightScale;
        setBlock(col.blocks, 8, 8);
        std::vector<MultiFarmToolChunk> one{ col };
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 8, 15, 8 } };
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(one, tools, o);
        check(cov.suppressedBlocks == 1, "deltaY=24 exactly suppresses same column");
        checkCoverageMatchesNaive(cov, one, tools, 39, "deltaY=24");
    }
}

std::vector<MultiFarmToolChunk> makeSyntheticGrid(int side, int64_t weight, int modA, int modB)
{
    std::vector<MultiFarmToolChunk> chunks;
    for (int cz = 0; cz < side; ++cz) {
        for (int cx = 0; cx < side; ++cx) {
            if ((cx * modA + cz * modB) % 10 != 0) continue;  // 约 10% 史莱姆区块
            chunks.push_back(makeChunk(cx, cz, weight));
        }
    }
    return chunks;
}

// 旧（3.15.0/3.15.x）挂机点贪心：目标 = 区块中心，候选 = 目标 ±（72/51 偏移），
// 要求整块 16×16 落在 24..128 水平环带内；Y 取调用方给定的固定值（旧 GUI 传 -63）。
std::vector<MultiFarmTool> legacyTools(const std::vector<MultiFarmToolChunk>& chunks, int y)
{
    std::vector<std::pair<int, int>> targets;
    for (const MultiFarmToolChunk& c : chunks) targets.emplace_back(c.cx * 16 + 8, c.cz * 16 + 8);
    if (targets.empty()) return {};
    static const int off[8][2] = { { 72, 0 },  { -72, 0 }, { 0, 72 },  { 0, -72 },
                                   { 51, 51 }, { -51, 51 }, { 51, -51 }, { -51, -51 } };
    std::vector<std::pair<int, int>> centers;
    for (const auto& t : targets)
        for (const auto& d : off) centers.emplace_back(t.first + d[0], t.second + d[1]);
    std::sort(centers.begin(), centers.end());
    centers.erase(std::unique(centers.begin(), centers.end()), centers.end());
    struct ToolCand {
        int x, z;
        std::vector<int> cover;
    };
    std::vector<ToolCand> cands;
    for (const auto& c : centers) {
        ToolCand tc;
        tc.x = c.first;
        tc.z = c.second;
        for (size_t i = 0; i < targets.size(); ++i) {
            const int x0 = targets[i].first - 8;
            const int x1 = targets[i].first + 7;
            const int z0 = targets[i].second - 8;
            const int z1 = targets[i].second + 7;
            const double ddx = (c.first < x0) ? (x0 - c.first) : (c.first > x1 ? c.first - x1 : 0);
            const double ddz = (c.second < z0) ? (z0 - c.second) : (c.second > z1 ? c.second - z1 : 0);
            const double inner = std::sqrt(ddx * ddx + ddz * ddz);
            const double farX = (std::max)(std::abs(c.first - x0), std::abs(c.first - x1));
            const double farZ = (std::max)(std::abs(c.second - z0), std::abs(c.second - z1));
            const double outer = std::sqrt(farX * farX + farZ * farZ);
            if (inner >= 24.0 && outer <= 128.0) tc.cover.push_back(static_cast<int>(i));
        }
        if (!tc.cover.empty()) cands.push_back(std::move(tc));
    }
    std::vector<char> covered(targets.size(), 0);
    std::vector<MultiFarmTool> tools;
    std::unordered_map<int64_t, char> used;
    size_t left = targets.size();
    while (left > 0) {
        int best = -1;
        size_t bestGain = 0;
        for (size_t ci = 0; ci < cands.size(); ++ci) {
            const int64_t key = (static_cast<int64_t>(cands[ci].x) << 32) ^
                                static_cast<uint32_t>(cands[ci].z);
            if (used.count(key)) continue;
            size_t gain = 0;
            for (int idx : cands[ci].cover) gain += covered[static_cast<size_t>(idx)] ? 0 : 1;
            if (gain > bestGain) {
                bestGain = gain;
                best = static_cast<int>(ci);
            }
        }
        if (best < 0) {
            for (size_t i = 0; i < targets.size(); ++i) {
                if (covered[i]) continue;
                MultiFarmTool t;
                t.x = targets[i].first + 72;
                t.y = y;
                t.z = targets[i].second;
                tools.push_back(t);
                covered[i] = 1;
                --left;
            }
            break;
        }
        MultiFarmTool t;
        t.x = cands[static_cast<size_t>(best)].x;
        t.y = y;
        t.z = cands[static_cast<size_t>(best)].z;
        tools.push_back(t);
        used.insert({ (static_cast<int64_t>(t.x) << 32) ^ static_cast<uint32_t>(t.z), 1 });
        for (int idx : cands[static_cast<size_t>(best)].cover) {
            if (!covered[static_cast<size_t>(idx)]) {
                covered[static_cast<size_t>(idx)] = 1;
                --left;
            }
        }
    }
    return tools;
}

void testBuilderSparseDeterministic()
{
    MultiFarmToolOptions o = makeToolOptions();
    const std::vector<MultiFarmToolChunk> chunks = makeSyntheticGrid(40, kWeightScale, 7, 13);
    check(!chunks.empty(), "synthetic sparse chunks non-empty");
    const MultiFarmToolBuildResult a = buildMultiFarmTools(chunks, o);
    const MultiFarmToolBuildResult b = buildMultiFarmTools(chunks, o);
    check(!a.tools.empty(), "sparse builder tools non-empty");
    check(a.tools.size() == b.tools.size(), "sparse builder deterministic size");
    bool sameTools = a.tools.size() == b.tools.size();
    for (size_t i = 0; i < a.tools.size() && sameTools; ++i) {
        sameTools = a.tools[i].x == b.tools[i].x && a.tools[i].y == b.tools[i].y &&
                    a.tools[i].z == b.tools[i].z;
    }
    check(sameTools, "sparse builder deterministic positions");
    check(a.coverage.rawScoreScaled > 0, "sparse raw score positive");
    check(a.coverage.effectiveScoreScaled > 0, "sparse effective score positive");
    check(a.coverage.consistent(), "sparse coverage invariant");
    check(a.coverage.effectiveScoreScaled <= a.coverage.rawScoreScaled,
          "sparse effective <= raw");
    check(a.coverage.toolY == 39 && a.coverage.spawnPlaneY == 39, "builder auto Y=39");
    bool allY39 = true;
    for (const MultiFarmTool& t : a.tools) allY39 = allY39 && t.y == 39;
    check(allY39, "all sparse tools Y=39");
    check(a.coverage.exact, "sparse builder exact flag");
    // 优化器产出的覆盖统计必须与独立评估一致。
    const MultiFarmToolCoverage evaluated = evaluateMultiFarmToolCoverage(chunks, a.tools, o);
    check(evaluated.effectiveScoreScaled == a.coverage.effectiveScoreScaled,
          "builder coverage equals evaluate()");
    check(evaluated.rawScoreScaled == a.coverage.rawScoreScaled,
          "builder raw equals evaluate()");
    std::printf("sparse grid 40x40 (~10%% slime): tools=%zu raw_blocks=%lld eff_blocks=%lld "
                "suppressed_blocks=%lld unactivated_blocks=%lld\n",
                a.tools.size(), static_cast<long long>(a.coverage.rawBlocks),
                static_cast<long long>(a.coverage.effectiveBlocks),
                static_cast<long long>(a.coverage.suppressedBlocks),
                static_cast<long long>(a.coverage.unactivatedBlocks));

    // 旧实现（固定 Y=-63 的 2D 环带贪心）对照：
    // - 与旧模型一致地按 Y=-63 平台层评估时，整块都被安排进 24..128 环带、激活充分；
    // - 现代 Java 实际刷怪平台若在上沿 Y=39，则 -63 的挂机点垂直差 102，128 球在平台层的
    //   水平半径只剩 sqrt(128²-102²)≈77 格 → 大量窗口目标无法被激活（旧 Y 的问题）。
    {
        const std::vector<MultiFarmTool> legacy = legacyTools(chunks, -63);
        MultiFarmToolOptions legacyOpts = o;
        legacyOpts.autoSpawnPlaneY = false;
        legacyOpts.spawnPlaneY = -63;
        const MultiFarmToolCoverage legacyOwn =
            evaluateMultiFarmToolCoverage(chunks, legacy, legacyOpts);
        legacyOpts.spawnPlaneY = 39;
        const MultiFarmToolCoverage legacyModern =
            evaluateMultiFarmToolCoverage(chunks, legacy, legacyOpts);
        std::printf("legacy Y=-63 tools=%zu: @plane -63 eff_blocks=%lld unact_blocks=%lld | "
                    "@plane 39 eff_blocks=%lld unact_blocks=%lld\n",
                    legacy.size(), static_cast<long long>(legacyOwn.effectiveBlocks),
                    static_cast<long long>(legacyOwn.unactivatedBlocks),
                    static_cast<long long>(legacyModern.effectiveBlocks),
                    static_cast<long long>(legacyModern.unactivatedBlocks));
        check(!legacy.empty(), "legacy tools non-empty");
        check(legacyModern.effectiveScoreScaled < legacyOwn.effectiveScoreScaled,
              "legacy Y=-63 effective drops on modern spawn plane");
        check(a.coverage.effectiveScoreScaled > legacyModern.effectiveScoreScaled,
              "new auto-Y effective beats legacy Y=-63 on modern spawn plane");
    }
}

void testBuilderDenseSuppressionAccounted()
{
    MultiFarmToolOptions o = makeToolOptions();
    std::vector<MultiFarmToolChunk> chunks;
    for (int cz = -6; cz <= 6; ++cz)
        for (int cx = -6; cx <= 6; ++cx) chunks.push_back(makeChunk(cx, cz, kWeightScale));
    const MultiFarmToolBuildResult r = buildMultiFarmTools(chunks, o);
    check(!r.tools.empty(), "dense builder tools non-empty");
    check(r.coverage.consistent(), "dense coverage invariant");
    check(r.coverage.effectiveScoreScaled <= r.coverage.rawScoreScaled, "dense effective <= raw");
    // 全史莱姆稠密区域：任何挂机点都必然压制自己的 24 球 → 有效覆盖小于原始窗口。
    check(r.coverage.suppressedScoreScaled > 0, "dense suppression accounted");
    check(r.coverage.effectiveScoreScaled < r.coverage.rawScoreScaled,
          "dense effective < raw due to suppression");
    const MultiFarmToolCoverage evaluated = evaluateMultiFarmToolCoverage(chunks, r.tools, o);
    check(evaluated.effectiveScoreScaled == r.coverage.effectiveScoreScaled,
          "dense builder coverage equals evaluate()");
}

void testBuilderCancelAndEmpty()
{
    {
        MultiFarmToolOptions o = makeToolOptions();
        std::atomic<bool> cancel{ true };
        o.cancel = &cancel;
        const std::vector<MultiFarmToolChunk> chunks = makeSyntheticGrid(20, kWeightScale, 3, 7);
        const MultiFarmToolBuildResult r = buildMultiFarmTools(chunks, o);
        check(r.tools.empty(), "cancelled builder returns empty tools");
        check(r.coverage.rawScoreScaled == naiveCoverage(chunks, {}, 39).raw,
              "cancelled builder keeps raw statistic");
    }
    {
        MultiFarmToolOptions o = makeToolOptions();
        const std::vector<MultiFarmToolChunk> empty;
        const MultiFarmToolBuildResult r = buildMultiFarmTools(empty, o);
        check(r.tools.empty(), "empty targets empty tools");
        check(r.coverage.rawScoreScaled == 0, "empty targets zero raw");
        check(r.coverage.consistent(), "empty coverage invariant");
    }
    {
        // 分层农场：挂机点层与刷怪平台层垂直距离超过 128 → 无法激活，保持空挂机点。
        MultiFarmToolOptions o = makeToolOptions();
        o.autoSpawnPlaneY = false;
        o.spawnPlaneY = 39;
        o.autoToolY = false;
        o.toolY = -89;  // 钳制到 -64 → |ΔY| = 103 < 128，仍可激活
        const std::vector<MultiFarmToolChunk> chunks = makeSyntheticGrid(10, kWeightScale, 1, 3);
        const MultiFarmToolBuildResult r = buildMultiFarmTools(chunks, o);
        check(!r.tools.empty(), "far-but-within-128 builder tools non-empty");
    }
}

// 端到端：planMultiFarm 输出必须带自动 Y 与有效覆盖恒等式；与独立评估一致。
void testPlanIntegration()
{
    MultiFarmOptions opt;
    opt.version = Version::Java;
    opt.seed = 12345;
    opt.centerX = 0;
    opt.centerZ = 0;
    opt.searchHalf = 512;
    opt.scatterHalf = 128;
    opt.portalCount = 4;
    opt.timeBudgetMs = 0;
    opt.threads = 2;
    opt.isSlimeChunk = [](int cx, int cz) { return SlimeEngine::isSlimeChunkJava(12345, cx, cz); };
    opt.chunkWeight = [](int, int) { return 1.0; };
    const MultiFarmResult res = planMultiFarm(opt);
    check(res.ok && !res.best.empty(), "integration plan ok");
    if (!res.ok || res.best.empty()) return;
    const MultiFarmPlan& plan = res.best.front();
    check(static_cast<int>(plan.portals.size()) == 4, "integration K=4");
    check(!plan.tools.empty(), "integration tools non-empty");
    check(plan.toolY == 39 && plan.spawnPlaneY == 39, "integration auto Y=39");
    bool allY39 = true;
    for (const MultiFarmTool& t : plan.tools) allY39 = allY39 && t.y == 39;
    check(allY39, "integration all tools Y=39");
    check(plan.coverageExact, "integration coverage exact");
    check(plan.effectiveScoreScaled > 0, "integration effective score positive");
    check(plan.effectiveScoreScaled <= plan.scoreScaled, "integration effective <= raw");
    check(plan.suppressedScoreScaled + plan.unactivatedScoreScaled +
                  plan.effectiveScoreScaled ==
              plan.scoreScaled,
          "integration coverage invariant");

    // 用窗口并集 + 史莱姆回调独立重建目标块，再与 plan 的统计逐项对照。
    std::unordered_map<int64_t, Mask> targets;
    for (const MultiFarmWindow& w : plan.windows) {
        const int minCX = (w.minX >= 0) ? w.minX / 16 : -((-w.minX + 15) / 16);
        const int maxCX = (w.maxX >= 0) ? w.maxX / 16 : -((-w.maxX + 15) / 16);
        const int minCZ = (w.minZ >= 0) ? w.minZ / 16 : -((-w.minZ + 15) / 16);
        const int maxCZ = (w.maxZ >= 0) ? w.maxZ / 16 : -((-w.maxZ + 15) / 16);
        for (int cz = minCZ; cz <= maxCZ; ++cz) {
            for (int cx = minCX; cx <= maxCX; ++cx) {
                if (!SlimeEngine::isSlimeChunkJava(12345, cx, cz)) continue;
                const int x0 = (std::max)(w.minX, cx * 16);
                const int x1 = (std::min)(w.maxX, cx * 16 + 15);
                const int z0 = (std::max)(w.minZ, cz * 16);
                const int z1 = (std::min)(w.maxZ, cz * 16 + 15);
                if (x1 < x0 || z1 < z0) continue;
                Mask& m = targets[chunkKey(cx, cz)];
                for (int z = z0; z <= z1; ++z) {
                    for (int x = x0; x <= x1; ++x)
                        setBlock(m, x - cx * 16, z - cz * 16);
                }
            }
        }
    }
    std::vector<MultiFarmToolChunk> chunks;
    chunks.reserve(targets.size());
    for (const auto& kv : targets) {
        MultiFarmToolChunk c;
        c.cx = static_cast<int>(kv.first >> 32);
        c.cz = static_cast<int>(static_cast<int32_t>(kv.first & 0xffffffffULL));
        c.weightScaled = kWeightScale;
        c.blocks = kv.second;
        chunks.push_back(c);
    }
    MultiFarmToolOptions toolOpts;
    const MultiFarmToolCoverage evaluated = evaluateMultiFarmToolCoverage(chunks, plan.tools, toolOpts);
    check(evaluated.rawScoreScaled == plan.scoreScaled, "integration raw equals plan score");
    check(evaluated.effectiveScoreScaled == plan.effectiveScoreScaled,
          "integration effective equals plan field");
    check(evaluated.suppressedScoreScaled == plan.suppressedScoreScaled,
          "integration suppressed equals plan field");
    check(evaluated.activatedBlocks + evaluated.unactivatedBlocks == evaluated.rawBlocks,
          "integration activation split sums");
    check(evaluated.activatedScoreScaled <= evaluated.rawScoreScaled, "integration activation <= raw");
    checkCoverageMatchesNaive(evaluated, chunks, plan.tools, 39, "integration naive cross-check");

    std::printf(
        "integration: K=%zu tools=%zu Y=%d raw=%.3f effective=%.3f suppressed=%.3f "
        "unactivated=%.3f exact=%d\n",
        plan.portals.size(), plan.tools.size(), plan.toolY, plan.score,
        plan.effectiveScore, static_cast<double>(plan.suppressedScoreScaled) / kWeightScale,
        static_cast<double>(plan.unactivatedScoreScaled) / kWeightScale,
        plan.coverageExact ? 1 : 0);
}

} // namespace

int main()
{
    testResolveY();
    testYWithinSpawnBand();
    testSamePlaneCircleGeometry();
    testMultiToolSuppressionUnion();
    testIndependentSuppression();
    test3DVerticalOffset();
    testBuilderSparseDeterministic();
    testBuilderDenseSuppressionAccounted();
    testBuilderCancelAndEmpty();
    testPlanIntegration();

    if (g_fail == 0) {
        std::printf("multi_farm_tools_tests: OK\n");
        return 0;
    }
    std::printf("multi_farm_tools_tests: %d failure(s)\n", g_fail);
    return 1;
}
