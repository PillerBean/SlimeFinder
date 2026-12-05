// v3.15.2（brute 研究）：MultiFarmPrune 基础件单元测试。
//
// 覆盖：
//  1) 窗口得分精确表 == 逐窗口朴素实现（随机栅格、负坐标、奇偶相位、边界）；
//  2) 全局排名/窗口收集 == 逐点全量选择的 top-poolN（集合与顺序逐位一致）；
//  3) 区域 top-K 上界 == 暴力 top-K，且 ≥ 任意 K 窗口并集得分（上界引理小规模穷举验证）；
//  4) 空/退化/预算输入的安全返回。

#include "core/MultiFarmPrune.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <random>
#include <set>
#include <utility>
#include <vector>

using namespace slime::multifarm;

namespace {

int g_fail = 0;
void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_fail;
    }
}

constexpr int kChunk = 16;
constexpr int kWindowHalf = 128;

int floorDiv(int a, int b)
{
    const int q = a / b;
    const int r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
}
int ceilDiv(int a, int b) { return -floorDiv(-a, b); }

// 与 MultiFarmPlanner::singleWindowScore 语义一致的朴素参考实现。
int64_t naiveWindowScore(const GridView& g, int nx, int nz)
{
    const int cx = nx * 8;
    const int cz = nz * 8;
    const int minX = cx - kWindowHalf;
    const int maxX = cx + kWindowHalf - 1;
    const int minZ = cz - kWindowHalf;
    const int maxZ = cz + kWindowHalf - 1;
    int64_t score = 0;
    for (int ccz = floorDiv(minZ, kChunk); ccz <= floorDiv(maxZ, kChunk); ++ccz) {
        for (int ccx = floorDiv(minX, kChunk); ccx <= floorDiv(maxX, kChunk); ++ccx) {
            const int lx = ccx - g.minCX;
            const int lz = ccz - g.minCZ;
            if (lx < 0 || lz < 0 || lx >= g.w || lz >= g.h) continue;
            if (!g.slime[static_cast<size_t>(lz) * g.w + lx]) continue;
            const int64_t w = g.weight[static_cast<size_t>(lz) * g.w + lx];
            if (w <= 0) continue;
            const int x0 = (std::max)(minX, ccx * kChunk);
            const int x1 = (std::min)(maxX, ccx * kChunk + kChunk - 1);
            const int z0 = (std::max)(minZ, ccz * kChunk);
            const int z1 = (std::min)(maxZ, ccz * kChunk + kChunk - 1);
            if (x1 < x0 || z1 < z0) continue;
            score += static_cast<int64_t>(x1 - x0 + 1) * static_cast<int64_t>(z1 - z0 + 1) * w;
        }
    }
    return score;
}

struct TestGrid {
    std::vector<uint8_t> slime;
    std::vector<int64_t> weight;
    GridView view;
};

TestGrid makeRandomGrid(std::mt19937& rng, int minCX, int minCZ, int w, int h, double slimeRate,
                        bool powerOfTenWeights)
{
    TestGrid g;
    g.slime.assign(static_cast<size_t>(w) * h, 0);
    g.weight.assign(static_cast<size_t>(w) * h, 0);
    std::uniform_real_distribution<double> u(0.0, 1.0);
    std::uniform_int_distribution<int> wi(0, 10);
    for (int z = 0; z < h; ++z) {
        for (int x = 0; x < w; ++x) {
            const size_t i = static_cast<size_t>(z) * w + x;
            g.slime[i] = (u(rng) < slimeRate) ? 1 : 0;
            if (powerOfTenWeights) {
                g.weight[i] = static_cast<int64_t>(wi(rng)) * 100000000LL;
            } else {
                g.weight[i] = static_cast<int64_t>(u(rng) * 1.0e9);
            }
        }
    }
    g.view.minCX = minCX;
    g.view.minCZ = minCZ;
    g.view.w = w;
    g.view.h = h;
    g.view.slime = g.slime.data();
    g.view.weight = g.weight.data();
    return g;
}

// 窗口在 8 格点阵上 ⇒ 与 chunk 的相交只在 8x8 微格粒度；并集得分可用「微格覆盖」精确暴力。
struct MicroKey {
    int mx = 0, mz = 0;
    bool operator<(const MicroKey& o) const { return mz != o.mz ? mz < o.mz : mx < o.mx; }
};

int64_t bruteUnionScore(const GridView& g, const std::vector<std::pair<int, int>>& centers)
{
    std::set<MicroKey> covered;
    for (const auto& c : centers) {
        const int minX = c.first * 8 - kWindowHalf;
        const int maxX = minX + 255;
        const int minZ = c.second * 8 - kWindowHalf;
        const int maxZ = minZ + 255;
        for (int mz = minZ; mz <= maxZ; mz += 8) {
            for (int mx = minX; mx <= maxX; mx += 8) {
                covered.insert(MicroKey{ mx, mz });
            }
        }
    }
    int64_t score = 0;
    for (const MicroKey& m : covered) {
        const int cx = floorDiv(m.mx, kChunk);
        const int cz = floorDiv(m.mz, kChunk);
        const int lx = cx - g.minCX;
        const int lz = cz - g.minCZ;
        if (lx < 0 || lz < 0 || lx >= g.w || lz >= g.h) continue;
        if (!g.slime[static_cast<size_t>(lz) * g.w + lx]) continue;
        const int64_t w = g.weight[static_cast<size_t>(lz) * g.w + lx];
        if (w <= 0) continue;
        score += 64 * w;
    }
    return score;
}

// 与 planner betterSingle 完全一致的比较器。
bool betterWindow(int64_t sa, int nza, int nxa, int64_t sb, int nzb, int nxb)
{
    if (sa != sb) return sa > sb;
    if (nza != nzb) return nza < nzb;
    return nxa < nxb;
}

// 栅格允许的窗口中心范围（保证窗口完全落在栅格内，与 planner 物化区域一致）。
void allowedCenterRange(const GridView& g, int& nx0, int& nx1, int& nz0, int& nz1)
{
    nx0 = ceilDiv(g.minCX * kChunk + kWindowHalf, 8);
    nx1 = floorDiv((g.minCX + g.w) * kChunk - kWindowHalf, 8);
    nz0 = ceilDiv(g.minCZ * kChunk + kWindowHalf, 8);
    nz1 = floorDiv((g.minCZ + g.h) * kChunk - kWindowHalf, 8);
}

void testFrameMatchesNaive()
{
    std::mt19937 rng(12345);
    for (int iter = 0; iter < 12; ++iter) {
        const int minCX = -8 - (iter % 5) * 3;
        const int minCZ = -7 + (iter % 4) * 2;
        const int w = 17 + iter * 2;
        const int h = 16 + iter;
        TestGrid g = makeRandomGrid(rng, minCX, minCZ, w, h, 0.18, iter % 2 == 0);
        int nx0 = 0, nx1 = 0, nz0 = 0, nz1 = 0;
        allowedCenterRange(g.view, nx0, nx1, nz0, nz1);
        check(nx1 >= nx0 && nz1 >= nz0, "frame test: non-empty center range");
        if (nx1 < nx0 || nz1 < nz0) continue;
        WindowScoreFrame frame;
        check(buildWindowScoreFrame(g.view, nx0, nx1, nz0, nz1, 0, frame), "frame build ok");
        check(frame.valid() && frame.nxCount == nx1 - nx0 + 1 && frame.nzCount == nz1 - nz0 + 1,
              "frame dims");
        bool allEqual = true;
        for (int nz = nz0; nz <= nz1; ++nz)
            for (int nx = nx0; nx <= nx1; ++nx)
                if (frame.at(nx, nz) != naiveWindowScore(g.view, nx, nz)) allEqual = false;
        check(allEqual, "frame score equals naive per-window score");
    }

    // 全史莱姆、权重 1：任何窗口必须精确等于 65536（覆盖 16×16 整块区块）。
    TestGrid g = makeRandomGrid(rng, -6, -5, 20, 18, 0.0, true);
    for (auto& s : g.slime) s = 1;
    std::fill(g.weight.begin(), g.weight.end(), 1000000000LL);
    int nx0 = 0, nx1 = 0, nz0 = 0, nz1 = 0;
    allowedCenterRange(g.view, nx0, nx1, nz0, nz1);
    WindowScoreFrame frame;
    check(buildWindowScoreFrame(g.view, nx0, nx1, nz0, nz1, 0, frame), "frame all-slime build");
    bool allMax = true;
    for (int nz = nz0; nz <= nz1; ++nz)
        for (int nx = nx0; nx <= nx1; ++nx)
            if (frame.at(nx, nz) != 65536LL * 1000000000LL) allMax = false;
    check(allMax, "all slime unit weight window score == 65536*1e9");
}

void testRankAndCollect()
{
    std::mt19937 rng(777);
    for (int iter = 0; iter < 10; ++iter) {
        const int minCX = -10 + iter;
        const int minCZ = -9 - (iter % 3);
        const int w = 18 + iter;
        const int h = 17 + (iter % 4);
        TestGrid g = makeRandomGrid(rng, minCX, minCZ, w, h, 0.25, false);
        int nx0 = 0, nx1 = 0, nz0 = 0, nz1 = 0;
        allowedCenterRange(g.view, nx0, nx1, nz0, nz1);
        WindowScoreFrame frame;
        if (!buildWindowScoreFrame(g.view, nx0, nx1, nz0, nz1, 0, frame)) {
            check(false, "rank test: frame build");
            continue;
        }
        WindowRank rank;
        buildWindowRank(frame, rank);
        check(rank.valid(), "rank valid");
        // 全局排名必须整体按 (score desc, nz asc, nx asc) 有序，且是 0..N-1 的排列。
        bool ordered = true;
        std::vector<uint8_t> seen(rank.order.size(), 0);
        for (size_t i = 0; i < rank.order.size(); ++i) {
            const int32_t idx = rank.order[i];
            if (idx < 0 || static_cast<size_t>(idx) >= rank.order.size() ||
                seen[static_cast<size_t>(idx)])
                ordered = false;
            else
                seen[static_cast<size_t>(idx)] = 1;
            if (i > 0) {
                const int prev = rank.order[i - 1];
                const int pz = prev / frame.nxCount, px = prev % frame.nxCount;
                const int cz = idx / frame.nxCount, cx = idx % frame.nxCount;
                if (!betterWindow(frame.scores[static_cast<size_t>(prev)], pz, px,
                                  frame.scores[static_cast<size_t>(idx)], cz, cx))
                    ordered = false;
            }
        }
        check(ordered, "rank is a strict global order of all windows");

        // 收集 == 区域内全量枚举后按同一比较器取前 poolN。
        std::uniform_int_distribution<int> nxDist(nx0, nx1);
        std::uniform_int_distribution<int> nzDist(nz0, nz1);
        for (int t = 0; t < 8; ++t) {
            int rx0 = nxDist(rng), rx1 = nxDist(rng);
            int rz0 = nzDist(rng), rz1 = nzDist(rng);
            if (rx0 > rx1) std::swap(rx0, rx1);
            if (rz0 > rz1) std::swap(rz0, rz1);
            const int poolN = 1 + (t % 5);
            std::vector<RankedWindow> got;
            bool exhausted = false;
            const bool ok = collectTopWindows(rank, rx0, rx1, rz0, rz1, poolN, -1, got, &exhausted);
            check(ok, "collect returns in-budget");
            struct Ref {
                int nx, nz;
                int64_t score;
            };
            std::vector<Ref> ref;
            for (int nz = rz0; nz <= rz1; ++nz)
                for (int nx = rx0; nx <= rx1; ++nx) ref.push_back(Ref{ nx, nz, frame.at(nx, nz) });
            std::sort(ref.begin(), ref.end(), [](const Ref& a, const Ref& b) {
                return betterWindow(a.score, a.nz, a.nx, b.score, b.nz, b.nx);
            });
            const size_t expect = std::min<size_t>(static_cast<size_t>(poolN), ref.size());
            bool same = got.size() == expect;
            for (size_t i = 0; same && i < expect; ++i)
                same = got[i].nx == ref[i].nx && got[i].nz == ref[i].nz &&
                       got[i].score == ref[i].score;
            check(same, "collect equals full-enumeration top-poolN (order + set)");
            // 扫描预算不足时必须显式失败，供调用方回退。
            std::vector<RankedWindow> limited;
            bool exhausted2 = false;
            if (static_cast<int>(ref.size()) > poolN && poolN > 1) {
                const bool okLimited =
                    collectTopWindows(rank, rx0, rx1, rz0, rz1, poolN, 1, limited, &exhausted2);
                check(!okLimited || exhausted2 || static_cast<int>(limited.size()) >= poolN,
                      "collect budget contract");
            }
        }
    }
}

void testUpperBounds()
{
    std::mt19937 rng(2026);
    for (int iter = 0; iter < 8; ++iter) {
        const int minCX = -9 - iter;
        const int minCZ = -8 + iter;
        const int w = 21 + iter;
        const int h = 19 + (iter % 5);
        TestGrid g = makeRandomGrid(rng, minCX, minCZ, w, h, 0.22, iter % 2 == 0);
        int nx0 = 0, nx1 = 0, nz0 = 0, nz1 = 0;
        allowedCenterRange(g.view, nx0, nx1, nz0, nz1);
        WindowScoreFrame frame;
        if (!buildWindowScoreFrame(g.view, nx0, nx1, nz0, nz1, 0, frame)) {
            check(false, "ub test: frame build");
            continue;
        }
        // 1) topKSumInRect 等于暴力 top-K。
        for (int t = 0; t < 6; ++t) {
            const int rx0 = nx0 + (t % 4);
            const int rx1 = nx1 - (t % 3);
            const int rz0 = nz0 + (t % 3);
            const int rz1 = nz1 - (t % 2);
            const int k = 1 + (t % 5);
            std::vector<int64_t> vals;
            for (int nz = rz0; nz <= rz1; ++nz)
                for (int nx = rx0; nx <= rx1; ++nx) vals.push_back(frame.at(nx, nz));
            std::sort(vals.begin(), vals.end(), std::greater<int64_t>());
            int64_t expect = 0;
            for (int i = 0; i < k && i < static_cast<int>(vals.size()); ++i) expect += vals[i];
            check(topKSumInRect(frame, rx0, rx1, rz0, rz1, k) == expect,
                  "topKSumInRect equals brute-force top-K");
        }
        // 2) 上界引理：随机 K 窗口并集得分 ≤ 区域 top-K 上界。
        std::uniform_int_distribution<int> nxDist(nx0, nx1);
        std::uniform_int_distribution<int> nzDist(nz0, nz1);
        bool ubHolds = true;
        int tested = 0;
        for (int t = 0; t < 40; ++t) {
            const int k = 1 + (t % 4);
            std::vector<std::pair<int, int>> centers;
            for (int i = 0; i < k; ++i) centers.emplace_back(nxDist(rng), nzDist(rng));
            const int64_t unionScore = bruteUnionScore(g.view, centers);
            int rx0 = nx1, rx1 = nx0, rz0 = nz1, rz1 = nz0;
            for (const auto& c : centers) {
                rx0 = (std::min)(rx0, c.first);
                rx1 = (std::max)(rx1, c.first);
                rz0 = (std::min)(rz0, c.second);
                rz1 = (std::max)(rz1, c.second);
            }
            const int64_t ub = topKSumInRect(frame, rx0, rx1, rz0, rz1, k);
            if (unionScore > ub) ubHolds = false;
            ++tested;
        }
        check(tested > 0 && ubHolds, "union <= top-K sum upper bound");
        // 3) 同一引理的全域版本：任意 K 窗口并集 ≤ 全域 top-K。
        const int64_t globalUb = topKSumInRect(frame, nx0, nx1, nz0, nz1, 3);
        std::vector<std::pair<int, int>> centers = {
            { nx0, nz0 }, { nx1, nz1 }, { (nx0 + nx1) / 2, (nz0 + nz1) / 2 }
        };
        check(bruteUnionScore(g.view, centers) <= globalUb,
              "three arbitrary windows union <= global top-3 bound");
    }
}

void testFullCoverBound()
{
    std::mt19937 rng(4242);
    for (int iter = 0; iter < 6; ++iter) {
        const int minCX = -7 - iter;
        const int minCZ = -6 + (iter % 3);
        const int w = 22 + iter;
        const int h = 20 + (iter % 4);
        TestGrid g = makeRandomGrid(rng, minCX, minCZ, w, h, 0.2, iter % 2 == 0);
        ChunkWeightPrefix prefix;
        check(buildChunkWeightPrefix(g.view, prefix), "prefix build ok");
        check(prefix.valid() && prefix.w == w && prefix.h == h, "prefix dims");

        // 1) 前缀和 == 逐 chunk 暴力求和（含越界裁剪）。
        bool sumEqual = true;
        std::uniform_int_distribution<int> cxDist(minCX - 2, minCX + w + 1);
        std::uniform_int_distribution<int> czDist(minCZ - 2, minCZ + h + 1);
        for (int t = 0; t < 20; ++t) {
            int a = cxDist(rng), b = cxDist(rng), c = czDist(rng), d = czDist(rng);
            if (a > b) std::swap(a, b);
            if (c > d) std::swap(c, d);
            int64_t expect = 0;
            for (int z = c; z <= d; ++z) {
                for (int x = a; x <= b; ++x) {
                    const int lx = x - minCX;
                    const int lz = z - minCZ;
                    if (lx < 0 || lz < 0 || lx >= w || lz >= h) continue;
                    const size_t i = static_cast<size_t>(lz) * w + lx;
                    if (g.slime[i] && g.weight[i] > 0) expect += g.weight[i];
                }
            }
            if (prefix.sum(a, b, c, d) != expect) sumEqual = false;
        }
        check(sumEqual, "chunk-weight prefix sum equals brute force");

        // 2) 满覆盖上界：任意 K 窗口并集得分 ≤ 256·Σv(包含并集的区域)。
        int nx0 = 0, nx1 = 0, nz0 = 0, nz1 = 0;
        allowedCenterRange(g.view, nx0, nx1, nz0, nz1);
        if (nx1 < nx0 || nz1 < nz0) continue;
        std::uniform_int_distribution<int> nxDist(nx0, nx1);
        std::uniform_int_distribution<int> nzDist(nz0, nz1);
        bool ubHolds = true;
        for (int t = 0; t < 30; ++t) {
            const int k = 1 + (t % 4);
            std::vector<std::pair<int, int>> centers;
            int minBlockX = std::numeric_limits<int>::max();
            int maxBlockX = std::numeric_limits<int>::min();
            int minBlockZ = std::numeric_limits<int>::max();
            int maxBlockZ = std::numeric_limits<int>::min();
            for (int i = 0; i < k; ++i) {
                const int nx = nxDist(rng);
                const int nz = nzDist(rng);
                centers.emplace_back(nx, nz);
                minBlockX = (std::min)(minBlockX, nx * 8 - kWindowHalf);
                maxBlockX = (std::max)(maxBlockX, nx * 8 + kWindowHalf - 1);
                minBlockZ = (std::min)(minBlockZ, nz * 8 - kWindowHalf);
                maxBlockZ = (std::max)(maxBlockZ, nz * 8 + kWindowHalf - 1);
            }
            // 含端点的 chunk 区域（floorDiv 与 planner 一致）。
            const int c0 = floorDiv(minBlockX, kChunk);
            const int c1 = floorDiv(maxBlockX, kChunk);
            const int d0 = floorDiv(minBlockZ, kChunk);
            const int d1 = floorDiv(maxBlockZ, kChunk);
            const int64_t ub = fullCoverUpperBound(prefix, c0, c1, d0, d1);
            if (bruteUnionScore(g.view, centers) > ub) ubHolds = false;
            // 单个窗口也必须被包含区域的上界覆盖。
            WindowScoreFrame frame;
            if (buildWindowScoreFrame(g.view, nx0, nx1, nz0, nz1, 0, frame)) {
                const auto& wc = centers.front();
                if (frame.at(wc.first, wc.second) > ub) ubHolds = false;
            }
        }
        check(ubHolds, "full-cover region bound dominates union and single-window scores");
    }

    // 退化输入。
    ChunkWeightPrefix bad;
    GridView empty;
    check(!buildChunkWeightPrefix(empty, bad), "prefix rejects empty grid");
    check(fullCoverUpperBound(bad, 0, 10, 0, 10) == 0, "prefix bound of invalid prefix is 0");
}

void testMicrocellInclusionExclusion()
{
    std::mt19937 rng(31337);
    for (int iter = 0; iter < 6; ++iter) {
        const int minCX = -6 - iter;
        const int minCZ = -5 + (iter % 3);
        const int w = 20 + iter;
        const int h = 18 + (iter % 4);
        TestGrid g = makeRandomGrid(rng, minCX, minCZ, w, h, 0.2, iter % 2 == 0);
        MicrocellWeightPrefix micro;
        check(buildMicrocellWeightPrefix(g.view, micro), "microcell prefix build ok");
        check(micro.valid() && micro.microW == 2 * w && micro.microH == 2 * h,
              "microcell prefix dims");
        const int baseBlockX = minCX * kChunk;
        const int baseBlockZ = minCZ * kChunk;

        // 1) 微格矩形查询 == 逐 8×8 微格暴力求和。
        bool rectEqual = true;
        std::uniform_int_distribution<int> mxDist(0, w * 2 - 4);
        std::uniform_int_distribution<int> mzDist(0, h * 2 - 4);
        std::uniform_int_distribution<int> lenDist(1, 6);
        for (int t = 0; t < 25; ++t) {
            const int m0 = mxDist(rng);
            const int m1 = (std::min)(w * 2 - 1, m0 + lenDist(rng));
            const int n0 = mzDist(rng);
            const int n1 = (std::min)(h * 2 - 1, n0 + lenDist(rng));
            const int minX = baseBlockX + m0 * 8;
            const int maxX = baseBlockX + m1 * 8 + 7;
            const int minZ = baseBlockZ + n0 * 8;
            const int maxZ = baseBlockZ + n1 * 8 + 7;
            int64_t expect = 0;
            for (int lz = 0; lz < h; ++lz) {
                for (int lx = 0; lx < w; ++lx) {
                    // 该 chunk 与矩形相交的 8×8 微格数（0..4）。
                    int coveredMicro = 0;
                    for (int sz = 0; sz < 2; ++sz) {
                        for (int sx = 0; sx < 2; ++sx) {
                            const int bx = minCX * kChunk + lx * kChunk + sx * 8;
                            const int bz = minCZ * kChunk + lz * kChunk + sz * 8;
                            if (bx >= minX && bx + 7 <= maxX && bz >= minZ && bz + 7 <= maxZ)
                                ++coveredMicro;
                        }
                    }
                    if (coveredMicro == 0) continue;
                    const size_t i = static_cast<size_t>(lz) * w + lx;
                    if (!g.slime[i] || g.weight[i] <= 0) continue;
                    expect += static_cast<int64_t>(coveredMicro) * 64 * g.weight[i];
                }
            }
            if (micro.rectScore(minX, maxX, minZ, maxZ) != expect) rectEqual = false;
        }
        check(rectEqual, "microcell rect score equals brute force");

        // 2) 容斥并集评分 == 微格集合并集暴力（随机窗口 + 聚集重叠两种分布）。
        int nx0 = 0, nx1 = 0, nz0 = 0, nz1 = 0;
        allowedCenterRange(g.view, nx0, nx1, nz0, nz1);
        if (nx1 < nx0 || nz1 < nz0) continue;
        std::uniform_int_distribution<int> nxDist(nx0, nx1);
        std::uniform_int_distribution<int> nzDist(nz0, nz1);
        bool ieEqual = true;
        for (int t = 0; t < 24; ++t) {
            const int k = 1 + (t % kMaxInclusionExclusionWindows);
            std::vector<std::pair<int, int>> centers;
            const bool clustered = (t % 2) == 0;
            const int baseNx = nxDist(rng);
            const int baseNz = nzDist(rng);
            for (int i = 0; i < k; ++i) {
                int nx = 0, nz = 0;
                if (clustered) {
                    nx = std::clamp(baseNx + (i % 3) - 1, nx0, nx1);
                    nz = std::clamp(baseNz + (i / 3) - 1, nz0, nz1);
                } else {
                    nx = nxDist(rng);
                    nz = nzDist(rng);
                }
                centers.emplace_back(nx, nz);
            }
            std::vector<int> minXs(static_cast<size_t>(k)), maxXs(static_cast<size_t>(k));
            std::vector<int> minZs(static_cast<size_t>(k)), maxZs(static_cast<size_t>(k));
            for (int i = 0; i < k; ++i) {
                minXs[static_cast<size_t>(i)] = centers[static_cast<size_t>(i)].first * 8 - kWindowHalf;
                maxXs[static_cast<size_t>(i)] = minXs[static_cast<size_t>(i)] + 255;
                minZs[static_cast<size_t>(i)] = centers[static_cast<size_t>(i)].second * 8 - kWindowHalf;
                maxZs[static_cast<size_t>(i)] = minZs[static_cast<size_t>(i)] + 255;
            }
            const int64_t ie = unionScoreInclusionExclusion(micro, minXs.data(), maxXs.data(),
                                                            minZs.data(), maxZs.data(), k);
            const int64_t brute = bruteUnionScore(g.view, centers);
            if (ie != brute) ieEqual = false;
        }
        check(ieEqual, "inclusion-exclusion union score equals brute-force union");
    }

    // count 越界/空输入的防御语义。
    MicrocellWeightPrefix bad;
    check(!buildMicrocellWeightPrefix(GridView{}, bad), "microcell prefix rejects empty grid");
    int a[1] = { 0 }, b[1] = { 255 }, c[1] = { 0 }, d[1] = { 255 };
    check(unionScoreInclusionExclusion(bad, a, b, c, d, 1) == 0,
          "IE on invalid prefix returns 0");
}

void testDegenerateInputs()
{
    WindowScoreFrame frame;
    GridView empty;
    check(!buildWindowScoreFrame(empty, 0, 0, 0, 0, 0, frame), "empty grid rejected");
    std::mt19937 rng(1);
    TestGrid g = makeRandomGrid(rng, -2, -2, 4, 4, 0.5, true);
    check(!buildWindowScoreFrame(g.view, 0, 0, 0, 0, 0, frame),
          "grid too small for requested window rejected");
    int nx0 = 0, nx1 = 0, nz0 = 0, nz1 = 0;
    allowedCenterRange(g.view, nx0, nx1, nz0, nz1);
    if (nx1 >= nx0 && nz1 >= nz0) {
        check(!buildWindowScoreFrame(g.view, nx0, nx1, nz0, nz1, 1, frame),
              "tiny budget rejected without partial output");
    }
    WindowRank rank;
    buildWindowRank(frame, rank);
    check(!rank.valid(), "rank of invalid frame stays invalid");
    std::vector<RankedWindow> out;
    bool exhausted = false;
    check(collectTopWindows(rank, 0, 0, 0, 0, 3, -1, out, &exhausted),
          "collect on invalid rank is a no-op");
    check(topKSumInRect(frame, 0, 0, 0, 0, 4) == 0, "topK of invalid frame is 0");
    check(unionUpperBoundTopK(frame, 0, 0, 0, 0, 4) == 0, "UB of invalid frame is 0");
    check(topKSumInRect(frame, 0, 0, 0, 0, 0) == 0, "k=0 UB is 0");
}

} // namespace

int main()
{
    testFrameMatchesNaive();
    testRankAndCollect();
    testUpperBounds();
    testFullCoverBound();
    testMicrocellInclusionExclusion();
    testDegenerateInputs();
    if (g_fail == 0) {
        std::printf("multi_farm_prune_tests: OK\n");
        return 0;
    }
    std::printf("multi_farm_prune_tests: %d failure(s)\n", g_fail);
    return 1;
}
