// v3.15.5：多人农场假人（工具人）最小玩家数 / 完整覆盖测试（不依赖 GUI）。
//
// 覆盖（与 docs/research/3.15.5/afk_min_player_coverage.md 对应）：
// - Java 1.18+ 版本门槛（版本表判定；核心 planMultiFarm 兜底拒绝在 multi_farm_test 中）；
// - 锁定几何：农场平台层 Y0=-63（Java 1.18+ 世界最低层 -64 +1）、全部假人固定 Y=-38
//   （平台上方 Δ=25 > 24 禁刷半径）⇒ 平台层是半径 R = sqrt(128²-25²) ≈ 125.536 的实心圆盘；
// - 逐 1×1 格朴素参考（直接按 2D 圆盘距离）与 evaluate/audit 三种实现交叉一致；
// - 合成目标上的完整覆盖（未覆盖目标格 = 0、禁刷违规 = 0、全部假人 Y=-38、逐格独立验证）；
// - 最少玩家数 vs 旧（3.15.2 环带）贪心 / 改进前基线：新优化器玩家数不得更多；
// - 独立集下界 API：精确最优合成用例（下界 == 玩家数 ⇒ 已证最优）；
// - 真实配置矩阵 10 例：raw 得分与旧算法逐位一致、完整覆盖、玩家数 <= 旧、玩家数 >= 下界；
// - raw 窗口得分口径不变：独立重建「窗口并集 ∩ 史莱姆 ∩ 权重>0」后逐位相等；
// - 确定性（同输入同输出）、取消路径、规模上限显式报告（不静默降级）；
// - 端到端 planMultiFarm 接线。

#include "core/BiomeMap.h"
#include "core/MultiFarmPlanner.h"
#include "core/MultiFarmTools.h"
#include "core/SlimeEngine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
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
    if (full) c.blocks = Mask{ ~0ULL, ~0ULL, ~0ULL, ~0ULL };
    return c;
}

int versionIdByLabel(const char* label)
{
    for (const auto& v : javaVersionOptions())
        if (std::string(v.label) == label) return v.id;
    return -1;
}

MultiFarmToolGeometry platformGeometry()
{
    return multiFarmDefaultToolGeometry();
}

// 逐 1×1 格朴素参考：直接按「3D 球 ∩ 平台层」的 2D 圆盘（激活 R、禁刷 r），
// 不含原版「目标区块中心水平 128」规则（锁定规格只建模圆盘；见研究文档局限）。
struct RefCoverage {
    int64_t raw = 0;
    int64_t covered = 0;
    int64_t suppressed = 0;
    int64_t effective = 0;
    int64_t uncovered = 0;
    int64_t rawBlocks = 0;
    int64_t coveredBlocks = 0;
    int64_t suppressedBlocks = 0;
    int64_t effectiveBlocks = 0;
    int64_t uncoveredBlocks = 0;
    int64_t overlapBlocks = 0;
};

RefCoverage naiveCoverage(const std::vector<MultiFarmToolChunk>& chunks,
                          const std::vector<MultiFarmTool>& tools,
                          const MultiFarmToolGeometry& geometry)
{
    RefCoverage ref;
    const int64_t actR2 = geometry.activationRadiusSquared();
    const int64_t supR2 = geometry.suppressionRadiusSquared();
    for (const MultiFarmToolChunk& c : chunks) {
        for (int lz = 0; lz < 16; ++lz) {
            for (int lx = 0; lx < 16; ++lx) {
                if (!getBlock(c.blocks, lx, lz)) continue;
                const int64_t bx = static_cast<int64_t>(c.cx) * 16 + lx;
                const int64_t bz = static_cast<int64_t>(c.cz) * 16 + lz;
                bool covered = false;
                bool suppressed = false;
                int64_t diskHits = 0;
                for (const MultiFarmTool& t : tools) {
                    const int64_t dx = bx - t.x;
                    const int64_t dz = bz - t.z;
                    const int64_t d2 = dx * dx + dz * dz;
                    if (geometry.activationRadiusSquared() >= 0 && d2 <= actR2) {
                        covered = true;
                        ++diskHits;
                    }
                    if (supR2 >= 0 && d2 <= supR2) suppressed = true;
                }
                const int64_t w = c.weightScaled;
                ++ref.rawBlocks;
                ref.raw += w;
                if (covered) {
                    ++ref.coveredBlocks;
                    ref.covered += w;
                }
                if (suppressed) {
                    ++ref.suppressedBlocks;
                    ref.suppressed += w;
                }
                if (covered && !suppressed) {
                    ++ref.effectiveBlocks;
                    ref.effective += w;
                }
                if (diskHits > 0) ref.overlapBlocks += diskHits - 1;
            }
        }
    }
    const int64_t rawTotal = ref.raw;
    ref.uncoveredBlocks = ref.rawBlocks - ref.effectiveBlocks;
    ref.uncovered = rawTotal - ref.effective;
    return ref;
}

void checkCoverageMatchesNaive(const MultiFarmToolCoverage& got,
                               const std::vector<MultiFarmToolChunk>& chunks,
                               const std::vector<MultiFarmTool>& tools,
                               const MultiFarmToolGeometry& geometry, const char* what)
{
    const RefCoverage ref = naiveCoverage(chunks, tools, geometry);
    const bool ok = got.rawScoreScaled == ref.raw && got.coveredScoreScaled == ref.covered &&
                    got.suppressedScoreScaled == ref.suppressed &&
                    got.effectiveScoreScaled == ref.effective &&
                    got.uncoveredScoreScaled == ref.uncovered && got.rawBlocks == ref.rawBlocks &&
                    got.coveredBlocks == ref.coveredBlocks &&
                    got.suppressedBlocks == ref.suppressedBlocks &&
                    got.effectiveBlocks == ref.effectiveBlocks &&
                    got.uncoveredBlocks == ref.uncoveredBlocks &&
                    got.overlapBlocks == ref.overlapBlocks;
    if (!ok) {
        std::fprintf(stderr,
                     "FAIL: %s mismatch raw=%lld/%lld cov=%lld/%lld sup=%lld/%lld eff=%lld/%lld "
                     "unc=%lld/%lld overlap=%lld/%lld\n",
                     what, static_cast<long long>(got.rawScoreScaled),
                     static_cast<long long>(ref.raw), static_cast<long long>(got.coveredScoreScaled),
                     static_cast<long long>(ref.covered),
                     static_cast<long long>(got.suppressedScoreScaled),
                     static_cast<long long>(ref.suppressed),
                     static_cast<long long>(got.effectiveScoreScaled),
                     static_cast<long long>(ref.effective),
                     static_cast<long long>(got.uncoveredScoreScaled),
                     static_cast<long long>(ref.uncovered),
                     static_cast<long long>(got.overlapBlocks),
                     static_cast<long long>(ref.overlapBlocks));
        ++g_fail;
    }
    check(got.consistent(), what);
}

// 独立逐格验证：全部目标格都被 ≥1 个激活圆盘覆盖，且不在任何 24 禁刷圆盘内。
// 返回未覆盖格数；用朴素 1×1 循环（不复用评估器的块掩码路径）。
int64_t bruteUncoveredCount(const std::vector<MultiFarmToolChunk>& chunks,
                            const std::vector<MultiFarmTool>& tools,
                            const MultiFarmToolGeometry& geometry)
{
    const int64_t actR2 = geometry.activationRadiusSquared();
    const int64_t supR2 = geometry.suppressionRadiusSquared();
    int64_t uncovered = 0;
    for (const MultiFarmToolChunk& c : chunks) {
        for (int lz = 0; lz < 16; ++lz) {
            for (int lx = 0; lx < 16; ++lx) {
                if (!getBlock(c.blocks, lx, lz)) continue;
                const int64_t bx = static_cast<int64_t>(c.cx) * 16 + lx;
                const int64_t bz = static_cast<int64_t>(c.cz) * 16 + lz;
                bool covered = false;
                bool suppressed = false;
                for (const MultiFarmTool& t : tools) {
                    const int64_t dx = bx - t.x;
                    const int64_t dz = bz - t.z;
                    const int64_t d2 = dx * dx + dz * dz;
                    if (actR2 >= 0 && d2 <= actR2) covered = true;
                    if (supR2 >= 0 && d2 <= supR2) suppressed = true;
                }
                if (!covered || suppressed) ++uncovered;
            }
        }
    }
    return uncovered;
}

std::vector<MultiFarmToolChunk> makeSyntheticGrid(int side, int64_t weight, int modA, int modB)
{
    // 约 10% 史莱姆区块（与 3.15.2 测试同款确定性稀疏网格）。
    std::vector<MultiFarmToolChunk> chunks;
    for (int cz = 0; cz < side; ++cz)
        for (int cx = 0; cx < side; ++cx) {
            if ((cx * modA + cz * modB) % 10 != 0) continue;
            chunks.push_back(makeChunk(cx, cz, weight));
        }
    return chunks;
}

std::vector<MultiFarmToolChunk> makeDenseGrid(int side, int64_t weight)
{
    std::vector<MultiFarmToolChunk> chunks;
    chunks.reserve(static_cast<size_t>(side) * static_cast<size_t>(side));
    for (int cz = 0; cz < side; ++cz)
        for (int cx = 0; cx < side; ++cx) chunks.push_back(makeChunk(cx, cz, weight));
    return chunks;
}

// 从方案窗口独立重建目标区块集合（窗口并集 ∩ 史莱姆区块 ∩ 权重>0 的 1×1 格），
// 与计划器内 buildTools 的口径一致；用于 raw 得分逐位核对与下界计算。
template <typename SlimeFn, typename WeightFn>
std::vector<MultiFarmToolChunk> rebuildTargetChunks(const MultiFarmPlan& plan, SlimeFn isSlime,
                                                    WeightFn weightAt)
{
    std::unordered_map<int64_t, Mask> targets;
    for (const MultiFarmWindow& w : plan.windows) {
        const int minCX = (w.minX >= 0) ? w.minX / 16 : -((-w.minX + 15) / 16);
        const int maxCX = (w.maxX >= 0) ? w.maxX / 16 : -((-w.maxX + 15) / 16);
        const int minCZ = (w.minZ >= 0) ? w.minZ / 16 : -((-w.minZ + 15) / 16);
        const int maxCZ = (w.maxZ >= 0) ? w.maxZ / 16 : -((-w.maxZ + 15) / 16);
        for (int cz = minCZ; cz <= maxCZ; ++cz) {
            for (int cx = minCX; cx <= maxCX; ++cx) {
                if (!isSlime(cx, cz)) continue;
                const int x0 = (std::max)(w.minX, cx * 16);
                const int x1 = (std::min)(w.maxX, cx * 16 + 15);
                const int z0 = (std::max)(w.minZ, cz * 16);
                const int z1 = (std::min)(w.maxZ, cz * 16 + 15);
                if (x1 < x0 || z1 < z0) continue;
                Mask& m = targets[chunkKey(cx, cz)];
                for (int z = z0; z <= z1; ++z)
                    for (int x = x0; x <= x1; ++x) setBlock(m, x - cx * 16, z - cz * 16);
            }
        }
    }
    std::vector<MultiFarmToolChunk> chunks;
    chunks.reserve(targets.size());
    for (const auto& kv : targets) {
        const double w = weightAt(static_cast<int>(kv.first >> 32),
                                  static_cast<int>(static_cast<int32_t>(kv.first & 0xffffffffULL)));
        if (w <= 0.0) continue;
        MultiFarmToolChunk c;
        c.cx = static_cast<int>(kv.first >> 32);
        c.cz = static_cast<int>(static_cast<int32_t>(kv.first & 0xffffffffULL));
        c.weightScaled = (std::max)(static_cast<int64_t>(1), std::llround(w * 1e9));
        c.blocks = kv.second;
        chunks.push_back(c);
    }
    std::sort(chunks.begin(), chunks.end(), [](const MultiFarmToolChunk& a, const MultiFarmToolChunk& b) {
        if (a.cz != b.cz) return a.cz < b.cz;
        return a.cx < b.cx;
    });
    return chunks;
}

int64_t targetBlocksOf(const std::vector<MultiFarmToolChunk>& chunks)
{
    int64_t total = 0;
    for (const MultiFarmToolChunk& c : chunks)
        for (uint64_t w : c.blocks) total += static_cast<int64_t>(std::popcount(w));
    return total;
}

// 旧（3.15.2）挂机点贪心：目标 = 区块中心；候选 = 目标 ±(72/51) 偏移；要求整块 16×16
// 落在 24..128 水平环带内。用于对照「新最小玩家数优化器 <= 旧贪心」。
std::vector<MultiFarmTool> legacyRingGreedy(const std::vector<MultiFarmToolChunk>& chunks)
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
            const int64_t key =
                (static_cast<int64_t>(cands[ci].x) << 32) ^ static_cast<uint32_t>(cands[ci].z);
            if (used.count(key)) continue;
            size_t gain = 0;
            for (int idx : cands[ci].cover) gain += covered[static_cast<size_t>(idx)] ? 0 : 1;
            if (gain > bestGain) {
                bestGain = gain;
                best = static_cast<int>(ci);
            }
        }
        if (best < 0) {
            // 兜底：为每个未覆盖区块补一个点（旧实现同样逻辑）。
            for (size_t i = 0; i < targets.size(); ++i) {
                if (covered[i]) continue;
                MultiFarmTool t;
                t.x = targets[i].first + 72;
                t.y = kMultiFarmFixedToolY;
                t.z = targets[i].second;
                tools.push_back(t);
                covered[i] = 1;
                --left;
            }
            break;
        }
        MultiFarmTool t;
        t.x = cands[static_cast<size_t>(best)].x;
        t.y = kMultiFarmFixedToolY;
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

// ------------------------------------------------------------------ 测试

void testJavaVersionGateHelper()
{
    std::printf("\n[版本门槛] Java 1.18+ 判定\n");
    check(isJavaVersion118OrLater(defaultJavaVersionId()), "默认版本（当前正式版）满足 1.18+");
    const int v1182 = versionIdByLabel("1.18.2");
    const int v1171 = versionIdByLabel("1.17.1");
    const int v1165 = versionIdByLabel("1.16.5");
    const int v1211 = versionIdByLabel("1.21.1");
    const int v263 = versionIdByLabel("26.3");
    const int v264 = versionIdByLabel("26.4");
    check(v1182 >= 0 && v1171 >= 0 && v1165 >= 0 && v1211 >= 0 && v263 >= 0 && v264 >= 0,
          "版本表包含 1.18.2/1.17.1/1.16.5/1.21.1/26.3/26.4");
    check(isJavaVersion118OrLater(v1182), "1.18.2 满足门槛");
    check(isJavaVersion118OrLater(v1211), "1.21.1 满足门槛");
    check(isJavaVersion118OrLater(v263), "26.3 满足门槛");
    check(isJavaVersion118OrLater(v264), "26.4 满足门槛");
    check(!isJavaVersion118OrLater(v1171), "1.17.1 不满足门槛");
    check(!isJavaVersion118OrLater(v1165), "1.16.5 不满足门槛");
    check(!isJavaVersion118OrLater(versionIdByLabel("Beta 1.8")), "Beta 1.8 不满足门槛");
    check(!isJavaVersion118OrLater(-1), "未知 id -1 不满足门槛");
    check(!isJavaVersion118OrLater(9999), "未知 id 9999 不满足门槛");
}

void testLockedGeometry()
{
    std::printf("\n[锁定几何] 平台 Y=-63 / 假人 Y=-38 / Δ=25\n");
    const MultiFarmToolGeometry g = platformGeometry();
    check(g.platformY == kMultiFarmJava118PlatformY && g.platformY == -63,
          "平台层 Y0 = -63（世界最低层 -64 + 1）");
    check(g.toolY == kMultiFarmFixedToolY && g.toolY == -38, "全部假人固定 Y=-38");
    check(kMultiFarmToolAbovePlatform == 25, "平台上方 25 格（Δ=25）");
    check(g.activationRadiusSquared() == 128 * 128 - 25 * 25,
          "平台层激活半径平方 = 128²-25² = 15759");
    check(g.suppressionRadiusSquared() == -1,
          "Δ=25 > 24 ⇒ 24 禁刷球够不到平台层（平台层无禁刷区）");
    check(std::abs(g.diskRadius() - std::sqrt(15759.0)) < 1e-9,
          "圆盘半径 = sqrt(128²-25²) ≈ 125.536");
    check(!g.suppressionOnPlatform(), "suppressionOnPlatform() = false");

    // 单区块单假人：中心假人覆盖整块，无禁刷。
    MultiFarmToolOptions o;
    std::vector<MultiFarmToolChunk> chunks{ makeChunk(0, 0, kWeightScale) };
    std::vector<MultiFarmTool> tools{ MultiFarmTool{ 8, -38, 8 } };
    const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(chunks, tools, o);
    check(cov.platformY == -63 && cov.toolY == -38 && cov.toolCount == 1,
          "evaluate 输出锁定几何字段");
    check(cov.coveredBlocks == 256 && cov.effectiveBlocks == 256,
          "中心假人激活整块且有效覆盖整块");
    check(cov.suppressedBlocks == 0, "Δ=25 无禁刷违规");
    check(cov.uncoveredBlocks == 0 && cov.complete, "中心假人完整覆盖单块");
    checkCoverageMatchesNaive(cov, chunks, tools, g, "center tool");

    // 圆盘边界：水平 125 覆盖、126 不覆盖（R²=15759；125²=15625≤15759<15876=126²）。
    {
        MultiFarmToolChunk col = makeChunk(0, 0, kWeightScale, false);
        setBlock(col.blocks, 0, 8);
        std::vector<MultiFarmToolChunk> one{ col };
        std::vector<MultiFarmTool> near{ MultiFarmTool{ 125, -38, 8 } };
        const MultiFarmToolCoverage cNear = evaluateMultiFarmToolCoverage(one, near, o);
        check(cNear.coveredBlocks == 1, "水平 125 在圆盘内");
        check(cNear.suppressedBlocks == 0, "水平 125 无禁刷（Δ=25）");
        std::vector<MultiFarmTool> far{ MultiFarmTool{ 126, -38, 8 } };
        const MultiFarmToolCoverage cFar = evaluateMultiFarmToolCoverage(one, far, o);
        check(cFar.coveredBlocks == 0, "水平 126 在圆盘外（R≈125.536）");
    }
    // 假人放在平台层（Δ=0）时恢复 24 格禁刷内孔：禁刷半径 24，同层语义保留。
    {
        MultiFarmToolOptions samePlane;
        samePlane.geometry = MultiFarmToolGeometry{};
        samePlane.geometry.toolY = kMultiFarmJava118PlatformY; // Δ=0
        const MultiFarmToolGeometry g0 = samePlane.geometry;
        check(g0.suppressionRadiusSquared() == 24 * 24, "Δ=0 时禁刷半径平方 = 576");
        std::vector<MultiFarmTool> center{ MultiFarmTool{ 8, -63, 8 } };
        const MultiFarmToolCoverage c0 = evaluateMultiFarmToolCoverage(chunks, center, samePlane);
        check(c0.suppressedBlocks == 256, "Δ=0 中心假人禁刷整块（同层语义）");
        check(c0.effectiveBlocks == 0, "Δ=0 中心假人有效覆盖 0");
        checkCoverageMatchesNaive(c0, chunks, center, g0, "same-plane tool");
        // 距 24：仍在禁刷球内；距 25：部分禁刷。
        std::vector<MultiFarmTool> d24{ MultiFarmTool{ 24, -63, 8 } };
        const MultiFarmToolCoverage c24 = evaluateMultiFarmToolCoverage(chunks, d24, samePlane);
        check(c24.suppressedBlocks > 0, "Δ=0 距离 24 仍禁刷（distanceSq<=576）");
        checkCoverageMatchesNaive(c24, chunks, d24, g0, "same-plane d24");
        std::vector<MultiFarmTool> d25{ MultiFarmTool{ 25, -63, 8 } };
        const MultiFarmToolCoverage c25 = evaluateMultiFarmToolCoverage(chunks, d25, samePlane);
        check(c25.suppressedBlocks == 222, "Δ=0 距离 25 禁刷带 222 格");
        checkCoverageMatchesNaive(c25, chunks, d25, g0, "same-plane d25");
    }
    // 假人放到平台下方 129 格（Y=66, Δ=-129）：128 球够不到平台层 → 不能激活。
    {
        MultiFarmToolGeometry unreachable = g;
        unreachable.toolY = g.platformY + 129;
        check(unreachable.activationRadiusSquared() == -1, "|Δ|>128 ⇒ 激活半径平方 -1");
        MultiFarmToolOptions opts;
        opts.geometry = unreachable;
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 8, unreachable.toolY, 8 } };
        const MultiFarmToolCoverage cov2 = evaluateMultiFarmToolCoverage(chunks, tools, opts);
        check(cov2.coveredBlocks == 0 && cov2.effectiveBlocks == 0,
              "够不到平台层的假人有效覆盖 0");
        checkCoverageMatchesNaive(cov2, chunks, tools, unreachable, "unreachable tool");
    }
}

void testMultiToolAndVerticalOffsets()
{
    std::printf("\n[评估] 多假人并集 / 跨压制 / ΔY 通用 3D 半径\n");
    MultiFarmToolGeometry g = platformGeometry();
    MultiFarmToolOptions o;
    std::vector<MultiFarmToolChunk> chunks{ makeChunk(0, 0, kWeightScale) };

    // Δ=0（假人放在平台层）时多假人 24 禁刷并集：相距 6 < 2×24，只扣一次。
    {
        MultiFarmToolOptions samePlane;
        samePlane.geometry.toolY = g.platformY;
        const MultiFarmToolGeometry g0 = samePlane.geometry;
        std::vector<MultiFarmTool> one{ MultiFarmTool{ 24, -63, 8 } };
        std::vector<MultiFarmTool> two{ MultiFarmTool{ 24, -63, 8 },
                                       MultiFarmTool{ 30, -63, 8 } };
        const MultiFarmToolCoverage c1 = evaluateMultiFarmToolCoverage(chunks, one, samePlane);
        const MultiFarmToolCoverage c2 = evaluateMultiFarmToolCoverage(chunks, two, samePlane);
        check(c2.suppressedBlocks < c1.suppressedBlocks * 2,
              "多假人禁刷区取并集（重叠只扣一次）");
        checkCoverageMatchesNaive(c2, chunks, two, g0, "two close same-plane tools");
        std::printf("union: tools=1 suppressed=%lld, tools=2 (6 apart) suppressed=%lld (sum=%lld)\n",
                    static_cast<long long>(c1.suppressedBlocks),
                    static_cast<long long>(c2.suppressedBlocks),
                    static_cast<long long>(c1.suppressedBlocks * 2));
    }
    // 跨假人压制：目标格在 B 的激活圆盘内、但在 A 的 24 禁刷圆盘内 ⇒ 不可刷（全局生效）。
    {
        MultiFarmToolChunk chunk = makeChunk(0, 0, kWeightScale, false);
        setBlock(chunk.blocks, 15, 8);
        std::vector<MultiFarmToolChunk> single{ chunk };
        MultiFarmToolOptions samePlane;
        samePlane.geometry.toolY = g.platformY;
        const MultiFarmToolGeometry g0 = samePlane.geometry;
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 32, -63, 8 },
                                          MultiFarmTool{ 72, -63, 8 } };
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(single, tools, samePlane);
        check(cov.coveredBlocks == 1, "远假人激活目标格");
        check(cov.suppressedBlocks == 1, "近假人禁刷目标格");
        check(cov.effectiveBlocks == 0, "跨假人禁刷优先（不可刷）");
        checkCoverageMatchesNaive(cov, single, tools, g0, "cross-tool suppression");
    }
    // ΔY 通用：假人在平台层上方 3 格（Δ=3）：激活半径 sqrt(128²-3²)、禁刷半径 sqrt(24²-3²)。
    {
        MultiFarmToolGeometry g3 = g;
        g3.toolY = g.platformY + 3; // Δ=3
        check(g3.activationRadiusSquared() == 128 * 128 - 9, "Δ=3 激活半径平方");
        check(g3.suppressionRadiusSquared() == 24 * 24 - 9, "Δ=3 禁刷半径平方");
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 8, g3.toolY, 8 } };
        MultiFarmToolOptions opts;
        opts.geometry = g3;
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(chunks, tools, opts);
        check(cov.coveredBlocks == 256, "Δ=3 激活整块");
        check(cov.suppressedBlocks == 256, "Δ=3 整块落入禁刷圆盘（半径 23.81）");
        check(cov.effectiveBlocks == 0, "Δ=3 全部目标格不可刷（禁刷违规如实计入）");
        checkCoverageMatchesNaive(cov, chunks, tools, g3, "delta=3");
    }
    // ΔY=25 与 ΔY=24 的对照（3D 球体在两个方向上的临界）：
    {
        MultiFarmToolGeometry g24 = g;
        g24.toolY = g.platformY + 24;
        check(g24.suppressionRadiusSquared() == 0, "Δ=24 禁刷半径退化为 0（仅同列）");
        MultiFarmToolChunk col = makeChunk(0, 0, kWeightScale, false);
        setBlock(col.blocks, 8, 8);
        std::vector<MultiFarmToolChunk> one{ col };
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 8, g24.toolY, 8 } };
        MultiFarmToolOptions opts;
        opts.geometry = g24;
        const MultiFarmToolCoverage cov = evaluateMultiFarmToolCoverage(one, tools, opts);
        check(cov.suppressedBlocks == 1, "Δ=24 同列目标格被禁刷");
        checkCoverageMatchesNaive(cov, one, tools, g24, "delta=24");
    }
    // 独立审计 auditMultiFarmToolCoverage 与 evaluate 同口径。
    {
        MultiFarmToolChunk c0 = makeChunk(0, 0, kWeightScale, false);
        for (int x = 0; x < 16; ++x) setBlock(c0.blocks, x, (x * 5) % 16);
        MultiFarmToolChunk c1 = makeChunk(1, 0, kWeightScale, false);
        for (int z = 0; z < 16; ++z) setBlock(c1.blocks, z % 16, z);
        std::vector<MultiFarmToolChunk> multi{ c0, c1 };
        std::vector<MultiFarmTool> tools{ MultiFarmTool{ 8, -38, 8 },
                                          MultiFarmTool{ 20, -38, 4 } };
        const MultiFarmToolCoverage e = evaluateMultiFarmToolCoverage(multi, tools, o);
        const MultiFarmToolCoverage a = auditMultiFarmToolCoverage(multi, tools, g);
        check(a.rawBlocks == e.rawBlocks && a.coveredBlocks == e.coveredBlocks &&
                  a.suppressedBlocks == e.suppressedBlocks &&
                  a.effectiveBlocks == e.effectiveBlocks &&
                  a.uncoveredBlocks == e.uncoveredBlocks,
              "独立审计与 evaluate 逐项一致");
        check(a.consistent() && e.consistent(), "审计/评估恒等式一致");
        checkCoverageMatchesNaive(e, multi, tools, g, "audit cross-check evaluate");
        checkCoverageMatchesNaive(a, multi, tools, g, "audit cross-check naive");
    }
}

void testCompleteCoverageSynthetic()
{
    std::printf("\n[完整覆盖] 合成目标\n");
    const MultiFarmToolGeometry g = platformGeometry();
    MultiFarmToolOptions o;

    // 稠密 16×16 区块（256×256 方块）：完整覆盖；全部假人 Y=-38；逐格独立验证。
    {
        const std::vector<MultiFarmToolChunk> chunks = makeDenseGrid(16, kWeightScale);
        const auto t0 = std::chrono::steady_clock::now();
        const MultiFarmToolBuildResult r = buildMultiFarmTools(chunks, o);
        const int64_t buildUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
        check(r.coverage.complete, "dense 16x16 complete coverage");
        check(r.coverage.uncoveredBlocks == 0, "dense 16x16 uncoveredBlocks=0");
        check(r.coverage.suppressedBlocks == 0, "dense 16x16 suppressedBlocks=0");
        check(r.feasible, "dense 16x16 feasible");
        check(r.coverage.exact, "dense 16x16 exact");
        check(!r.tools.empty(), "dense 16x16 tools non-empty");
        check(r.coverage.rawBlocks == 16 * 16 * 256, "dense 16x16 raw target blocks");
        check(r.coverage.effectiveBlocks == r.coverage.rawBlocks,
              "dense 16x16 effective == raw");
        check(r.coverage.effectiveScoreScaled == r.coverage.rawScoreScaled,
              "dense 16x16 effective score == raw score");
        check(bruteUncoveredCount(chunks, r.tools, g) == 0, "dense 16x16 brute-force 逐格完整");
        checkCoverageMatchesNaive(r.coverage, chunks, r.tools, g, "dense builder coverage");
        const MultiFarmToolCoverage evaluated = evaluateMultiFarmToolCoverage(chunks, r.tools, o);
        check(evaluated.effectiveScoreScaled == r.coverage.effectiveScoreScaled &&
                  evaluated.uncoveredBlocks == r.coverage.uncoveredBlocks,
              "dense builder coverage equals evaluate()");
        // v3.15.5 优化器改进：稠密 256×256 方形的最小玩家数 = 4（下界 4 + 构造 4 已证最优）。
        const int lb = multiFarmToolPlayerCountLowerBound(chunks, g);
        check(lb == 4, "dense 256×256 独立集下界 = 4");
        check(r.tools.size() == static_cast<size_t>(lb),
              "dense 256×256 玩家数 = 下界（已证最优，改进前为 5）");
        std::printf("dense 16x16: tools=%zu raw_blocks=%lld uncovered=%lld suppressed=%lld "
                    "R=%.3f lowerBound=%d time=%.1fms\n",
                    r.tools.size(), static_cast<long long>(r.coverage.rawBlocks),
                    static_cast<long long>(r.coverage.uncoveredBlocks),
                    static_cast<long long>(r.coverage.suppressedBlocks), g.diskRadius(), lb,
                    static_cast<double>(buildUs) / 1000.0);
    }
    // 稀疏 40×40 区块（约 10% 史莱姆）：完整覆盖；逐格独立验证。
    {
        const std::vector<MultiFarmToolChunk> chunks = makeSyntheticGrid(40, kWeightScale, 7, 13);
        check(!chunks.empty(), "sparse synthetic chunks non-empty");
        const auto t0 = std::chrono::steady_clock::now();
        const MultiFarmToolBuildResult r = buildMultiFarmTools(chunks, o);
        const int64_t buildUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
        check(r.coverage.complete && r.feasible, "sparse 40x40 complete coverage");
        check(r.coverage.uncoveredBlocks == 0, "sparse 40x40 uncovered=0");
        check(r.coverage.suppressedBlocks == 0, "sparse 40x40 no suppression");
        check(bruteUncoveredCount(chunks, r.tools, g) == 0,
              "sparse 40x40 brute-force 逐格完整");
        checkCoverageMatchesNaive(r.coverage, chunks, r.tools, g, "sparse builder coverage");
        std::printf("sparse 40x40 (~10%% slime): tools=%zu targets=%lld covered=%lld "
                    "uncovered=%lld lowerBound=%d time=%.1fms\n",
                    r.tools.size(), static_cast<long long>(r.coverage.rawBlocks),
                    static_cast<long long>(r.coverage.effectiveBlocks),
                    static_cast<long long>(r.coverage.uncoveredBlocks),
                    multiFarmToolPlayerCountLowerBound(chunks, g),
                    static_cast<double>(buildUs) / 1000.0);
        // v3.15.5 优化器改进：稀疏 40×40 的玩家数从 14 降到 12（下界 9，未证最优）。
        check(r.tools.size() <= 12, "sparse 40x40 玩家数 <= 12（改进前 14）");
        check(multiFarmToolPlayerCountLowerBound(chunks, g) >= 9,
              "sparse 40x40 独立集下界 >= 9");
        check(r.tools.size() >=
                  static_cast<size_t>(multiFarmToolPlayerCountLowerBound(chunks, g)),
              "sparse 40x40 玩家数 >= 下界");
    }
    // 全部假人同一固定高度 Y=-38（平台上方 25 格）。
    {
        const std::vector<MultiFarmToolChunk> chunks = makeSyntheticGrid(20, kWeightScale, 3, 7);
        const MultiFarmToolBuildResult r = buildMultiFarmTools(chunks, o);
        bool allFixed = true;
        for (const MultiFarmTool& t : r.tools) allFixed = allFixed && t.y == kMultiFarmFixedToolY;
        check(allFixed, "builder 全部假人 Y=-38");
        check(r.coverage.toolY == -38 && r.coverage.platformY == -63, "coverage 几何字段锁定");
        check(r.coverage.toolCount == static_cast<int>(r.tools.size()), "toolCount 与列表一致");
    }
}

void testLowerBound()
{
    std::printf("\n[下界] 独立集下界（两两距离 > 2R ⇒ 每盘至多一个）\n");
    const MultiFarmToolGeometry g = platformGeometry();
    MultiFarmToolOptions o;
    check(multiFarmToolPlayerCountLowerBound({}, g) == 0, "空目标下界 = 0");
    {
        const std::vector<MultiFarmToolChunk> one{ makeChunk(0, 0, kWeightScale) };
        check(multiFarmToolPlayerCountLowerBound(one, g) == 1, "单区块下界 = 1");
    }
    {
        // 区块 (0,0) 与 (30,0)：区块内最远格间距 15，两区块最近格水平距离 480-15=465 > 2R。
        const std::vector<MultiFarmToolChunk> two{ makeChunk(0, 0, kWeightScale),
                                                   makeChunk(30, 0, kWeightScale) };
        check(multiFarmToolPlayerCountLowerBound(two, g) == 2, "两个远隔区块下界 = 2");
    }
    {
        // 四角四区块：任意两块最近水平距离都 > 2R。
        const std::vector<MultiFarmToolChunk> four{ makeChunk(0, 0, kWeightScale),
                                                    makeChunk(30, 0, kWeightScale),
                                                    makeChunk(0, 30, kWeightScale),
                                                    makeChunk(30, 30, kWeightScale) };
        check(multiFarmToolPlayerCountLowerBound(four, g) == 4, "四角远隔区块下界 = 4");
    }
    {
        // 稠密方形：四角两两距离 255 > 2R ≈ 251.07 ⇒ 下界 4（构造 4 ⇒ 最优 4）。
        const std::vector<MultiFarmToolChunk> dense = makeDenseGrid(16, kWeightScale);
        check(multiFarmToolPlayerCountLowerBound(dense, g) == 4, "稠密 256×256 下界 = 4");
    }
    {
        // 单区块全目标 = 一个盘，目标格两两距离最大 21.2 < 2R ⇒ 下界 1。
        const std::vector<MultiFarmToolChunk> dense8 = makeDenseGrid(8, kWeightScale);
        const int lb = multiFarmToolPlayerCountLowerBound(dense8, g);
        check(lb == 1, "稠密 128×128 下界 = 1");
        const MultiFarmToolBuildResult r = buildMultiFarmTools(dense8, o);
        check(r.tools.size() == static_cast<size_t>(lb), "稠密 128×128 玩家数 = 下界");
    }
    // 确定性：同输入同输出。
    {
        const std::vector<MultiFarmToolChunk> chunks = makeSyntheticGrid(24, kWeightScale, 3, 7);
        const int a = multiFarmToolPlayerCountLowerBound(chunks, g);
        const int b = multiFarmToolPlayerCountLowerBound(chunks, g);
        check(a == b && a >= 1, "下界确定性");
        const MultiFarmToolBuildResult r = buildMultiFarmTools(chunks, o);
        check(r.tools.size() >= static_cast<size_t>(a), "下界 <= 优化器玩家数");
    }
}

// 已知精确最优的合成实例：玩家数必须等于下界（下界 + 构造 ⇒ 已证最优），且旧贪心不得更少。
void testExactOptimumSynthetic()
{
    std::printf("\n[精确最优] 合成实例：新玩家数 == 下界（已证最优）\n");
    const MultiFarmToolGeometry g = platformGeometry();
    MultiFarmToolOptions o;
    struct Case {
        std::vector<MultiFarmToolChunk> chunks;
        int optimum;
        int legacyHint; // 旧环带贪心在此类实例上的期望（仅打印对照）
        const char* name;
    };
    std::vector<Case> cases;
    cases.push_back(Case{ { makeChunk(0, 0, kWeightScale) }, 1, 1, "单区块" });
    cases.push_back(Case{ { makeChunk(0, 0, kWeightScale), makeChunk(30, 0, kWeightScale) }, 2, 2,
                          "两个远隔区块" });
    cases.push_back(Case{ { makeChunk(0, 0, kWeightScale), makeChunk(30, 0, kWeightScale),
                            makeChunk(0, 30, kWeightScale), makeChunk(30, 30, kWeightScale) },
                          4, 4, "四角远隔区块" });
    cases.push_back(Case{ makeDenseGrid(8, kWeightScale), 1, 2, "稠密 128×128 方形" });
    for (const Case& c : cases) {
        const int lb = multiFarmToolPlayerCountLowerBound(c.chunks, g);
        const MultiFarmToolBuildResult r = buildMultiFarmTools(c.chunks, o);
        const int64_t expectedRaw = targetBlocksOf(c.chunks) * kWeightScale;
        check(r.coverage.complete && r.coverage.uncoveredBlocks == 0,
              "精确最优用例完整覆盖");
        check(r.coverage.rawScoreScaled == expectedRaw, "精确最优用例 raw 得分不变");
        check(lb == c.optimum, "精确最优用例独立集下界 = 已知最优");
        check(r.tools.size() == static_cast<size_t>(c.optimum),
              "精确最优用例玩家数 = 下界 = 已知最优");
        check(bruteUncoveredCount(c.chunks, r.tools, g) == 0, "精确最优用例逐格复核");
        const std::vector<MultiFarmTool> legacy = legacyRingGreedy(c.chunks);
        std::printf("  %-18s: new=%zu optimum=%d legacy=%zu raw=%lld\n", c.name, r.tools.size(),
                    c.optimum, legacy.size(), static_cast<long long>(expectedRaw));
        (void)c.legacyHint;
    }
}

void testMinPlayerCountVsLegacy()
{
    std::printf("\n[最少玩家数] 新优化器 vs 旧（3.15.2 环带）贪心 / 改进前基线\n");
    MultiFarmToolOptions o;
    struct Case {
        std::vector<MultiFarmToolChunk> chunks;
        size_t oldTools; // v3.15.5 合并基线（改进前优化器）
        size_t maxTools; // 改进后回归上界（改进前实测 / 下界证明值）
        const char* name;
    };
    std::vector<Case> cases;
    // 改进前：sparse40=14、sparse24=5、dense8=1。改进后实测：12 / 5 / 1。
    cases.push_back(
        Case{ makeSyntheticGrid(40, kWeightScale, 7, 13), 14, 12, "sparse 40x40 (~10%)" });
    cases.push_back(
        Case{ makeSyntheticGrid(24, kWeightScale, 3, 7), 5, 5, "sparse 24x24 (~10%)" });
    cases.push_back(Case{ makeDenseGrid(8, kWeightScale), 1, 1, "dense 8x8" });
    const MultiFarmToolGeometry g = multiFarmDefaultToolGeometry();
    for (const Case& c : cases) {
        const MultiFarmToolBuildResult r = buildMultiFarmTools(c.chunks, o);
        const std::vector<MultiFarmTool> legacy = legacyRingGreedy(c.chunks);
        const int lb = multiFarmToolPlayerCountLowerBound(c.chunks, g);
        check(r.coverage.complete, c.name);
        check(r.coverage.complete && r.tools.size() <= legacy.size(),
              "新优化器玩家数 <= 旧环带贪心");
        check(r.tools.size() <= c.oldTools, "新优化器玩家数 <= 改进前基线");
        check(r.tools.size() <= c.maxTools, "新优化器玩家数 <= 改进后回归上界");
        check(r.tools.size() >= static_cast<size_t>(lb), "新优化器玩家数 >= 独立集下界");
        std::printf("  %s: new=%zu old=%zu legacy=%zu lowerBound=%d%s targets=%lld\n", c.name,
                    r.tools.size(), c.oldTools, legacy.size(), lb,
                    r.tools.size() == static_cast<size_t>(lb) ? " [已证最优]" : "",
                    static_cast<long long>(r.coverage.rawBlocks));
    }
}

void testDeterminismCancelAndCaps()
{
    std::printf("\n[确定/取消/规模上限]\n");
    const std::vector<MultiFarmToolChunk> chunks = makeSyntheticGrid(20, kWeightScale, 3, 7);
    MultiFarmToolOptions o;
    const MultiFarmToolBuildResult a = buildMultiFarmTools(chunks, o);
    const MultiFarmToolBuildResult b = buildMultiFarmTools(chunks, o);
    check(a.tools.size() == b.tools.size(), "builder deterministic size");
    bool sameTools = a.tools.size() == b.tools.size();
    for (size_t i = 0; i < a.tools.size() && sameTools; ++i) {
        sameTools = a.tools[i].x == b.tools[i].x && a.tools[i].y == b.tools[i].y &&
                    a.tools[i].z == b.tools[i].z;
    }
    check(sameTools, "builder deterministic positions");
    check(a.coverage.effectiveBlocks == b.coverage.effectiveBlocks &&
              a.coverage.rawBlocks == b.coverage.rawBlocks,
          "builder deterministic coverage");

    // 预取消：如实返回 cancelled，不做任何放置，但 raw 统计保留（GUI 结果不会谎报完整）。
    {
        MultiFarmToolOptions c = o;
        std::atomic<bool> cancel{ true };
        c.cancel = &cancel;
        const MultiFarmToolBuildResult r = buildMultiFarmTools(chunks, c);
        check(r.cancelled, "cancelled builder sets cancelled");
        check(r.tools.empty(), "cancelled builder returns empty tools");
        check(!r.coverage.complete && !r.feasible, "cancelled builder not complete/feasible");
        const RefCoverage ref = naiveCoverage(chunks, {}, platformGeometry());
        check(r.coverage.rawScoreScaled == ref.raw, "cancelled builder keeps raw statistic");
    }
    // maxTools 上限：明确报告未完整覆盖（不静默降级）。
    {
        MultiFarmToolOptions limited = o;
        limited.maxTools = 1;
        const std::vector<MultiFarmToolChunk> dense = makeDenseGrid(16, kWeightScale);
        const MultiFarmToolBuildResult r = buildMultiFarmTools(dense, limited);
        check(!r.coverage.complete && !r.feasible, "maxTools=1 不谎报完整覆盖");
        check(r.coverage.uncoveredBlocks > 0, "maxTools=1 显式未覆盖格 > 0");
    }
    // 空目标：空约束自然满足，不产生假人。
    {
        const std::vector<MultiFarmToolChunk> empty;
        const MultiFarmToolBuildResult r = buildMultiFarmTools(empty, o);
        check(r.tools.empty(), "empty targets no tools");
        check(r.coverage.rawBlocks == 0 && r.feasible && r.coverage.complete,
              "empty targets trivially complete");
    }
    // 权重 0 区块：不进目标集合。
    {
        std::vector<MultiFarmToolChunk> zero = makeDenseGrid(4, 0);
        const MultiFarmToolBuildResult r = buildMultiFarmTools(zero, o);
        check(r.tools.empty() && r.coverage.rawBlocks == 0, "zero-weight chunks ignored");
    }
}

void testRawWindowScoreUnchanged()
{
    std::printf("\n[raw 窗口得分] 口径不变（独立重建窗口并集）\n");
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
    check(res.ok && !res.best.empty(), "raw score plan ok");
    if (!res.ok || res.best.empty()) return;
    const MultiFarmPlan& plan = res.best.front();

    // 独立重建「窗口并集 ∩ 史莱姆区块 ∩ 权重>0」的 1×1 目标格（与 evaluate 不同路径）。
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
                for (int z = z0; z <= z1; ++z)
                    for (int x = x0; x <= x1; ++x) setBlock(m, x - cx * 16, z - cz * 16);
            }
        }
    }
    std::vector<MultiFarmToolChunk> chunks;
    chunks.reserve(targets.size());
    int64_t rawBlocks = 0;
    for (const auto& kv : targets) {
        MultiFarmToolChunk c;
        c.cx = static_cast<int>(kv.first >> 32);
        c.cz = static_cast<int>(static_cast<int32_t>(kv.first & 0xffffffffULL));
        c.weightScaled = kWeightScale;
        c.blocks = kv.second;
        for (uint64_t word : kv.second) rawBlocks += static_cast<int64_t>(std::popcount(word));
        chunks.push_back(c);
    }
    const int64_t rebuiltRawScaled = rawBlocks * kWeightScale;
    check(rebuiltRawScaled == plan.scoreScaled, "独立重建 raw == plan.scoreScaled（口径不变）");
    check(plan.score == static_cast<double>(plan.scoreScaled) / kWeightScale,
          "plan.score == scoreScaled/1e9");
    check(plan.coverage.rawScoreScaled == plan.scoreScaled,
          "coverage.rawScoreScaled == plan.scoreScaled");
    check(plan.coverage.rawBlocks == rawBlocks, "coverage.rawBlocks 与独立重建一致");
    check(plan.coverage.effectiveScoreScaled + plan.coverage.uncoveredScoreScaled ==
              plan.coverage.rawScoreScaled,
          "coverage 恒等式（完整覆盖口径）");

    // 窗口得分与目标集合无关地等于「并集加权面积」：同一组窗口用另一个已接受同分方案也一致。
    for (const MultiFarmPlan& p : res.best) {
        check(p.scoreScaled == plan.scoreScaled, "同分方案窗口得分一致");
    }
    std::printf("raw score: score=%.6f scaled=%lld targets=%lld blocks tools=%zu complete=%d\n",
                plan.score, static_cast<long long>(plan.scoreScaled),
                static_cast<long long>(plan.coverage.rawBlocks), plan.tools.size(),
                plan.coverage.complete ? 1 : 0);
}

void testPlanIntegration()
{
    std::printf("\n[端到端] planMultiFarm 接线\n");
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
    check(plan.coverage.platformY == -63 && plan.coverage.toolY == -38,
          "integration 锁定几何 (-63/-38)");
    bool allFixedY = true;
    for (const MultiFarmTool& t : plan.tools) allFixedY = allFixedY && t.y == -38;
    check(allFixedY, "integration 全部假人 Y=-38");
    check(plan.coverage.complete && plan.coverage.uncoveredBlocks == 0,
          "integration 完整覆盖");
    check(plan.coverage.suppressedBlocks == 0, "integration 无禁刷违规");
    check(plan.coverage.effectiveScoreScaled == plan.scoreScaled,
          "integration effective == raw");
    check(plan.coverage.exact, "integration coverage exact");
    check(plan.coverage.consistent(), "integration coverage invariant");
    std::printf("integration: K=%zu tools=%zu platformY=%d toolY=%d raw=%.3f uncovered=%lld "
                "complete=%d\n",
                plan.portals.size(), plan.tools.size(), plan.coverage.platformY,
                plan.coverage.toolY, plan.score,
                static_cast<long long>(plan.coverage.uncoveredBlocks),
                plan.coverage.complete ? 1 : 0);
}

void testPlanIntegrationRealWorld()
{
    // v3.15.5：与 GUI 相同的真实世界配置（真实种子/史莱姆 + 真实群系权重在旧口径层 Y=39），
    // 复现 GUI 探针的搜索参数（K=4、搜索范围 512 方块、收集范围 64 方块、时间预算 60s）。
    std::printf("\n[端到端] 真实群系权重（GUI 口径）\n");
    BiomeMap biome;
    check(biome.init(defaultJavaVersionId(), 0), "real-world biome init");
    MultiFarmOptions opt;
    opt.version = Version::Java;
    opt.seed = 0;
    opt.centerX = 0;
    opt.centerZ = 0;
    opt.searchHalf = 512;
    opt.scatterHalf = 64;
    opt.portalCount = 4;
    opt.timeBudgetMs = 60000;
    opt.threads = 4;
    opt.isSlimeChunk = [](int cx, int cz) { return SlimeEngine::isSlimeChunkJava(0, cx, cz); };
    opt.chunkWeight = [&biome](int cx, int cz) -> double {
        const int bx = cx * 16 + 8;
        const int bz = cz * 16 + 8;
        const int biomeId = biome.biomeAtY(bx, 39, bz, 1);
        if (biomeId < 0) return 0.0;
        return spawnWeight(biomeId, Platform::Java);
    };
    const MultiFarmResult res = planMultiFarm(opt);
    check(res.ok && !res.best.empty(), "real-world plan ok");
    if (!res.ok || res.best.empty()) return;
    const MultiFarmPlan& plan = res.best.front();
    check(static_cast<int>(plan.portals.size()) == 4, "real-world K=4");
    check(!plan.tools.empty(), "real-world tools non-empty");
    check(plan.coverage.rawBlocks > 0, "real-world targets non-empty");
    check(plan.coverage.rawScoreScaled == plan.scoreScaled,
          "real-world coverage.raw == plan.score（窗口得分口径不变）");
    check(plan.coverage.platformY == -63 && plan.coverage.toolY == -38,
          "real-world 锁定几何");
    bool allFixedY = true;
    for (const MultiFarmTool& t : plan.tools) allFixedY = allFixedY && t.y == -38;
    check(allFixedY, "real-world 全部假人 Y=-38");
    check(plan.coverage.complete && plan.coverage.uncoveredBlocks == 0,
          "real-world 完整覆盖");
    check(plan.coverage.suppressedBlocks == 0, "real-world 无禁刷违规");
    std::printf("real-world: K=%zu tools=%zu raw=%.3f blocks=%lld complete=%d\n",
                plan.portals.size(), plan.tools.size(), plan.score,
                static_cast<long long>(plan.coverage.rawBlocks),
                plan.coverage.complete ? 1 : 0);
}

void testRealisticToolCounts()
{
    // v3.15.5 优化器改进回归：真实种子/群系权重 + 全史莱姆两种口径的配置矩阵。
    // 断言：
    //   * 窗口 raw 得分与旧算法逐位一致（本模块只做后处理，不改变搜索/得分口径）；
    //   * 完整覆盖硬约束（未覆盖 0 / 禁刷违规 0）；
    //   * 玩家数 <= 改进前（3.15.5 合并基线，括号内记录旧值）且 >= 独立集下界；
    //   * 下界 == 玩家数即「该实例上已证最优」。
    std::printf("\n[真实配置矩阵] 玩家数 <= 旧算法（raw 得分逐位一致）\n");
    struct Case {
        int seed;
        int searchHalf;
        int scatterHalf;
        int k;
        bool allSlime;
        size_t oldTools;          // 改进前（3.15.5 合并基线）玩家数
        int64_t baselineRawScore; // 改进前窗口得分（逐位回归）
        int64_t baselineRawBlocks;
        const char* name;
    };
    const Case cases[] = {
        { 0, 512, 64, 4, false, 4, 16985676047104LL, 17664, "biome seed0 half512 K4" },
        { 0, 512, 64, 2, false, 4, 14446023759680LL, 14784, "biome seed0 half512 K2" },
        { 1, 512, 64, 4, false, 5, 19287804876160LL, 19648, "biome seed1 half512 K4" },
        { 42, 512, 64, 4, false, 4, 17276968104832LL, 17408, "biome seed42 half512 K4" },
        { 12345, 512, 64, 4, false, 5, 16702890414336LL, 16896, "biome seed12345 half512 K4" },
        { 0, 256, 64, 4, false, 4, 15266681673984LL, 15360, "biome seed0 half256 K4" },
        { 7, 256, 64, 2, false, 5, 15339076917120LL, 15488, "biome seed7 half256 K2" },
        { 12345, 512, 128, 4, true, 7, 23936000000000LL, 23936, "allslime seed12345 half512 K4" },
        { 0, 512, 128, 4, true, 10, 25088000000000LL, 25088, "allslime seed0 half512 K4" },
        { 42, 512, 128, 4, true, 8, 23040000000000LL, 23040, "allslime seed42 half512 K4" },
    };
    int improved = 0;
    int provenOptimal = 0;
    for (const Case& c : cases) {
        BiomeMap biome;
        check(biome.init(defaultJavaVersionId(), c.seed), "matrix biome init");
        MultiFarmOptions opt;
        opt.version = Version::Java;
        opt.seed = c.seed;
        opt.centerX = 0;
        opt.centerZ = 0;
        opt.searchHalf = c.searchHalf;
        opt.scatterHalf = c.scatterHalf;
        opt.portalCount = c.k;
        opt.timeBudgetMs = 0;
        opt.threads = 2;
        opt.isSlimeChunk = [c](int cx, int cz) {
            return SlimeEngine::isSlimeChunkJava(c.seed, cx, cz);
        };
        auto weightAt = [&](int cx, int cz) -> double {
            if (c.allSlime) return 1.0;
            const int biomeId = biome.biomeAtY(cx * 16 + 8, 39, cz * 16 + 8, 1);
            if (biomeId < 0) return 0.0;
            return spawnWeight(biomeId, Platform::Java);
        };
        opt.chunkWeight = weightAt;
        const MultiFarmResult res = planMultiFarm(opt);
        check(res.ok && !res.best.empty(), "matrix plan ok");
        if (!res.ok || res.best.empty()) continue;
        const MultiFarmPlan& p = res.best.front();
        check(static_cast<int>(p.portals.size()) == c.k, "matrix K 一致");
        // raw 口径逐位不变。
        check(p.scoreScaled == c.baselineRawScore, "matrix raw 得分与旧算法逐位一致");
        check(p.coverage.rawScoreScaled == p.scoreScaled, "matrix coverage.raw == plan.score");
        check(p.coverage.rawBlocks == c.baselineRawBlocks, "matrix 目标格数与旧算法一致");
        // 硬约束。
        check(p.coverage.complete && p.coverage.uncoveredBlocks == 0, "matrix 完整覆盖");
        check(p.coverage.suppressedBlocks == 0, "matrix 无禁刷违规");
        check(p.coverage.effectiveScoreScaled == p.scoreScaled, "matrix effective == raw");
        check(p.coverage.consistent(), "matrix coverage 恒等式");
        // 独立重建目标集（窗口并集 ∩ 史莱姆 ∩ 权重>0），核对块数 + 计算下界 + 后处理耗时。
        const std::vector<MultiFarmToolChunk> rebuilt =
            rebuildTargetChunks(p, opt.isSlimeChunk, weightAt);
        check(targetBlocksOf(rebuilt) == p.coverage.rawBlocks, "matrix 重建目标格数一致");
        const int lb = multiFarmToolPlayerCountLowerBound(rebuilt, multiFarmDefaultToolGeometry());
        check(p.tools.size() >= static_cast<size_t>(lb), "matrix 玩家数 >= 独立集下界");
        check(p.tools.size() <= c.oldTools, "matrix 玩家数 <= 旧算法");
        if (p.tools.size() < c.oldTools) ++improved;
        if (p.tools.size() == static_cast<size_t>(lb)) ++provenOptimal;
        // 后处理耗时（仅 buildMultiFarmTools，排除搜索）：与文档中的旧基线对照用。
        const auto tPost0 = std::chrono::steady_clock::now();
        const MultiFarmToolBuildResult post = buildMultiFarmTools(rebuilt, MultiFarmToolOptions{});
        const double postMs =
            static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now() - tPost0)
                                    .count()) /
            1000.0;
        check(post.coverage.complete, "matrix 后处理独立调用完整覆盖");
        std::printf("  %-32s tools=%zu (old %zu) lowerBound=%d%s raw=%lld blocks=%lld "
                    "post=%.2fms\n",
                    c.name, p.tools.size(), c.oldTools, lb,
                    p.tools.size() == static_cast<size_t>(lb) ? " [已证最优]" : "",
                    static_cast<long long>(p.scoreScaled),
                    static_cast<long long>(p.coverage.rawBlocks), postMs);
    }
    std::printf("  矩阵汇总：改进 %d/%zu 例，其中已证最优 %d 例\n", improved,
                sizeof(cases) / sizeof(cases[0]), provenOptimal);
    check(improved >= 5, "真实配置矩阵至少 5 例玩家数下降");
}

} // namespace

int main()
{
    testJavaVersionGateHelper();
    testLockedGeometry();
    testMultiToolAndVerticalOffsets();
    testCompleteCoverageSynthetic();
    testLowerBound();
    testExactOptimumSynthetic();
    testMinPlayerCountVsLegacy();
    testDeterminismCancelAndCaps();
    testRawWindowScoreUnchanged();
    testPlanIntegration();
    testPlanIntegrationRealWorld();
    testRealisticToolCounts();

    if (g_fail == 0) {
        std::printf("multi_farm_tools_tests: OK\n");
        return 0;
    }
    std::printf("multi_farm_tools_tests: %d failure(s)\n", g_fail);
    return 1;
}
