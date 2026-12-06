// v3.15.5：多人农场挂机点（工具人/假人）最小玩家数覆盖优化器实现（Java 1.18+ 锁定几何）。
//
// 几何：农场平台 = 世界最低层+1（1.18+ → Y=-63）；假人全部固定在平台上方 25 格（Y=-38）。
//   Δ=25 > 24 ⇒ 24 禁刷球够不到平台层，平台层没有禁刷区/内孔；128 球与平台层的交是
//   半径 R = sqrt(128²-25²) ≈ 125.536 的实心圆盘 ⇒ 平台层上就是等半径圆盘集合覆盖。
//
// 目标格按 16×16 区块掩码存储；所有几何判定都是逐 1×1 格的圆盘距离（整数平方比较），
// 因此评估/贪心收益都可以按区块做位运算。所有顺序（候选、目标、贪心、修复、删除、交换、
// 微调）都是确定的 ⇒ 同输入同输出；全过程可取消、规模有界。
//
// 优化器结构（v3.15.5 cover 优化：多策略贪心组合 + 更强的 2→1 合并）：
//   1) 候选圆盘中心：目标区块附近 16 格网格 + 区块中心（外扩 ceil(R)，规模超限自适应
//      加粗/抽样，略超预算时保留全部）；
//   2) 3 种确定性贪心（整块优先 / 最左未覆盖优先 / 离质心最远未覆盖优先）各自跑：
//      贪心 → 未覆盖修复 → 删除冗余 → 2→1 合并（候选池优先、最小包围圆兜底）→ 删除；
//   3) 策略间取玩家数最少者（平局保留整块优先 ⇒ 与旧实现同解时输出不变）；
//   4) 次目标微调：保持完整覆盖，最大化逐盘覆盖目标格数（减少圆盘内非目标格）。
// 最终统计再用 evaluateMultiFarmToolCoverage 对全量目标独立重算（与测试同口径）。
// multiFarmToolPlayerCountLowerBound 另给出独立集下界（研究/测试报告最优性用）。

#include "core/MultiFarmTools.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <random>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace slime {
namespace {

constexpr int kChunkSide = 16;
constexpr int kChunk = kChunkSide;
constexpr int kCell = 128; // 候选/假人空间哈希格边长（block）
// 修复阶段在未覆盖格附近搜索圆盘中心的步长（block）。
constexpr int kRepairStep = 16;
// 贪心/修复的「完整区块」奖励：把某个目标区块从未完整覆盖推进到完整覆盖时额外计
// kFullChunkBonus 点收益。纯按新增目标格贪心会把假人浪费在「很多区块只差几格」的碎边上；
// 奖励整块完成可显著减少最终玩家数（尤其稀疏史莱姆区块目标），且不改变硬约束语义。
constexpr int64_t kFullChunkBonus = 64;
// 2→1 交换允许提取的未覆盖格上限（防御性内存/时间保护；超出直接判为不合并）。
constexpr size_t kMaxMecPoints = 65536;
constexpr int kMaxSpacing = 4096;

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
    return (static_cast<int64_t>(floorDiv(x, kCell)) << 32) ^
           static_cast<uint32_t>(floorDiv(z, kCell));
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

// 区块 16×16 格中落在以 (px,pz) 为圆心、平方半径 r2 的圆盘内的位掩码。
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

// 半径平方为 r2 的圆盘包含的整数格数（含圆心格）。
int64_t diskBlockCount(int64_t r2)
{
    if (r2 < 0) return 0;
    const int r = isqrtNonNeg(r2);
    int64_t total = 0;
    for (int dz = -r; dz <= r; ++dz) {
        const int64_t rem = r2 - static_cast<int64_t>(dz) * dz;
        total += 2 * static_cast<int64_t>(isqrtNonNeg(rem)) + 1;
    }
    return total;
}

struct ToolRadii {
    int64_t actR2 = -1; // 平台层水平激活半径平方；<0 表示该玩家够不到平台层
    int64_t supR2 = -1; // 平台层水平禁刷半径平方；<0 表示 24 球够不到平台层
};

ToolRadii toolRadiiFor(const MultiFarmTool& tool, int platformY)
{
    ToolRadii r;
    const int64_t dy = static_cast<int64_t>(platformY) - tool.y;
    const int64_t act = kMultiFarmActivationRadius;
    const int64_t sup = kMultiFarmSuppressionRadius;
    if (dy * dy <= act * act) r.actR2 = act * act - dy * dy;
    if (dy * dy <= sup * sup) r.supR2 = sup * sup - dy * dy;
    return r;
}

// ---------------- 最小包围圆（2→1 交换用；固定种子保证确定性） ----------------
struct PointD {
    double x = 0.0;
    double z = 0.0;
};

struct CircleD {
    double x = 0.0;
    double z = 0.0;
    double r = -1.0;
};

double dist2(const PointD& a, const PointD& b)
{
    const double dx = a.x - b.x;
    const double dz = a.z - b.z;
    return dx * dx + dz * dz;
}

CircleD circleFromTwo(const PointD& a, const PointD& b)
{
    CircleD c;
    c.x = (a.x + b.x) * 0.5;
    c.z = (a.z + b.z) * 0.5;
    c.r = std::sqrt(dist2(a, b)) * 0.5;
    return c;
}

CircleD circleFromThree(const PointD& a, const PointD& b, const PointD& c)
{
    const double ax = a.x;
    const double az = a.z;
    const double bx = b.x;
    const double bz = b.z;
    const double cx = c.x;
    const double cz = c.z;
    const double d = 2.0 * (ax * (bz - cz) + bx * (cz - az) + cx * (az - bz));
    if (std::abs(d) < 1e-12) {
        // 退化（共线）：取最远两点为直径。
        CircleD best = circleFromTwo(a, b);
        const CircleD ac = circleFromTwo(a, c);
        const CircleD bc = circleFromTwo(b, c);
        if (ac.r > best.r) best = ac;
        if (bc.r > best.r) best = bc;
        return best;
    }
    const double a2 = ax * ax + az * az;
    const double b2 = bx * bx + bz * bz;
    const double c2 = cx * cx + cz * cz;
    CircleD out;
    out.x = (a2 * (bz - cz) + b2 * (cz - az) + c2 * (az - bz)) / d;
    out.z = (a2 * (cx - bx) + b2 * (ax - cx) + c2 * (bx - ax)) / d;
    out.r = std::sqrt((ax - out.x) * (ax - out.x) + (az - out.z) * (az - out.z));
    return out;
}

bool insideCircle(const CircleD& c, const PointD& p)
{
    // 1e-9 容差：点坐标是整数，半径来自 sqrt，浮点误差远小于 1e-9。
    return dist2(p, PointD{ c.x, c.z }) <= c.r * c.r + 1e-9;
}

// 随机增量最小包围圆（Welzl 迭代形式）；固定种子 ⇒ 确定性。
CircleD minimalEnclosingCircle(std::vector<PointD>& pts)
{
    CircleD c;
    if (pts.empty()) return c;
    std::mt19937 rng(0x5EED3155u);
    std::shuffle(pts.begin(), pts.end(), rng);
    c = CircleD{ pts[0].x, pts[0].z, 0.0 };
    for (size_t i = 1; i < pts.size(); ++i) {
        if (insideCircle(c, pts[i])) continue;
        c = CircleD{ pts[i].x, pts[i].z, 0.0 };
        for (size_t j = 0; j < i; ++j) {
            if (insideCircle(c, pts[j])) continue;
            c = circleFromTwo(pts[i], pts[j]);
            for (size_t k = 0; k < j; ++k) {
                if (insideCircle(c, pts[k])) continue;
                c = circleFromThree(pts[i], pts[j], pts[k]);
            }
        }
    }
    return c;
}

// 找整数中心，使其到所有点的距离 <= radius（点坐标整数，radius 为实数）。
// 原理：先求最小包围圆；若 MEC 半径 > radius 则不存在；否则 MEC 圆心附近 margin=radius-MEC.r
// 内任意点都可行 —— 先试最近整数及邻域；margin 很小时可行整数点只可能在圆心附近小方框内。
bool findIntegerDiskCenter(const std::vector<PointD>& pts, double radius, int& outX, int& outZ)
{
    if (pts.empty() || radius < 0.0) return false;
    std::vector<PointD> work = pts;
    const CircleD mec = minimalEnclosingCircle(work);
    if (mec.r > radius + 1e-9) return false;
    const double margin = radius - mec.r + 1e-9;
    const double r2 = radius * radius + 1e-9;
    auto coversAll = [&pts, r2](int x, int z) {
        for (const PointD& p : pts) {
            const double dx = p.x - x;
            const double dz = p.z - z;
            if (dx * dx + dz * dz > r2) return false;
        }
        return true;
    };
    const int bx = static_cast<int>(std::llround(mec.x));
    const int bz = static_cast<int>(std::llround(mec.z));
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (coversAll(bx + dx, bz + dz)) {
                outX = bx + dx;
                outZ = bz + dz;
                return true;
            }
        }
    }
    // 小 margin 情况：可行整数中心必然在 MEC 圆心 margin 范围内，穷举该小方框。
    if (margin > 4.0) return false; // 理论上不会发生（round 候选应已命中），防御性退出
    const int x0 = static_cast<int>(std::floor(mec.x - margin));
    const int x1 = static_cast<int>(std::ceil(mec.x + margin));
    const int z0 = static_cast<int>(std::floor(mec.z - margin));
    const int z1 = static_cast<int>(std::ceil(mec.z + margin));
    for (int z = z0; z <= z1; ++z) {
        for (int x = x0; x <= x1; ++x) {
            if (coversAll(x, z)) {
                outX = x;
                outZ = z;
                return true;
            }
        }
    }
    return false;
}

} // namespace

// ---------------------------------------------------------------------------
// 几何常量
// ---------------------------------------------------------------------------

int64_t multiFarmActivationRadiusSquared(int deltaY)
{
    const int64_t dy = deltaY;
    const int64_t r = kMultiFarmActivationRadius;
    const int64_t d2 = dy * dy;
    if (d2 > r * r) return -1;
    return r * r - d2;
}

int64_t multiFarmSuppressionRadiusSquared(int deltaY)
{
    const int64_t dy = deltaY;
    const int64_t r = kMultiFarmSuppressionRadius;
    const int64_t d2 = dy * dy;
    if (d2 > r * r) return -1;
    return r * r - d2;
}

double multiFarmDiskRadius(int deltaY)
{
    const int64_t r2 = multiFarmActivationRadiusSquared(deltaY);
    if (r2 < 0) return 0.0;
    return std::sqrt(static_cast<double>(r2));
}

MultiFarmToolGeometry multiFarmDefaultToolGeometry() noexcept
{
    return MultiFarmToolGeometry{};
}

bool MultiFarmToolCoverage::consistent() const
{
    return effectiveBlocks + uncoveredBlocks == rawBlocks &&
           effectiveScoreScaled + uncoveredScoreScaled == rawScoreScaled &&
           effectiveBlocks <= coveredBlocks && coveredBlocks <= rawBlocks &&
           effectiveBlocks + suppressedBlocks <= rawBlocks && uncoveredBlocks >= 0;
}

double MultiFarmToolCoverage::coverageFraction() const
{
    if (rawBlocks <= 0) return 0.0;
    return static_cast<double>(effectiveBlocks) / static_cast<double>(rawBlocks);
}

// ---------------------------------------------------------------------------
// 评估（块级精确）
// ---------------------------------------------------------------------------

MultiFarmToolCoverage evaluateMultiFarmToolCoverage(const std::vector<MultiFarmToolChunk>& chunks,
                                                    const std::vector<MultiFarmTool>& tools,
                                                    const MultiFarmToolOptions& opts)
{
    MultiFarmToolCoverage cov;
    cov.platformY = opts.geometry.platformY;
    cov.toolY = opts.geometry.toolY;
    cov.diskRadius = opts.geometry.diskRadius();
    cov.toolCount = static_cast<int>(tools.size());

    std::vector<ToolRadii> radii;
    radii.reserve(tools.size());
    for (const MultiFarmTool& t : tools) radii.push_back(toolRadiiFor(t, cov.platformY));
    for (const ToolRadii& tr : radii) cov.diskAreaBlocks += diskBlockCount(tr.actR2);

    // 假人空间哈希：每个假人只属于一个格，按格取候选不会重复。
    std::unordered_map<int64_t, std::vector<int>> toolCells;
    toolCells.reserve(tools.size() * 2 + 1);
    for (size_t i = 0; i < tools.size(); ++i)
        toolCells[cellKey(tools[i].x, tools[i].z)].push_back(static_cast<int>(i));

    const int gatherRadius = kMultiFarmActivationRadius + kChunkSide;
    int64_t perDiskTargetCovered = 0;

    for (const MultiFarmToolChunk& chunk : chunks) {
        if (chunk.weightScaled <= 0) continue;
        bool anyTarget = false;
        for (uint64_t w : chunk.blocks) anyTarget = anyTarget || w != 0;
        if (!anyTarget) continue;

        Mask act{ 0, 0, 0, 0 };
        Mask sup{ 0, 0, 0, 0 };
        const int baseX = chunk.cx * kChunkSide;
        const int baseZ = chunk.cz * kChunkSide;
        const int cellXMin = floorDiv(baseX - gatherRadius, kCell);
        const int cellXMax = floorDiv(baseX + kChunkSide - 1 + gatherRadius, kCell);
        const int cellZMin = floorDiv(baseZ - gatherRadius, kCell);
        const int cellZMax = floorDiv(baseZ + kChunkSide - 1 + gatherRadius, kCell);
        for (int gz = cellZMin; gz <= cellZMax; ++gz) {
            for (int gx = cellXMin; gx <= cellXMax; ++gx) {
                const auto it = toolCells.find(cellKey(gx * kCell, gz * kCell));
                if (it == toolCells.end()) continue;
                for (int ti : it->second) {
                    const MultiFarmTool& tool = tools[static_cast<size_t>(ti)];
                    const ToolRadii& tr = radii[static_cast<size_t>(ti)];
                    if (tr.actR2 >= 0) {
                        Mask a;
                        circleChunkMask(tool.x, tool.z, chunk.cx, chunk.cz, tr.actR2, a);
                        maskAnd(a, chunk.blocks);
                        if (maskAny(a)) {
                            maskOr(act, a);
                            perDiskTargetCovered += maskPopcount(a);
                        }
                    }
                    if (tr.supR2 >= 0) {
                        Mask s;
                        circleChunkMask(tool.x, tool.z, chunk.cx, chunk.cz, tr.supR2, s);
                        maskAnd(s, chunk.blocks);
                        maskOr(sup, s);
                    }
                }
            }
        }

        Mask eff = act;
        maskAndNot(eff, sup);
        const int64_t w = chunk.weightScaled;
        const int blocks = maskPopcount(chunk.blocks);
        const int activated = maskPopcount(act);
        const int suppressed = maskPopcount(sup);
        const int effective = maskPopcount(eff);
        cov.rawBlocks += blocks;
        cov.coveredBlocks += activated;
        cov.suppressedBlocks += suppressed;
        cov.effectiveBlocks += effective;
        cov.rawScoreScaled += static_cast<int64_t>(blocks) * w;
        cov.coveredScoreScaled += static_cast<int64_t>(activated) * w;
        cov.suppressedScoreScaled += static_cast<int64_t>(suppressed) * w;
        cov.effectiveScoreScaled += static_cast<int64_t>(effective) * w;
    }
    cov.uncoveredBlocks = cov.rawBlocks - cov.effectiveBlocks;
    cov.uncoveredScoreScaled = cov.rawScoreScaled - cov.effectiveScoreScaled;
    cov.nonTargetDiskBlocks = cov.diskAreaBlocks - perDiskTargetCovered;
    cov.overlapBlocks = perDiskTargetCovered - cov.coveredBlocks;
    cov.complete = cov.rawBlocks >= 0 && cov.uncoveredBlocks == 0;
    (void)perDiskTargetCovered;
    return cov;
}

// ---------------------------------------------------------------------------
// 独立覆盖审计（逐 1×1 格朴素实现，不复用块掩码路径）
// ---------------------------------------------------------------------------

MultiFarmToolCoverage auditMultiFarmToolCoverage(const std::vector<MultiFarmToolChunk>& chunks,
                                                 const std::vector<MultiFarmTool>& tools,
                                                 const MultiFarmToolGeometry& geometry)
{
    MultiFarmToolCoverage cov;
    cov.platformY = geometry.platformY;
    cov.toolY = geometry.toolY;
    cov.diskRadius = geometry.diskRadius();
    cov.toolCount = static_cast<int>(tools.size());

    std::vector<ToolRadii> radii;
    radii.reserve(tools.size());
    for (const MultiFarmTool& t : tools) radii.push_back(toolRadiiFor(t, cov.platformY));
    for (const ToolRadii& tr : radii) cov.diskAreaBlocks += diskBlockCount(tr.actR2);

    for (const MultiFarmToolChunk& chunk : chunks) {
        if (chunk.weightScaled <= 0) continue;
        for (int lz = 0; lz < kChunkSide; ++lz) {
            for (int lx = 0; lx < kChunkSide; ++lx) {
                const int bit = lz * kChunkSide + lx;
                if (((chunk.blocks[bit >> 6] >> (bit & 63)) & 1ULL) == 0ULL) continue;
                const int64_t bx = static_cast<int64_t>(chunk.cx) * kChunkSide + lx;
                const int64_t bz = static_cast<int64_t>(chunk.cz) * kChunkSide + lz;
                bool covered = false;
                bool suppressed = false;
                int64_t perDiskCover = 0;
                for (size_t ti = 0; ti < tools.size(); ++ti) {
                    const ToolRadii& tr = radii[ti];
                    if (tr.actR2 < 0 && tr.supR2 < 0) continue;
                    const int64_t dx = bx - tools[ti].x;
                    const int64_t dz = bz - tools[ti].z;
                    const int64_t d2 = dx * dx + dz * dz;
                    if (tr.actR2 >= 0 && d2 <= tr.actR2) {
                        covered = true;
                        ++perDiskCover;
                    }
                    if (tr.supR2 >= 0 && d2 <= tr.supR2) suppressed = true;
                }
                const bool effective = covered && !suppressed;
                const int64_t w = chunk.weightScaled;
                ++cov.rawBlocks;
                cov.rawScoreScaled += w;
                if (covered) {
                    ++cov.coveredBlocks;
                    cov.coveredScoreScaled += w;
                }
                if (suppressed) {
                    ++cov.suppressedBlocks;
                    cov.suppressedScoreScaled += w;
                }
                if (effective) {
                    ++cov.effectiveBlocks;
                    cov.effectiveScoreScaled += w;
                }
                cov.overlapBlocks += perDiskCover > 0 ? perDiskCover - 1 : 0;
            }
        }
    }
    cov.uncoveredBlocks = cov.rawBlocks - cov.effectiveBlocks;
    cov.uncoveredScoreScaled = cov.rawScoreScaled - cov.effectiveScoreScaled;
    cov.nonTargetDiskBlocks = cov.diskAreaBlocks - (cov.coveredBlocks + cov.overlapBlocks);
    cov.complete = cov.rawBlocks >= 0 && cov.uncoveredBlocks == 0;
    return cov;
}

// ---------------------------------------------------------------------------
// 最少玩家数下界（独立集）
// ---------------------------------------------------------------------------

int multiFarmToolPlayerCountLowerBound(const std::vector<MultiFarmToolChunk>& chunks,
                                       const MultiFarmToolGeometry& geometry)
{
    const int64_t actR2 = geometry.activationRadiusSquared();
    if (actR2 < 0) return 0; // 假人够不到平台层：本下界不适用（也无法覆盖任何目标格）
    const int64_t twoR2 = 4 * actR2;

    // 目标格（权重>0 且含目标格的区块），按 (cz,cx) 排序保证与输入容器顺序无关。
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

    struct PointI {
        int64_t x = 0;
        int64_t z = 0;
    };
    // 防御性上限：目标格数超限时按固定步长抽样（子集的独立集也是原集的合法下界）。
    constexpr size_t kLowerBoundMaxCells = 65536;
    constexpr size_t kLowerBoundMaxSet = 128;
    size_t totalCells = 0;
    for (const MultiFarmToolChunk& c : targets)
        for (int wi = 0; wi < 4; ++wi)
            totalCells += static_cast<size_t>(std::popcount(c.blocks[static_cast<size_t>(wi)]));
    if (totalCells == 0) return 0;
    const size_t cellStride = (totalCells + kLowerBoundMaxCells - 1) / kLowerBoundMaxCells;
    std::vector<PointI> pts;
    pts.reserve((std::min)(totalCells, kLowerBoundMaxCells));
    size_t cellIndex = 0;
    for (const MultiFarmToolChunk& c : targets) {
        const int64_t baseX = static_cast<int64_t>(c.cx) * kChunkSide;
        const int64_t baseZ = static_cast<int64_t>(c.cz) * kChunkSide;
        for (int wi = 0; wi < 4; ++wi) {
            uint64_t word = c.blocks[static_cast<size_t>(wi)];
            while (word) {
                const int bit = wi * 64 + static_cast<int>(std::countr_zero(word));
                if (cellIndex % cellStride == 0) {
                    const int lz = bit / kChunkSide;
                    const int lx = bit % kChunkSide;
                    pts.push_back(PointI{ baseX + lx, baseZ + lz });
                }
                ++cellIndex;
                word &= word - 1;
            }
        }
    }
    const size_t n = pts.size();
    if (n == 0) return 0;
    auto farEnough = [&](const PointI& a, const PointI& b) {
        const int64_t dx = a.x - b.x;
        const int64_t dz = a.z - b.z;
        return dx * dx + dz * dz > twoR2;
    };
    std::vector<int> chosen;
    std::vector<int> order(n);
    std::iota(order.begin(), order.end(), 0);
    auto greedyByOrder = [&]() {
        chosen.clear();
        for (int idx : order) {
            bool ok = true;
            for (int c : chosen) {
                if (!farEnough(pts[static_cast<size_t>(idx)], pts[static_cast<size_t>(c)])) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                chosen.push_back(idx);
                if (chosen.size() >= kLowerBoundMaxSet) break; // 已够给出强下界
            }
        }
        return chosen.size();
    };
    auto farthestSampling = [&](int startIdx) {
        chosen.clear();
        chosen.push_back(startIdx);
        std::vector<int64_t> minD2(n, std::numeric_limits<int64_t>::max());
        auto updateFrom = [&](int c) {
            for (size_t i = 0; i < n; ++i) {
                const int64_t dx = pts[i].x - pts[static_cast<size_t>(c)].x;
                const int64_t dz = pts[i].z - pts[static_cast<size_t>(c)].z;
                const int64_t d2 = dx * dx + dz * dz;
                if (d2 < minD2[i]) minD2[i] = d2;
            }
        };
        updateFrom(startIdx);
        while (chosen.size() < kLowerBoundMaxSet) {
            int farIdx = -1;
            int64_t farD2 = -1;
            for (size_t i = 0; i < n; ++i) {
                if (minD2[i] > farD2) {
                    farD2 = minD2[i];
                    farIdx = static_cast<int>(i);
                }
            }
            if (farIdx < 0 || farD2 <= twoR2) break;
            chosen.push_back(farIdx);
            updateFrom(farIdx);
        }
        return chosen.size();
    };

    int best = 0;
    // 1) 与 2) 目标收集顺序 / 逆序（确定性）。
    best = (std::max)(best, static_cast<int>(greedyByOrder()));
    std::reverse(order.begin(), order.end());
    best = (std::max)(best, static_cast<int>(greedyByOrder()));
    // 3) 离目标质心最远优先（先把「边角」选进来）。
    double centroidX = 0.0;
    double centroidZ = 0.0;
    {
        int64_t sumX = 0;
        int64_t sumZ = 0;
        for (const PointI& p : pts) {
            sumX += p.x;
            sumZ += p.z;
        }
        centroidX = static_cast<double>(sumX) / static_cast<double>(n);
        centroidZ = static_cast<double>(sumZ) / static_cast<double>(n);
    }
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const double da = (static_cast<double>(pts[static_cast<size_t>(a)].x) - centroidX) *
                              (static_cast<double>(pts[static_cast<size_t>(a)].x) - centroidX) +
                          (static_cast<double>(pts[static_cast<size_t>(a)].z) - centroidZ) *
                              (static_cast<double>(pts[static_cast<size_t>(a)].z) - centroidZ);
        const double db = (static_cast<double>(pts[static_cast<size_t>(b)].x) - centroidX) *
                              (static_cast<double>(pts[static_cast<size_t>(b)].x) - centroidX) +
                          (static_cast<double>(pts[static_cast<size_t>(b)].z) - centroidZ) *
                              (static_cast<double>(pts[static_cast<size_t>(b)].z) - centroidZ);
        if (da != db) return da > db;
        return a < b;
    });
    best = (std::max)(best, static_cast<int>(greedyByOrder()));
    // 4) 曼哈顿距离质心最远优先 / 5) 极角序（含逆序）：均为 O(格数 × 下界) 的廉价格式，
    //    独立集大小随点集形状差异较大，多几个确定性排序能明显加强下界。
    //    （键值先算好再排序，避免比较器里反复算 atan2。）
    auto sortByPrecomputedKeys = [&](const std::vector<double>& keys) {
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            if (keys[static_cast<size_t>(a)] != keys[static_cast<size_t>(b)])
                return keys[static_cast<size_t>(a)] > keys[static_cast<size_t>(b)];
            return a < b;
        });
        best = (std::max)(best, static_cast<int>(greedyByOrder()));
    };
    {
        std::vector<double> manhattan(n, 0.0);
        std::vector<double> angle(n, 0.0);
        for (size_t i = 0; i < n; ++i) {
            manhattan[i] =
                std::abs(static_cast<double>(pts[i].x) - centroidX) +
                std::abs(static_cast<double>(pts[i].z) - centroidZ);
            angle[i] = std::atan2(static_cast<double>(pts[i].z) - centroidZ,
                                  static_cast<double>(pts[i].x) - centroidX);
        }
        sortByPrecomputedKeys(manhattan);
        sortByPrecomputedKeys(angle);
        std::vector<double> negAngle(n, 0.0);
        for (size_t i = 0; i < n; ++i) negAngle[i] = -angle[i];
        sortByPrecomputedKeys(negAngle);
    }
    // 6) 最近点最远采样（多个确定性起点：4 个极端方向）。
    auto extremeStart = [&](int mode) {
        int idx = 0;
        int64_t bestKey = 0;
        for (size_t i = 0; i < n; ++i) {
            int64_t key = 0;
            switch (mode) {
            case 0: key = pts[i].x + pts[i].z; break;
            case 1: key = -(pts[i].x + pts[i].z); break;
            case 2: key = pts[i].x - pts[i].z; break;
            default: key = pts[i].z - pts[i].x; break;
            }
            if (i == 0 || key > bestKey) {
                bestKey = key;
                idx = static_cast<int>(i);
            }
        }
        return idx;
    };
    for (int mode = 0; mode < 4; ++mode)
        best = (std::max)(best, static_cast<int>(farthestSampling(extremeStart(mode))));
    return best;
}

// ---------------------------------------------------------------------------
// 最小玩家数覆盖优化器
// ---------------------------------------------------------------------------

namespace {

struct ActEntry {
    int32_t chunk = -1;
    int32_t supIndex = -1;
    Mask a{};
};

struct SupMeta {
    Mask p{};
};

struct Player {
    int x = 0;
    int z = 0;
    std::vector<ActEntry> entries;
    std::vector<SupMeta> sup;
};

} // namespace

MultiFarmToolBuildResult buildMultiFarmTools(const std::vector<MultiFarmToolChunk>& chunks,
                                             const MultiFarmToolOptions& opts)
{
    MultiFarmToolBuildResult out;
    const MultiFarmToolGeometry geometry = opts.geometry;
    const int toolY = geometry.toolY;
    const int64_t actR2 = geometry.activationRadiusSquared();
    const int64_t supR2 = geometry.suppressionRadiusSquared();
    const bool hasSup = supR2 >= 0;
    const double diskRadius = geometry.diskRadius();

    auto cancelled = [&]() {
        return opts.cancel && opts.cancel->load(std::memory_order_relaxed);
    };
    // 内部诊断（SLIME_MF_TRACE=1）：各阶段假人数/覆盖数，用于研究文档的性能与质量记录。
    const bool trace = std::getenv("SLIME_MF_TRACE") != nullptr;

    // 目标区块：只保留权重>0 且含目标格的区块，按坐标排序（与输入容器顺序解耦）。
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

    auto fillRawOnly = [&](MultiFarmToolCoverage& cov) {
        cov.platformY = geometry.platformY;
        cov.toolY = geometry.toolY;
        cov.diskRadius = geometry.diskRadius();
        for (const MultiFarmToolChunk& c : targets) {
            const int blocks = maskPopcount(c.blocks);
            cov.rawBlocks += blocks;
            cov.rawScoreScaled += static_cast<int64_t>(blocks) * c.weightScaled;
        }
        cov.uncoveredBlocks = cov.rawBlocks;
        cov.uncoveredScoreScaled = cov.rawScoreScaled;
    };

    fillRawOnly(out.coverage);
    if (trace) {
        std::fprintf(stderr, "[多农假人] 目标：区块=%zu 目标格=%lld\n", targets.size(),
                     static_cast<long long>(out.coverage.rawBlocks));
    }
    if (targets.empty()) {
        out.coverage.complete = true; // 没有目标 = 空约束自然满足
        out.coverage.exact = true;
        out.feasible = true;
        return out;
    }
    if (cancelled()) {
        out.cancelled = true;
        out.coverage.exact = true;
        return out;
    }
    if (actR2 < 0) {
        // 全部假人都够不到平台层（|Δ|>128）：不可能覆盖任何目标格，如实报告。
        out.coverage.exact = true;
        out.coverage.complete = false;
        out.feasible = false;
        return out;
    }

    // 目标规模超限时对目标区块抽样做放置（最终统计仍按全量目标），并标记近似。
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
    const size_t n = placementTargets.size();

    std::unordered_map<int64_t, int> chunkIndex;
    chunkIndex.reserve(n * 2 + 1);
    for (size_t j = 0; j < n; ++j)
        chunkIndex[chunkKey(placementTargets[j].cx, placementTargets[j].cz)] = static_cast<int>(j);

    int64_t rawPlacementBlocks = 0;
    std::vector<int> targetCounts(n, 0);
    for (size_t j = 0; j < n; ++j) {
        targetCounts[j] = maskPopcount(placementTargets[j].blocks);
        rawPlacementBlocks += targetCounts[j];
    }

    // 在给定中心构造玩家：遍历其圆盘可能覆盖的目标区块（经 chunkIndex 查找）。
    auto makePlayer = [&](int px, int pz) {
        Player p;
        p.x = px;
        p.z = pz;
        const int reach = isqrtNonNeg(actR2);
        const int cx0 = floorDiv(px - reach, kChunkSide);
        const int cx1 = floorDiv(px + reach, kChunkSide);
        const int cz0 = floorDiv(pz - reach, kChunkSide);
        const int cz1 = floorDiv(pz + reach, kChunkSide);
        for (int cz = cz0; cz <= cz1; ++cz) {
            for (int cx = cx0; cx <= cx1; ++cx) {
                const auto it = chunkIndex.find(chunkKey(cx, cz));
                if (it == chunkIndex.end()) continue;
                const int j = it->second;
                Mask a;
                circleChunkMask(px, pz, cx, cz, actR2, a);
                maskAnd(a, placementTargets[static_cast<size_t>(j)].blocks);
                if (!maskAny(a)) continue;
                ActEntry e;
                e.chunk = j;
                e.a = a;
                if (hasSup) {
                    Mask s;
                    circleChunkMask(px, pz, cx, cz, supR2, s);
                    maskAnd(s, placementTargets[static_cast<size_t>(j)].blocks);
                    if (maskAny(s)) {
                        e.supIndex = static_cast<int32_t>(p.sup.size());
                        p.sup.push_back(SupMeta{ s });
                    }
                }
                p.entries.push_back(e);
            }
        }
        return p;
    };

    // 由玩家集合（索引 + 可选新玩家）计算逐区块覆盖/禁刷并集。
    auto computeCoverage = [&](const std::vector<Player>& players, const std::vector<int>& active,
                               const Player* extra, std::vector<Mask>& cov,
                               std::vector<Mask>& sup) {
        cov.assign(n, Mask{ 0, 0, 0, 0 });
        sup.assign(n, Mask{ 0, 0, 0, 0 });
        auto apply = [&](const Player& p) {
            for (const ActEntry& e : p.entries) {
                maskOr(cov[static_cast<size_t>(e.chunk)], e.a);
                if (e.supIndex >= 0)
                    maskOr(sup[static_cast<size_t>(e.chunk)],
                           p.sup[static_cast<size_t>(e.supIndex)].p);
            }
        };
        for (int idx : active) apply(players[static_cast<size_t>(idx)]);
        if (extra) apply(*extra);
    };
    auto effectiveBlocksOf = [&](const std::vector<Mask>& cov, const std::vector<Mask>& sup) {
        int64_t total = 0;
        for (size_t j = 0; j < n; ++j) {
            Mask eff = placementTargets[j].blocks;
            maskAnd(eff, cov[j]);
            maskAndNot(eff, sup[j]);
            total += maskPopcount(eff);
        }
        return total;
    };

    // ---- 候选生成 + 精确条目预计算（规模超限时自适应加粗/抽样） ----
    std::vector<Player> candidates;
    {
        int spacing = kChunkSide;
        size_t candidateStride = 1;
        bool ready = false;
        while (!ready) {
            // 1) 候选中心：目标区块附近 spacing 网格 + 区块中心。
            std::vector<std::pair<int, int>> positions;
            std::unordered_set<int64_t> seen;
            bool tooMany = false;
            // 外扩 = ceil(R)：圆盘中心必须落在目标格 R 内才可能覆盖它；区块最远格 +R 即够。
            // （旧实现额外 +1 个区块宽，会把大量只覆盖空白的网格点拉进候选池，稀疏分散目标
            //  下候选数虚增、触发等距抽样，反而降低质量。）
            const int expand = static_cast<int>(std::ceil(diskRadius));
            size_t posCount = 0;
            for (size_t j = 0; j < n && !tooMany; ++j) {
                if ((j & 255) == 255 && cancelled()) {
                    out.cancelled = true;
                    ready = true;
                    break;
                }
                const MultiFarmToolChunk& c = placementTargets[j];
                const int baseX = c.cx * kChunkSide;
                const int baseZ = c.cz * kChunkSide;
                const int ix0 = ceilDiv(baseX - expand, spacing);
                const int ix1 = floorDiv(baseX + kChunkSide - 1 + expand, spacing);
                const int iz0 = ceilDiv(baseZ - expand, spacing);
                const int iz1 = floorDiv(baseZ + kChunkSide - 1 + expand, spacing);
                for (int iz = iz0; iz <= iz1 && !tooMany; ++iz) {
                    for (int ix = ix0; ix <= ix1; ++ix) {
                        const int px = ix * spacing;
                        const int pz = iz * spacing;
                        if (!seen.insert(chunkKey(px, pz)).second) continue;
                        ++posCount;
                        if (posCount > opts.maxCandidates * 8) {
                            tooMany = true;
                            break;
                        }
                    }
                }
                if (!tooMany) {
                    if (seen.insert(chunkKey(baseX + kChunkSide / 2, baseZ + kChunkSide / 2)).second)
                        ++posCount;
                    if (posCount > opts.maxCandidates * 8) tooMany = true;
                }
            }
            if (out.cancelled) break;
            if (tooMany || posCount > opts.maxCandidates * 8) {
                if (spacing < kMaxSpacing) {
                    spacing *= 2;
                    continue;
                }
                // 已经最粗仍超限：改为更粗的候选抽样步长（每次减半候选）。
                candidateStride *= 2;
            }
            // 2) 排序（z,x 升序）并做确定性抽样。
            positions.clear();
            positions.reserve(seen.size());
            // chunkKey(a,b) = (a<<32) ^ b(a,b 为坐标)，解码时 a 在高 32 位、b 在低 32 位；
            // 这里 a=px、b=pz，不能把高低位弄反（否则候选坐标被转置到错误位置）。
            for (int64_t key : seen) {
                const int px = static_cast<int>(
                    static_cast<int32_t>(static_cast<uint64_t>(key) >> 32));
                const int pz = static_cast<int>(static_cast<int32_t>(key & 0xffffffffULL));
                positions.emplace_back(px, pz);
            }
            std::sort(positions.begin(), positions.end(),
                      [](const std::pair<int, int>& a, const std::pair<int, int>& b) {
                          if (a.second != b.second) return a.second < b.second;
                          return a.first < b.first;
                      });
            // 候选总数超限：按（排序后位置的）等距抽样保留空间铺开，而不是截断前 N 个
            // （截断会让候选集中在低坐标一侧，严重破坏覆盖质量）。
            // 软上限：略超 maxCandidates（≤ 5/4）时保留全部 —— 等距抽样会把 3000+ 个候选直接
            // 砍半（例如 3095 → 1548），对稀疏分散目标明显降低覆盖质量，而多出来的这点规模
            // 由 maxEntries 继续兜底，仍在界内。
            {
                size_t stride = candidateStride;
                const size_t softLimit = opts.maxCandidates + opts.maxCandidates / 4;
                if (positions.size() > softLimit) {
                    stride = (std::max)(stride, (positions.size() + opts.maxCandidates - 1) /
                                                    opts.maxCandidates);
                }
                if (stride > 1) {
                    std::vector<std::pair<int, int>> sub;
                    sub.reserve(positions.size() / stride + 1);
                    for (size_t i = 0; i < positions.size(); i += stride)
                        sub.push_back(positions[i]);
                    positions.swap(sub);
                }
            }
            const size_t candidateCount = positions.size();
            candidates.assign(candidateCount, Player{});
            for (size_t ci = 0; ci < candidateCount; ++ci) {
                candidates[ci].x = positions[ci].first;
                candidates[ci].z = positions[ci].second;
            }

            // 3) 空间哈希：区块 → 候选下标（kCell 网格）。
            std::unordered_map<int64_t, std::vector<int>> candCells;
            candCells.reserve(candidates.size() * 2 + 1);
            for (size_t ci = 0; ci < candidates.size(); ++ci)
                candCells[cellKey(candidates[ci].x, candidates[ci].z)].push_back(
                    static_cast<int>(ci));

            // 4) 逐目标区块聚合候选覆盖掩码；条目数超限则加粗/抽样后重来。
            bool entriesOverflow = false;
            size_t totalEntries = 0;
            const int gatherRadius = isqrtNonNeg(actR2) + kChunkSide;
            for (size_t j = 0; j < n && !entriesOverflow; ++j) {
                if ((j & 255) == 255 && cancelled()) {
                    out.cancelled = true;
                    break;
                }
                const MultiFarmToolChunk& chunk = placementTargets[j];
                const int baseX = chunk.cx * kChunkSide;
                const int baseZ = chunk.cz * kChunkSide;
                const int cellXMin = floorDiv(baseX - gatherRadius, kCell);
                const int cellXMax = floorDiv(baseX + kChunkSide - 1 + gatherRadius, kCell);
                const int cellZMin = floorDiv(baseZ - gatherRadius, kCell);
                const int cellZMax = floorDiv(baseZ + kChunkSide - 1 + gatherRadius, kCell);
                for (int gz = cellZMin; gz <= cellZMax && !entriesOverflow; ++gz) {
                    for (int gx = cellXMin; gx <= cellXMax; ++gx) {
                        const auto it = candCells.find(cellKey(gx * kCell, gz * kCell));
                        if (it == candCells.end()) continue;
                        for (int ci : it->second) {
                            Mask a;
                            circleChunkMask(candidates[static_cast<size_t>(ci)].x,
                                            candidates[static_cast<size_t>(ci)].z, chunk.cx,
                                            chunk.cz, actR2, a);
                            maskAnd(a, chunk.blocks);
                            if (!maskAny(a)) continue;
                            ActEntry e;
                            e.chunk = static_cast<int32_t>(j);
                            e.a = a;
                            if (hasSup) {
                                Mask s;
                                circleChunkMask(candidates[static_cast<size_t>(ci)].x,
                                                candidates[static_cast<size_t>(ci)].z, chunk.cx,
                                                chunk.cz, supR2, s);
                                maskAnd(s, chunk.blocks);
                                if (maskAny(s)) {
                                    e.supIndex = static_cast<int32_t>(
                                        candidates[static_cast<size_t>(ci)].sup.size());
                                    candidates[static_cast<size_t>(ci)].sup.push_back(SupMeta{ s });
                                }
                            }
                            candidates[static_cast<size_t>(ci)].entries.push_back(e);
                            ++totalEntries;
                            if (totalEntries > opts.maxEntries) {
                                entriesOverflow = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (out.cancelled) break;
            if (entriesOverflow) {
                // 条目数超限与「候选覆盖的目标区块数 × 候选数」成正比：直接减半候选数，
                // 而不是再细化间距（间距变化对单候选覆盖的区块数几乎没有影响，重试代价高）。
                candidates.clear();
                candidateStride *= 2;
                continue;
            }
            if (trace) {
                std::fprintf(stderr, "[多农假人] 条目生成：区块=%zu 条目=%zu 候选=%zu\n", n,
                             totalEntries, candidates.size());
            }
            // 5) 去掉不覆盖任何目标格的候选（保持 (z,x) 顺序）。
            std::vector<Player> kept;
            kept.reserve(candidates.size());
            for (Player& c : candidates)
                if (!c.entries.empty()) kept.push_back(std::move(c));
            candidates.swap(kept);
            ready = true;
        }
        if (out.cancelled) {
            if (trace) std::fprintf(stderr, "[多农假人] 候选生成期间被取消\n");
            out.coverage.exact = !sampled;
            return out;
        }
    }

    if (trace) {
        std::fprintf(stderr, "[多农假人] 候选生成完成：候选=%zu\n", candidates.size());
    }

    if (candidates.empty()) {
        // 没有能覆盖任何目标格的候选：目标格不可达（几何/目标异常），如实报告。
        if (trace) {
            std::fprintf(stderr,
                         "[多农假人] 候选为空：目标区块=%zu 目标格=%lld actR2=%lld supR2=%lld "
                         "cancelled=%d\n",
                         n, static_cast<long long>(rawPlacementBlocks),
                         static_cast<long long>(actR2), static_cast<long long>(supR2),
                         out.cancelled ? 1 : 0);
        }
        out.coverage.exact = !sampled;
        out.coverage.complete = false;
        out.feasible = false;
        return out;
    }

    // ---- 多策略确定性贪心组合 ----
    // 单一「整块优先」贪心在部分几何下会多放 1~2 个假人（例：稠密 256×256 方形最少 4 个，
    // 整块优先贪心给 5 个）。这里用同一候选池跑 3 种确定性构造策略，每种都走相同的
    // 修复 / 删除 / 2→1 流程，最后取玩家数最少者；平局保留靠前策略（整块优先）：
    //   0) FullChunk       —— 现有「整块优先 + 新增格」（稀疏块状目标最稳）；
    //   1) AnchorMinZ      —— 每步取 (cz,cx) 字典序第一个未覆盖格为锚点，只在该锚点能被
    //                        覆盖的候选里选新增最多者（先做边角，避免中心盘浪费在大目标上）；
    //   2) AnchorCenterDist—— 每步取离目标质心最远的未覆盖格为锚点（先做分散/边缘目标）。
    // 全部顺序固定且只依赖输入 ⇒ 同输入同输出；每轮循环检查取消；规模由既有上限约束。
    std::vector<Mask> cov;
    std::vector<Mask> sup;
    std::vector<Mask> effective;
    std::vector<Mask> uncovered; // 未有效覆盖目标格（锚点/修复共用）
    std::vector<Player> players; // 当前策略的已选玩家（按选择顺序）
    std::vector<int> active;     // 当前有效玩家下标
    std::vector<char> used(candidates.size(), 0);

    auto refreshActiveMasks = [&]() {
        computeCoverage(players, active, nullptr, cov, sup);
        effective.assign(n, Mask{ 0, 0, 0, 0 });
        uncovered.assign(n, Mask{ 0, 0, 0, 0 });
        for (size_t j = 0; j < n; ++j) {
            effective[j] = placementTargets[j].blocks;
            maskAnd(effective[j], cov[j]);
            maskAndNot(effective[j], sup[j]);
            uncovered[j] = placementTargets[j].blocks;
            maskAndNot(uncovered[j], effective[j]);
        }
    };
    auto effectiveTotal = [&]() {
        int64_t total = 0;
        for (size_t j = 0; j < n; ++j) total += maskPopcount(effective[j]);
        return total;
    };
    // 未覆盖目标格中按 (z,x) 字典序最小者（确定性；锚点策略/修复共用）。
    // 注意必须全局比较 z，而不是「区块序 (cz,cx) + 格内序」：同一 cz 行里不同 cx 区块的
    // 格 z 可能更小（旧实现按区块序会先选到 x 更小但 z 更大的格）。
    auto firstUncoveredCell = [&](int& ux, int& uz) -> bool {
        bool found = false;
        int bestX = 0;
        int bestZ = 0;
        for (size_t j = 0; j < n; ++j) {
            const int baseX = placementTargets[j].cx * kChunkSide;
            const int baseZ = placementTargets[j].cz * kChunkSide;
            for (int wi = 0; wi < 4; ++wi) {
                uint64_t word = uncovered[j][static_cast<size_t>(wi)];
                while (word) {
                    const int bit = wi * 64 + static_cast<int>(std::countr_zero(word));
                    const int lz = bit / kChunkSide;
                    const int lx = bit % kChunkSide;
                    const int z = baseZ + lz;
                    const int x = baseX + lx;
                    if (!found || z < bestZ || (z == bestZ && x < bestX)) {
                        found = true;
                        bestX = x;
                        bestZ = z;
                    }
                    word &= word - 1;
                }
            }
        }
        ux = bestX;
        uz = bestZ;
        return found;
    };
    // 候选盘在当前局面下的收益（整块完成数 / 新增有效目标格 / 新增激活格）。
    auto candidateGain = [&](const Player& cand, int64_t& newBlocks, int64_t& fullChunks,
                             int64_t& newAct) {
        newBlocks = 0;
        fullChunks = 0;
        newAct = 0;
        for (const ActEntry& e : cand.entries) {
            const size_t cj = static_cast<size_t>(e.chunk);
            Mask newCov = cov[cj];
            maskOr(newCov, e.a);
            Mask newSup = sup[cj];
            if (e.supIndex >= 0) maskOr(newSup, cand.sup[static_cast<size_t>(e.supIndex)].p);
            Mask newEff = newCov;
            maskAndNot(newEff, newSup);
            maskAnd(newEff, placementTargets[cj].blocks);
            const int newEffCount = maskPopcount(newEff);
            newBlocks += static_cast<int64_t>(newEffCount - maskPopcount(effective[cj]));
            if (newEffCount == targetCounts[cj] && maskPopcount(effective[cj]) < targetCounts[cj])
                ++fullChunks;
            Mask na = e.a;
            maskAndNot(na, cov[cj]);
            newAct += maskPopcount(na);
        }
    };
    // 候选盘是否覆盖指定目标区块内的指定格（锚点约束；entries 按目标区块下标升序）。
    auto candidateCovers = [&](const Player& cand, int chunkIdx, int bit) {
        for (const ActEntry& e : cand.entries) {
            if (e.chunk == chunkIdx) return ((e.a[static_cast<size_t>(bit >> 6)] >> (bit & 63)) & 1ULL) != 0ULL;
            if (e.chunk > chunkIdx) break;
        }
        return false;
    };
    // 目标格质心（「离质心最远」锚点用；double 计算确定）。
    double centroidX = 0.0;
    double centroidZ = 0.0;
    {
        int64_t sumX = 0;
        int64_t sumZ = 0;
        int64_t count = 0;
        for (const MultiFarmToolChunk& c : placementTargets) {
            for (int lz = 0; lz < kChunkSide; ++lz) {
                for (int lx = 0; lx < kChunkSide; ++lx) {
                    const int bit = lz * kChunkSide + lx;
                    if (((c.blocks[static_cast<size_t>(bit >> 6)] >> (bit & 63)) & 1ULL) == 0ULL)
                        continue;
                    sumX += c.cx * kChunkSide + lx;
                    sumZ += c.cz * kChunkSide + lz;
                    ++count;
                }
            }
        }
        if (count > 0) {
            centroidX = static_cast<double>(sumX) / static_cast<double>(count);
            centroidZ = static_cast<double>(sumZ) / static_cast<double>(count);
        }
    }

    enum class GreedyMode { FullChunk = 0, AnchorMinZ = 1, AnchorCenterDist = 2 };
    struct StrategyResult {
        std::vector<MultiFarmTool> tools;
        int64_t effectiveBlocks = 0;
        bool complete = false;
    };
    auto betterResult = [](const StrategyResult& a, const StrategyResult& b) {
        if (a.complete != b.complete) return a.complete;
        if (!a.complete) return a.effectiveBlocks > b.effectiveBlocks;
        if (a.tools.size() != b.tools.size()) return a.tools.size() < b.tools.size();
        return false; // 玩家数相同：保留先出现策略（整块优先 ⇒ 与旧实现同解时输出不变）
    };

    auto runStrategy = [&](GreedyMode mode) -> StrategyResult {
        players.clear();
        active.clear();
        std::fill(used.begin(), used.end(), char(0));
        refreshActiveMasks();
        int64_t currentEffective = effectiveTotal();

        // ---- 贪心 ----
        while (currentEffective < rawPlacementBlocks &&
               static_cast<int>(players.size()) < opts.maxTools) {
            if (cancelled()) {
                out.cancelled = true;
                break;
            }
            int64_t bestFull = -1;
            int64_t bestBlocks = -1;
            int64_t bestNewAct = -1;
            int bestCi = -1;
            // 锚点（仅锚点策略）：本轮必须先覆盖的目标格。
            bool haveAnchor = false;
            int anchorChunk = -1;
            int anchorBit = 0;
            if (mode == GreedyMode::AnchorMinZ) {
                int ux = 0;
                int uz = 0;
                if (!firstUncoveredCell(ux, uz)) break;
                const int acx = floorDiv(ux, kChunkSide);
                const int acz = floorDiv(uz, kChunkSide);
                const auto it = chunkIndex.find(chunkKey(acx, acz));
                if (it == chunkIndex.end()) break;
                anchorChunk = it->second;
                anchorBit = (uz - acz * kChunkSide) * kChunkSide + (ux - acx * kChunkSide);
                haveAnchor = true;
            } else if (mode == GreedyMode::AnchorCenterDist) {
                double bestD2 = -1.0;
                int bx = 0;
                int bz = 0;
                bool found = false;
                for (size_t j = 0; j < n; ++j) {
                    const int baseX = placementTargets[j].cx * kChunkSide;
                    const int baseZ = placementTargets[j].cz * kChunkSide;
                    for (int wi = 0; wi < 4; ++wi) {
                        uint64_t word = uncovered[j][static_cast<size_t>(wi)];
                        while (word) {
                            const int bit = wi * 64 + static_cast<int>(std::countr_zero(word));
                            const int lz = bit / kChunkSide;
                            const int lx = bit % kChunkSide;
                            const double dx = static_cast<double>(baseX + lx) - centroidX;
                            const double dz = static_cast<double>(baseZ + lz) - centroidZ;
                            const double d2 = dx * dx + dz * dz;
                            if (d2 > bestD2) {
                                bestD2 = d2;
                                bx = baseX + lx;
                                bz = baseZ + lz;
                                found = true;
                            }
                            word &= word - 1;
                        }
                    }
                }
                if (!found) break;
                const int acx = floorDiv(bx, kChunkSide);
                const int acz = floorDiv(bz, kChunkSide);
                const auto it = chunkIndex.find(chunkKey(acx, acz));
                if (it == chunkIndex.end()) break;
                anchorChunk = it->second;
                anchorBit = (bz - acz * kChunkSide) * kChunkSide + (bx - acx * kChunkSide);
                haveAnchor = true;
            }
            for (size_t ci = 0; ci < candidates.size(); ++ci) {
                if (used[ci]) continue;
                if ((ci & 63) == 63 && cancelled()) {
                    bestCi = -1;
                    break;
                }
                const Player& cand = candidates[ci];
                if (haveAnchor && !candidateCovers(cand, anchorChunk, anchorBit)) continue;
                int64_t newBlocks = 0;
                int64_t fullChunks = 0;
                int64_t newAct = 0;
                candidateGain(cand, newBlocks, fullChunks, newAct);
                // 主目标「最少玩家数」：整块优先策略先把目标区块整块做完（稀疏/块状目标下
                // 按纯新增格贪心会把假人浪费在每个区块只差几格的碎边上），同「整块数」再比
                // 新增目标格数；锚点策略直接比较新增格数（原型实验里锚点约束本身已提供形状信息）。
                bool better;
                if (mode == GreedyMode::FullChunk) {
                    better = fullChunks > bestFull ||
                             (fullChunks == bestFull &&
                              (newBlocks > bestBlocks ||
                               (newBlocks == bestBlocks && newAct > bestNewAct)));
                } else {
                    better = newBlocks > bestBlocks ||
                             (newBlocks == bestBlocks && newAct > bestNewAct);
                }
                if (better) {
                    bestFull = fullChunks;
                    bestBlocks = newBlocks;
                    bestNewAct = newAct;
                    bestCi = static_cast<int>(ci);
                }
            }
            if (bestCi < 0 || (bestFull <= 0 && bestBlocks <= 0)) break;
            used[static_cast<size_t>(bestCi)] = 1;
            players.push_back(candidates[static_cast<size_t>(bestCi)]);
            active.push_back(static_cast<int>(players.size()) - 1);
            refreshActiveMasks();
            currentEffective = effectiveTotal();
        }
        if (cancelled()) out.cancelled = true;
        if (trace) {
            std::fprintf(stderr, "[多农假人] 策略%d 贪心后：玩家=%zu 有效=%lld/%lld\n",
                         static_cast<int>(mode), players.size(),
                         static_cast<long long>(currentEffective),
                         static_cast<long long>(rawPlacementBlocks));
        }

    // ---- 未覆盖修复：在第一个未覆盖目标格附近搜索最佳圆盘中心，保证可构造完整覆盖 ----
    unsigned repairGuard = 0;
    while (currentEffective < rawPlacementBlocks &&
           static_cast<int>(players.size()) < opts.maxTools && repairGuard < 1u << 20) {
        ++repairGuard;
        if (cancelled()) {
            out.cancelled = true;
            break;
        }
        // 找第一个未覆盖目标格（(z,x) 全局字典序，确定性；与锚点策略同口径）。
        int ux = 0;
        int uz = 0;
        if (!firstUncoveredCell(ux, uz)) break;

        // 候选中心：覆盖该格、且不会把该格压进 24 禁刷圆盘的 16 格网格点。
        const int reach = isqrtNonNeg(actR2);
        int bestGain = -1;
        Player bestPlayer;
        bool foundPlayer = false;
        for (int oz = -reach; oz <= reach; oz += kRepairStep) {
            if (cancelled()) break;
            for (int ox = -reach; ox <= reach; ox += kRepairStep) {
                const int64_t d2 = static_cast<int64_t>(ox) * ox + static_cast<int64_t>(oz) * oz;
                if (d2 > actR2) continue;
                if (hasSup && d2 <= supR2) continue; // 会压制 u 本身 → 不可能是完整覆盖解
                Player cand = makePlayer(ux + ox, uz + oz);
                if (cand.entries.empty()) continue;
                int64_t newBlocks = 0;
                int64_t fullChunks = 0;
                for (const ActEntry& e : cand.entries) {
                    const size_t cj = static_cast<size_t>(e.chunk);
                    Mask newCov = cov[cj];
                    maskOr(newCov, e.a);
                    Mask newSup = sup[cj];
                    if (e.supIndex >= 0)
                        maskOr(newSup, cand.sup[static_cast<size_t>(e.supIndex)].p);
                    Mask newEff = newCov;
                    maskAndNot(newEff, newSup);
                    maskAnd(newEff, placementTargets[cj].blocks);
                    const int newEffCount = maskPopcount(newEff);
                    newBlocks +=
                        static_cast<int64_t>(newEffCount - maskPopcount(effective[cj]));
                    if (newEffCount == targetCounts[cj] &&
                        maskPopcount(effective[cj]) < targetCounts[cj])
                        ++fullChunks;
                }
                const int64_t gain = newBlocks + kFullChunkBonus * fullChunks;
                if (gain > bestGain) {
                    bestGain = static_cast<int>(gain);
                    bestPlayer = std::move(cand);
                    foundPlayer = true;
                }
            }
        }
        if (cancelled()) {
            out.cancelled = true;
            break;
        }
        if (!foundPlayer || bestGain <= 0) {
            // 未覆盖格无法在不违规的前提下被覆盖：明确报告不可行。
            out.feasible = false;
            break;
        }
        players.push_back(std::move(bestPlayer));
        active.push_back(static_cast<int>(players.size()) - 1);
        refreshActiveMasks();
        currentEffective = effectiveTotal();
    }

    // ---- 删除冗余假人（保持完整覆盖的前提下，倒序确定性） ----
    auto runDeletion = [&]() {
        bool changed = true;
        int passes = 0;
        while (changed && passes < 3 && !cancelled()) {
            changed = false;
            ++passes;
            for (int pos = static_cast<int>(active.size()) - 1; pos >= 0; --pos) {
                if (cancelled()) break;
                std::vector<int> trial = active;
                trial.erase(trial.begin() + pos);
                computeCoverage(players, trial, nullptr, cov, sup);
                if (effectiveBlocksOf(cov, sup) == rawPlacementBlocks) {
                    active.swap(trial);
                    changed = true;
                }
            }
        }
    };
    if (!out.cancelled) runDeletion();
    if (trace) {
        std::fprintf(stderr, "[多农假人] 删除后：玩家=%zu 有效=%lld/%lld\n", active.size(),
                     static_cast<long long>(currentEffective),
                     static_cast<long long>(rawPlacementBlocks));
    }

    // ---- 2→1 交换：移除两名假人，若其专属目标格能被单个圆盘覆盖则用一名替代 ----
    // 替换圆盘优先从候选池里找（覆盖全部残差格、候选顺序最前），找不到再用最小包围圆 +
    // 整数中心。原因：候选池圆盘与构造阶段同源，接续合并成功率更高（纯 MEC 圆心会选到候选池
    // 外的整点，虽然同样覆盖残差，但会改变后续专属格分布）；两条路径都必须通过完整覆盖验证。
    // 每成功一次玩家数 -1；轮数/规模有界、可取消。
    auto runMerge2to1 = [&]() {
        if (out.cancelled) return;
        std::vector<Mask> mergeMiss(n, Mask{ 0, 0, 0, 0 });
        std::vector<int> missChunks;
        bool progress = true;
        int rounds = 0;
        const int maxRounds =
            static_cast<int>((std::min)(active.size(), static_cast<size_t>(16)));
        while (progress && rounds < maxRounds && !cancelled()) {
            progress = false;
            ++rounds;
            const size_t activeSize = active.size();
            std::vector<std::pair<int, int>> pairs;
            pairs.reserve(activeSize * (activeSize - 1) / 2);
            for (size_t i = 0; i < activeSize; ++i)
                for (size_t j = i + 1; j < activeSize; ++j)
                    pairs.emplace_back(static_cast<int>(i), static_cast<int>(j));
            for (const std::pair<int, int>& pr : pairs) {
                if (cancelled()) break;
                const size_t i = static_cast<size_t>(pr.first);
                const size_t j = static_cast<size_t>(pr.second);
                if (i >= active.size() || j >= active.size()) continue;
                std::vector<int> trial;
                trial.reserve(activeSize - 2);
                for (size_t k = 0; k < active.size(); ++k)
                    if (k != i && k != j) trial.push_back(active[k]);
                computeCoverage(players, trial, nullptr, cov, sup);
                // 未覆盖格（仅来自被移除两人的专属覆盖）。
                int64_t uncCount = 0;
                int minX = std::numeric_limits<int>::max();
                int maxX = std::numeric_limits<int>::min();
                int minZ = std::numeric_limits<int>::max();
                int maxZ = std::numeric_limits<int>::min();
                missChunks.clear();
                int firstMissChunk = -1;
                int firstMissBit = 0;
                for (size_t jj = 0; jj < n; ++jj) {
                    Mask eff = placementTargets[jj].blocks;
                    maskAnd(eff, cov[jj]);
                    maskAndNot(eff, sup[jj]);
                    Mask miss = placementTargets[jj].blocks;
                    maskAndNot(miss, eff);
                    const int cnt = maskPopcount(miss);
                    if (cnt == 0) continue;
                    mergeMiss[jj] = miss;
                    missChunks.push_back(static_cast<int>(jj));
                    if (firstMissChunk < 0) {
                        firstMissChunk = static_cast<int>(jj);
                        for (int wi = 0; wi < 4; ++wi) {
                            if (miss[static_cast<size_t>(wi)] != 0) {
                                firstMissBit =
                                    wi * 64 + static_cast<int>(
                                                  std::countr_zero(miss[static_cast<size_t>(wi)]));
                                break;
                            }
                        }
                    }
                    uncCount += cnt;
                    const int baseX = placementTargets[jj].cx * kChunkSide;
                    const int baseZ = placementTargets[jj].cz * kChunkSide;
                    for (int wi = 0; wi < 4; ++wi) {
                        uint64_t word = miss[static_cast<size_t>(wi)];
                        while (word) {
                            const int bit =
                                wi * 64 + static_cast<int>(std::countr_zero(word));
                            const int lz = bit / kChunkSide;
                            const int lx = bit % kChunkSide;
                            const int bx = baseX + lx;
                            const int bz = baseZ + lz;
                            minX = (std::min)(minX, bx);
                            maxX = (std::max)(maxX, bx);
                            minZ = (std::min)(minZ, bz);
                            maxZ = (std::max)(maxZ, bz);
                            word &= word - 1;
                        }
                    }
                }
                if (uncCount == 0) {
                    active.swap(trial);
                    progress = true;
                    break;
                }
                // 单盘覆盖残差的必要条件：bbox 任一方向跨度 ≤ 2R（注意不能用 bbox 对角线：
                // 包围盒对角线可以大于点集的最大两两距离，会误杀可行合并）。充分性交给
                // 下面的候选/最小包围圆验证。
                const int64_t diagX = static_cast<int64_t>(maxX) - minX;
                const int64_t diagZ = static_cast<int64_t>(maxZ) - minZ;
                const double maxDiag = 2.0 * diskRadius;
                if (static_cast<double>(diagX) > maxDiag + 1e-6 ||
                    static_cast<double>(diagZ) > maxDiag + 1e-6)
                    continue;
                if (static_cast<size_t>(uncCount) > kMaxMecPoints) continue;
                // 1) 候选池优先：找「覆盖全部残差格」的候选圆盘（候选顺序最前者）。
                Player np;
                bool haveNp = false;
                for (size_t ci = 0; ci < candidates.size() && !haveNp; ++ci) {
                    const Player& cand = candidates[ci];
                    bool coversFirst = false;
                    for (const ActEntry& e : cand.entries) {
                        if (e.chunk == firstMissChunk) {
                            coversFirst = ((e.a[static_cast<size_t>(firstMissBit >> 6)] >>
                                            (firstMissBit & 63)) &
                                           1ULL) != 0ULL;
                            break;
                        }
                        if (e.chunk > firstMissChunk) break;
                    }
                    if (!coversFirst) continue;
                    bool coversAllMiss = true;
                    for (int mj : missChunks) {
                        bool chunkOk = false;
                        for (const ActEntry& e : cand.entries) {
                            if (e.chunk == mj) {
                                chunkOk = true;
                                for (int wi = 0; wi < 4; ++wi) {
                                    if ((mergeMiss[static_cast<size_t>(mj)][static_cast<size_t>(wi)] &
                                         ~e.a[static_cast<size_t>(wi)]) != 0) {
                                        chunkOk = false;
                                        break;
                                    }
                                }
                                break;
                            }
                            if (e.chunk > mj) break;
                        }
                        if (!chunkOk) {
                            coversAllMiss = false;
                            break;
                        }
                    }
                    if (!coversAllMiss) continue;
                    np = cand;
                    haveNp = true;
                }
                if (!haveNp) {
                    // 2) MEC 回退：提取残差格坐标，求最小包围圆并找覆盖全部残差的整数中心。
                    std::vector<PointD> pts;
                    pts.reserve(static_cast<size_t>(uncCount));
                    for (int mj : missChunks) {
                        const int baseX = placementTargets[static_cast<size_t>(mj)].cx * kChunkSide;
                        const int baseZ = placementTargets[static_cast<size_t>(mj)].cz * kChunkSide;
                        for (int wi = 0; wi < 4; ++wi) {
                            uint64_t word =
                                mergeMiss[static_cast<size_t>(mj)][static_cast<size_t>(wi)];
                            while (word) {
                                const int bit =
                                    wi * 64 + static_cast<int>(std::countr_zero(word));
                                const int lz = bit / kChunkSide;
                                const int lx = bit % kChunkSide;
                                pts.push_back(PointD{ static_cast<double>(baseX + lx),
                                                     static_cast<double>(baseZ + lz) });
                                word &= word - 1;
                            }
                        }
                    }
                    int ncx = 0;
                    int ncz = 0;
                    if (!findIntegerDiskCenter(pts, diskRadius, ncx, ncz)) continue;
                    np = makePlayer(ncx, ncz);
                }
                if (np.entries.empty()) continue;
                computeCoverage(players, trial, &np, cov, sup);
                if (effectiveBlocksOf(cov, sup) != rawPlacementBlocks) continue;
                const int npX = np.x;
                const int npZ = np.z;
                players.push_back(std::move(np));
                const int newIdx = static_cast<int>(players.size()) - 1;
                trial.push_back(newIdx);
                active.swap(trial);
                progress = true;
                if (trace) {
                    std::fprintf(stderr,
                                 "[多农假人] 2→1 合并：round=%d pair=(%zu,%zu) unc=%lld "
                                 "candidate=%d new=(%d,%d) -> 玩家=%zu\n",
                                 rounds, i, j, static_cast<long long>(uncCount),
                                 haveNp ? 1 : 0, npX, npZ, active.size());
                }
                break;
            }
        }
        if (!out.cancelled) runDeletion();
    };
    runMerge2to1();

        // ---- 本策略结果（玩家数 / 有效格 / 完整性；供策略组合比较） ----
        StrategyResult result;
        refreshActiveMasks();
        result.effectiveBlocks = effectiveTotal();
        result.complete = (result.effectiveBlocks == rawPlacementBlocks);
        result.tools.reserve(active.size());
        for (int idx : active) {
            MultiFarmTool t;
            t.x = players[static_cast<size_t>(idx)].x;
            t.y = toolY;
            t.z = players[static_cast<size_t>(idx)].z;
            result.tools.push_back(t);
        }
        std::sort(result.tools.begin(), result.tools.end(),
                  [](const MultiFarmTool& a, const MultiFarmTool& b) {
                      if (a.z != b.z) return a.z < b.z;
                      return a.x < b.x;
                  });
        if (trace) {
            std::fprintf(stderr, "[多农假人] 策略%d 完成：玩家=%zu 完整=%d\n",
                         static_cast<int>(mode), result.tools.size(), result.complete ? 1 : 0);
        }
        return result;
    };

    // ---- 策略组合：取玩家数最少者（平局保留整块优先，与旧实现同解时输出不变） ----
    StrategyResult bestResult;
    bool haveBest = false;
    {
        const GreedyMode strategyOrder[] = { GreedyMode::FullChunk, GreedyMode::AnchorMinZ,
                                            GreedyMode::AnchorCenterDist };
        for (GreedyMode mode : strategyOrder) {
            if (out.cancelled) break;
            StrategyResult r = runStrategy(mode);
            if (!haveBest || betterResult(r, bestResult)) {
                bestResult = std::move(r);
                haveBest = true;
            }
            if (out.cancelled) break;
        }
    }
    if (trace) {
        std::fprintf(stderr, "[多农假人] 策略组合后：选中玩家=%zu 完整=%d\n", bestResult.tools.size(),
                     bestResult.complete ? 1 : 0);
    }

    // 用选中解重建玩家列表（保证次目标微调与输出走同一条代码路径）。
    players.clear();
    active.clear();
    if (haveBest) {
        for (const MultiFarmTool& t : bestResult.tools) {
            players.push_back(makePlayer(t.x, t.z));
            active.push_back(static_cast<int>(players.size()) - 1);
        }
    }
    refreshActiveMasks();

    // ---- 次目标微调：保持完整覆盖，最大化逐盘覆盖目标格数（减少圆盘内非目标格） ----
    if (!out.cancelled && !active.empty()) {
        static const int kOffsets[][2] = { { 8, 0 },  { -8, 0 },  { 0, 8 },   { 0, -8 },
                                           { 16, 0 }, { -16, 0 }, { 0, 16 },  { 0, -16 },
                                           { 8, 8 },  { -8, -8 }, { 8, -8 },  { -8, 8 } };
        auto perDiskCoverSum = [&](const std::vector<Player>& pl, const std::vector<int>& act) {
            int64_t total = 0;
            for (int idx : act)
                for (const ActEntry& e : pl[static_cast<size_t>(idx)].entries)
                    total += maskPopcount(e.a);
            return total;
        };
        refreshActiveMasks();
        int64_t bestSum = perDiskCoverSum(players, active);
        int passes = 0;
        bool changed = true;
        while (changed && passes < 2 && !cancelled()) {
            changed = false;
            ++passes;
            for (size_t pos = 0; pos < active.size(); ++pos) {
                if (cancelled()) break;
                // 注意：下面会 players.push_back 触发重分配，必须先拷贝当前假人的坐标，
                // 不能持有 players[...] 的引用。
                const int baseX = players[static_cast<size_t>(active[pos])].x;
                const int baseZ = players[static_cast<size_t>(active[pos])].z;
                for (const auto& off : kOffsets) {
                    Player np = makePlayer(baseX + off[0], baseZ + off[1]);
                    if (np.entries.empty()) continue;
                    std::vector<int> trial = active;
                    // 用新玩家替换 pos：把新玩家压入 players 尾部，再用其下标替换 trial 对应项。
                    players.push_back(std::move(np));
                    const int newIdx = static_cast<int>(players.size()) - 1;
                    trial[pos] = newIdx;
                    computeCoverage(players, trial, nullptr, cov, sup);
                    const bool complete = effectiveBlocksOf(cov, sup) == rawPlacementBlocks;
                    int64_t sum = complete ? perDiskCoverSum(players, trial) : -1;
                    if (complete && sum > bestSum) {
                        active.swap(trial);
                        bestSum = sum;
                        changed = true;
                        break;
                    }
                    players.pop_back();
                }
            }
        }
    }

    // ---- 输出：按 (z,x) 排序保证确定性；再用全量目标独立评估 ----
    if (trace) std::fprintf(stderr, "[多农假人] 最终：玩家=%zu\n", active.size());
    std::vector<MultiFarmTool> tools;
    tools.reserve(active.size());
    for (int idx : active) {
        MultiFarmTool t;
        t.x = players[static_cast<size_t>(idx)].x;
        t.y = toolY;
        t.z = players[static_cast<size_t>(idx)].z;
        tools.push_back(t);
    }
    std::sort(tools.begin(), tools.end(), [](const MultiFarmTool& a, const MultiFarmTool& b) {
        if (a.z != b.z) return a.z < b.z;
        return a.x < b.x;
    });
    out.tools = std::move(tools);

    MultiFarmToolOptions evalOpts;
    evalOpts.geometry = geometry;
    evalOpts.cancel = opts.cancel;
    out.coverage = evaluateMultiFarmToolCoverage(targets, out.tools, evalOpts);
    // 统计始终按全量目标做块级精确重算；exact 只描述「放置阶段」是否因规模被抽样/加粗。
    out.coverage.exact = !sampled;
    // 硬约束：完整覆盖 = 全量目标未被有效覆盖格数为 0（等价于全部被激活且无禁刷违规）。
    out.coverage.complete = !out.cancelled && out.coverage.uncoveredBlocks == 0;
    out.feasible = out.coverage.complete;
    return out;
}

} // namespace slime
