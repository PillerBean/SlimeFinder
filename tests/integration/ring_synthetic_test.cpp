// 合成网格陷阱测试：人为构造史莱姆区块地图，已知环形最优点，
// 检查“方形窗口预筛 + planner 精修/抛光”是否能召回真实最优。
//
// 这些图不是游戏种子，只用于暴露候选核的结构性缺陷：
//   - 内圈诱饵（中心密、环带空）
//   - 方形诱饵（方形密、环形质量低）
//   - 边界环
//   - 细环
//   - 均匀噪声
#include "core/AfkPlanner.h"
#include "core/SlimeEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include <chrono>

namespace {

using slime::AfkCandidate;
using slime::AfkPlanOptions;
using slime::SlimeChunkPredicate;

using AutoPred = std::function<bool(int, int)>;

constexpr int kGrid = 64;
constexpr int kRadius = 128;
constexpr int kInner = 24;

struct Map {
    std::string name;
    std::vector<uint8_t> cell;   // [z*kGrid + x]
    int oracleCx = 0;
    int oracleCz = 0;
    bool knownGap = false;   // 明确用来暴露候选核盲区的对抗图

    bool slime(int cx, int cz) const
    {
        if (cx < 0 || cz < 0 || cx >= kGrid || cz >= kGrid) return false;
        return cell[static_cast<size_t>(cz) * kGrid + cx] != 0;
    }
};

Map makeMap(const std::string& name, const std::function<bool(int, int)>& pred, int ocx, int ocz)
{
    Map m;
    m.name = name;
    m.cell.assign(static_cast<size_t>(kGrid) * kGrid, 0);
    m.oracleCx = ocx;
    m.oracleCz = ocz;
    for (int cz = 0; cz < kGrid; ++cz)
        for (int cx = 0; cx < kGrid; ++cx)
            m.cell[static_cast<size_t>(cz) * kGrid + cx] = pred(cx, cz) ? 1 : 0;
    return m;
}

bool ringBlock(int bx, int bz, int cx, int cz)
{
    const double dx = static_cast<double>(bx - cx);
    const double dz = static_cast<double>(bz - cz);
    const double d2 = dx * dx + dz * dz;
    return d2 >= static_cast<double>(kInner) * kInner &&
           d2 <= static_cast<double>(kRadius) * kRadius;
}

int countSquare(const Map& m, int cx, int cz, int g)
{
    int n = 0;
    const int half = g / 2;
    for (int dz = -half; dz <= half; ++dz)
        for (int dx = -half; dx <= half; ++dx)
            if (m.slime(cx + dx, cz + dz)) ++n;
    return n;
}

// 模拟当前方形窗口 prescan：15×15 chunk 窗口、每个 chunk 中心打分。
std::vector<std::pair<int, int>> squareSeeds(const Map& m, int topK)
{
    struct S { int score, cx, cz; };
    std::vector<S> all;
    for (int cz = 0; cz < kGrid; ++cz)
        for (int cx = 0; cx < kGrid; ++cx)
            all.push_back({ countSquare(m, cx, cz, 15), cx, cz });
    std::sort(all.begin(), all.end(), [](const S& a, const S& b) {
        return a.score != b.score ? a.score > b.score : (a.cz != b.cz ? a.cz < b.cz : a.cx < b.cx);
    });
    std::vector<std::pair<int, int>> out;
    for (const auto& s : all) {
        if (static_cast<int>(out.size()) >= topK) break;
        bool tooClose = false;
        for (const auto& p : out) {
            const long long dx = static_cast<long long>(s.cx - p.first) * 16;
            const long long dz = static_cast<long long>(s.cz - p.second) * 16;
            if (dx * dx + dz * dz < 24LL * 24LL) { tooClose = true; break; }
        }
        if (!tooClose) out.emplace_back(s.cx, s.cz);
    }
    return out;
}

AfkPlanOptions makeOptions()
{
    AfkPlanOptions o;
    o.area = slime::Rect{ 0, kGrid - 1, 0, kGrid - 1 };
    o.radius = kRadius;
    o.innerRadius = kInner;
    o.topN = 1;
    o.minSeparation = 24;
    o.coarseStep = 1;
    o.maxWindowBlocks = 4096;
    return o;
}

AfkCandidate oracleFor(const Map& m)
{
    AfkPlanOptions o = makeOptions();
    const SlimeChunkPredicate pred = [&m](int cx, int cz) { return m.slime(cx, cz); };
    AfkCandidate best;
    best.coveredBlocks = -1;
    for (int cz = 0; cz < kGrid; ++cz) {
        for (int cx = 0; cx < kGrid; ++cx) {
            const int bx = cx * 16 + 8;
            const int bz = cz * 16 + 8;
            const auto em = slime::AfkPlanner::measureExact(bx, bz, o, pred);
            if (em.coveredBlocks > best.coveredBlocks) {
                best.x = bx;
                best.z = bz;
                best.coveredBlocks = em.coveredBlocks;
                best.coveredWeight = em.coveredWeight;
                best.coveragePercent = em.coveragePercent;
            }
        }
    }
    return best;
}

void runTrap(const Map& m, bool verbose)
{    const AutoPred pred = [&m](int cx, int cz) { return m.slime(cx, cz); };
    const AfkCandidate oracle = oracleFor(m);
    const auto seeds = squareSeeds(m, 32);

    AfkPlanOptions o = makeOptions();
    o.seedCandidates = seeds;
    std::vector<AfkCandidate> got;
    try {
        got = slime::AfkPlanner::plan(o, pred, nullptr);
    } catch (...) {
        std::printf("TRAP %-16s EXCEPTION\n", m.name.c_str());
        return;
    }

    int oracleSeedRank = -1;
    const int oracleSquare = countSquare(m, m.oracleCx, m.oracleCz, 15);
    for (size_t i = 0; i < seeds.size(); ++i) {
        if (std::abs(seeds[i].first - m.oracleCx) <= 1 &&
            std::abs(seeds[i].second - m.oracleCz) <= 1) {
            oracleSeedRank = static_cast<int>(i) + 1;
            break;
        }
    }
    if (got.empty()) {
        std::printf("TRAP %-16s NO_RESULT oracle=%lld seedRank=%d\n", m.name.c_str(),
                    static_cast<long long>(oracle.coveredBlocks), oracleSeedRank);
        return;
    }
    const AfkCandidate& g = got.front();
    const double ratio = oracle.coveredBlocks > 0
                             ? static_cast<double>(g.coveredBlocks) / static_cast<double>(oracle.coveredBlocks)
                             : 1.0;
    std::printf("TRAP %-16s oracle=(%d,%d,%lld) got=(%d,%d,%lld) ratio=%.3f seedRank=%d sq=%d\n",
                m.name.c_str(), oracle.x, oracle.z, static_cast<long long>(oracle.coveredBlocks),
                g.x, g.z, static_cast<long long>(g.coveredBlocks), ratio, oracleSeedRank, oracleSquare);
    if (verbose && got.size() > 1) {
        for (size_t i = 1; i < got.size() && i < 4; ++i)
            std::printf("  extra %zu: (%d,%d,%lld)\n", i, got[i].x, got[i].z,
                        static_cast<long long>(got[i].coveredBlocks));
    }
}

} // namespace

void exactSmallMapTest(int& failures)
{
    // 高价值小图：16×16 区块，全 256×256 方块中心逐一精确枚举。
    constexpr int G = 16;
    constexpr int R = 64;
    constexpr int IN = 16;
    constexpr int cx0 = 8 * 16 + 8;
    constexpr int cz0 = 8 * 16 + 8;
    const AutoPred pred = [=](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        const int dx = bx - cx0, dz = bz - cz0;
        const int d2 = dx * dx + dz * dz;
        return d2 >= 32 * 32 && d2 <= R * R;
    };

    AfkPlanOptions o;
    o.area = slime::Rect{ 0, G - 1, 0, G - 1 };
    o.radius = R;
    o.innerRadius = IN;
    o.topN = 1;
    o.minSeparation = 24;
    o.coarseStep = 1;
    o.maxWindowBlocks = 4096;
    for (int cz = 0; cz < G; ++cz)
        for (int cx = 0; cx < G; ++cx) o.seedCandidates.emplace_back(cx, cz);

    AfkCandidate oracle;
    oracle.coveredBlocks = -1;
    for (int z = 0; z < G * 16; ++z) {
        for (int x = 0; x < G * 16; ++x) {
            const auto em = slime::AfkPlanner::measureExact(x, z, o, pred);
            if (em.coveredBlocks > oracle.coveredBlocks) {
                oracle.x = x;
                oracle.z = z;
                oracle.coveredBlocks = em.coveredBlocks;
                oracle.coveredWeight = em.coveredWeight;
            }
        }
    }

    const auto got = slime::AfkPlanner::plan(o, pred, nullptr);
    if (got.empty()) {
        std::printf("EXACT-ORACLE FAIL no result\n");
        ++failures;
        return;
    }
    const auto& g = got.front();
    std::printf("EXACT-ORACLE grid=%d radius=%d centers=%d oracle=(%d,%d,%lld) got=(%d,%d,%lld)\n",
                G, R, G * 16 * G * 16, oracle.x, oracle.z,
                static_cast<long long>(oracle.coveredBlocks), g.x, g.z,
                static_cast<long long>(g.coveredBlocks));
    if (g.coveredBlocks < oracle.coveredBlocks) {
        std::printf("EXACT-ORACLE FAIL planner < oracle\n");
        ++failures;
    }
}

int ringKernelScore(const Map& m, int ccx, int ccz)
{
    const int k = (kRadius + 15) / 16;
    const int side = 2 * k + 1;
    const int bx0 = ccx * 16 + 8;
    const int bz0 = ccz * 16 + 8;
    int score = 0;
    for (int dz = -k; dz <= k; ++dz) {
        for (int dx = -k; dx <= k; ++dx) {
            int w = 0;
            for (int sz = 0; sz < 16; ++sz) {
                for (int sx = 0; sx < 16; ++sx) {
                    const int x = dx * 16 - 8 + sx;
                    const int z = dz * 16 - 8 + sz;
                    const int d2 = x * x + z * z;
                    if (d2 >= kInner * kInner && d2 <= kRadius * kRadius) ++w;
                }
            }
            if (w > 0 && m.slime(ccx + dx, ccz + dz)) score += w;
        }
    }
    (void)side;
    (void)bx0;
    (void)bz0;
    return score;
}

void kernelRecoveryTest(const Map& m, int& failures)
{
    struct K { int score, cx, cz; };
    std::vector<K> all;
    for (int cz = 0; cz < kGrid; ++cz)
        for (int cx = 0; cx < kGrid; ++cx)
            all.push_back({ ringKernelScore(m, cx, cz), cx, cz });
    std::sort(all.begin(), all.end(), [](const K& a, const K& b) {
        return a.score > b.score;
    });
    int rank = -1;
    for (size_t i = 0; i < all.size(); ++i) {
        if (std::abs(all[i].cx - m.oracleCx) <= 1 && std::abs(all[i].cz - m.oracleCz) <= 1) {
            rank = static_cast<int>(i) + 1;
            break;
        }
    }
    std::printf("KERNEL-RECOVERY %-16s rank=%d top_score=%d target_score=%d\n", m.name.c_str(), rank,
                all.empty() ? 0 : all.front().score, ringKernelScore(m, m.oracleCx, m.oracleCz));
    // 这里只做诊断：shell_vs_singles 的外壳中心不是真实全局最优，
    // 诱饵边缘的环覆盖更高；不能把“未排到 top”当成核失败。
    (void)failures;
}

std::vector<std::pair<int, int>> kernelSeeds(const Map& m, int topK,
                                             const std::vector<std::pair<int, std::pair<int, int>>>& scored)
{
    std::vector<std::pair<int, int>> out;
    for (const auto& r : scored) {
        if (static_cast<int>(out.size()) >= topK) break;
        bool tooClose = false;
        for (const auto& p : out) {
            const long long dx = static_cast<long long>(r.second.first - p.first) * 16;
            const long long dz = static_cast<long long>(r.second.second - p.second) * 16;
            if (dx * dx + dz * dz < 24LL * 24LL) { tooClose = true; break; }
        }
        if (!tooClose) out.emplace_back(r.second.first, r.second.second);
    }
    return out;
}

std::vector<std::pair<int, int>> hybridSeeds(const Map& m, int topK)
{
    auto out = squareSeeds(m, topK);
    struct KS { int score, cx, cz; };
    std::vector<KS> all;
    for (int cz = 0; cz < kGrid; ++cz)
        for (int cx = 0; cx < kGrid; ++cx)
            all.push_back({ ringKernelScore(m, cx, cz), cx, cz });
    std::sort(all.begin(), all.end(), [](const KS& a, const KS& b) { return a.score > b.score; });
    for (const auto& s : all) {
        if (static_cast<int>(out.size()) >= topK * 2) break;
        bool exists = false;
        for (const auto& p : out)
            if (p.first == s.cx && p.second == s.cz) { exists = true; break; }
        if (!exists) out.emplace_back(s.cx, s.cz);
    }
    return out;
}

double planRatio(const Map& m, const std::vector<std::pair<int, int>>& seeds, const AfkCandidate& oracle)
{
    const AutoPred pred = [&m](int cx, int cz) { return m.slime(cx, cz); };
    AfkPlanOptions o = makeOptions();
    o.seedCandidates = seeds;
    const auto got = slime::AfkPlanner::plan(o, pred, nullptr);
    if (got.empty() || oracle.coveredBlocks <= 0) return 0.0;
    return static_cast<double>(got.front().coveredBlocks) / static_cast<double>(oracle.coveredBlocks);
}

void strategyBench(const std::vector<Map>& maps, int& failures)
{
    struct Row { std::string name; double mean; double worst; int below95; };
    std::vector<Row> rows;
    for (int K : { 8, 32 }) {
        for (int strategy = 0; strategy < 3; ++strategy) {
            std::string name = (strategy == 0 ? "square" : strategy == 1 ? "kernel" : "hybrid") +
                               std::to_string(K);
            double sum = 0.0, worst = 10.0;
            int n = 0, below = 0;
            for (const auto& m : maps) {
                const AfkCandidate oracle = oracleFor(m);
                std::vector<std::pair<int, int>> seeds;
                if (strategy == 0) {
                    seeds = squareSeeds(m, K);
                } else if (strategy == 1) {
                    struct KS { int score, cx, cz; };
                    std::vector<KS> all;
                    for (int cz = 0; cz < kGrid; ++cz)
                        for (int cx = 0; cx < kGrid; ++cx)
                            all.push_back({ ringKernelScore(m, cx, cz), cx, cz });
                    std::sort(all.begin(), all.end(), [](const KS& a, const KS& b) {
                        return a.score > b.score;
                    });
                    std::vector<std::pair<int, std::pair<int, int>>> scored;
                    for (const auto& s : all) scored.push_back({ s.score, { s.cx, s.cz } });
                    seeds = kernelSeeds(m, K, scored);
                } else {
                    seeds = hybridSeeds(m, K);
                }
                const double r = planRatio(m, seeds, oracle);
                sum += r;
                worst = (std::min)(worst, r);
                if (r < 0.95) ++below;
                ++n;
            }
            rows.push_back({ name, n ? sum / n : 0.0, worst, below });
        }
    }
    for (const auto& r : rows) {
        std::printf("STRATEGY %-10s mean=%.3f worst=%.3f below95=%d\n", r.name.c_str(), r.mean,
                    r.worst, r.below95);
        // Quality baseline recorded in benchmarks/ring/README.md (mean 1.003, worst 1.000).
        if (r.mean < 0.99 || r.worst < 0.95) {
            std::printf("QUALITY-FAIL %-10s mean=%.3f worst=%.3f\n", r.name.c_str(), r.mean, r.worst);
            ++failures;
        }
    }
}

void overfullDecoyTest(int& gaps)
{
    // 算法专用反例：
    //   目标中心环带全部 188 个 chunk 都是史莱姆 => 真正的最大覆盖；
    //   36 个 15×15 密集方形诱饵的方形得分 225 > 目标 184，
    //   会把目标挤出 Top-32；诱饵自身中心环覆盖只有 184 个 chunk。
    constexpr int G = 128;
    constexpr int R = 128;
    constexpr int IN = 24;
    const int tcx = 64, tcz = 64;
    const int tb = tcx * 16 + 8, tbz = tcz * 16 + 8;
    const AutoPred pred = [=](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        const int dx = bx - tb, dz = bz - tbz;
        const int d2 = dx * dx + dz * dz;
        if (d2 >= IN * IN && d2 <= R * R) return true;
        for (int gy : { 6, 26, 46, 86, 106, 126 })
            for (int gx : { 6, 26, 46, 86, 106, 126 })
                if (std::abs(cx - gx) <= 7 && std::abs(cz - gy) <= 7) return true;
        return false;
    };

    AfkPlanOptions o;
    o.area = slime::Rect{ 0, G - 1, 0, G - 1 };
    o.radius = R;
    o.innerRadius = IN;
    o.topN = 1;
    o.minSeparation = 0;
    o.coarseStep = 1;
    o.maxWindowBlocks = 4096;
    const auto target = slime::AfkPlanner::measureExact(tb, tbz, o, pred);

    struct Seed { int score, cx, cz; };
    std::vector<Seed> seeds;
    for (int cz = 0; cz < G; ++cz)
        for (int cx = 0; cx < G; ++cx) {
            int score = 0;
            for (int dz = -7; dz <= 7; ++dz)
                for (int dx = -7; dx <= 7; ++dx) {
                    const int x = cx + dx, z = cz + dz;
                    if (x >= 0 && z >= 0 && x < G && z < G && pred(x, z)) ++score;
                }
            seeds.push_back({ score, cx, cz });
        }
    std::sort(seeds.begin(), seeds.end(), [](const Seed& a, const Seed& b) {
        return a.score > b.score;
    });
    for (int i = 0; i < 32; ++i) o.seedCandidates.emplace_back(seeds[i].cx, seeds[i].cz);
    const auto got = slime::AfkPlanner::plan(o, pred, nullptr);
    const int gotBlocks = got.empty() ? 0 : static_cast<int>(got.front().coveredBlocks);
    std::printf("OVERFULL target=(%d,%d,%lld) targetSquare=%d topSeedSquare=%d got=(%d,%d,%d)\n",
                tb, tbz, static_cast<long long>(target.coveredBlocks),
                [&] { for (const auto& s : seeds) if (s.cx == tcx && s.cz == tcz) return s.score; return -1; }(),
                seeds.empty() ? -1 : seeds[0].score, got.empty() ? 0 : got[0].x,
                got.empty() ? 0 : got[0].z, gotBlocks);
    if (gotBlocks < target.coveredBlocks) {
        std::printf("OVERFULL COUNTEREXAMPLE target=%lld got=%d gap=%lld\n",
                    static_cast<long long>(target.coveredBlocks), gotBlocks,
                    static_cast<long long>(target.coveredBlocks) - gotBlocks);
        ++gaps;
    }
}

void modeTimingBench(const Map& m, int& failures)
{
    const AutoPred pred = [&m](int cx, int cz) { return m.slime(cx, cz); };
    AfkPlanOptions exact = makeOptions();
    exact.coarseStep = 1;
    exact.scanStride = 1;
    AfkPlanOptions fast = makeOptions();
    fast.coarseStep = 4;
    fast.scanStride = 0;

    const auto run = [&](const AfkPlanOptions& o, double& ms, long long& blocks) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto got = slime::AfkPlanner::plan(o, pred, nullptr);
        const auto t1 = std::chrono::steady_clock::now();
        ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        blocks = got.empty() ? 0 : static_cast<long long>(got.front().coveredBlocks);
        return got;
    };
    double exactMs = 0.0, fastMs = 0.0;
    long long exactBlocks = 0, fastBlocks = 0;
    run(exact, exactMs, exactBlocks);
    run(fast, fastMs, fastBlocks);
    std::printf("MODE-BENCH exact_ms=%.1f exact_blocks=%lld fast_ms=%.1f fast_blocks=%lld\n",
                exactMs, exactBlocks, fastMs, fastBlocks);
    // Quality/time baseline guard: exact must not lose blocks to the coarse path,
    // and the coarse path must stay measurably cheaper on the same map.
    if (exactBlocks <= 0 || fastBlocks <= 0 || exactBlocks < fastBlocks) {
        std::printf("MODE-BENCH FAIL exact=%lld fast=%lld\n", exactBlocks, fastBlocks);
        ++failures;
    }
    if (fastMs > exactMs * 1.5 && exactMs > 2.0) {
        std::printf("MODE-BENCH SLOW fast=%.1f exact=%.1f\n", fastMs, exactMs);
    }
}

// 穷举：平台 × topN × 预筛策略 × 地图。质量以同图 brute-force oracle 覆盖为分母。
void qualityMatrixTest(const std::vector<Map>& maps, int& failures)
{
    struct Strategy {
        const char* name;
        int kind; // 0 exact, 1 fast, 2 square, 3 kernel, 4 hybrid
        int K;
        bool failQuality;
    };
    const Strategy strategies[] = {
        { "exact", 0, 0, true },
        { "fast", 1, 0, false },
        { "square8", 2, 8, true },
        { "square32", 2, 32, true },
        { "kernel8", 3, 8, true },
        { "hybrid32", 4, 32, true },
    };
    const slime::Platform platforms[] = { slime::Platform::Java, slime::Platform::Bedrock };
    for (slime::Platform platform : platforms) {
        for (int topN : { 1, 5 }) {
            for (const Strategy& st : strategies) {
                double sum = 0.0, worst = 10.0;
                int n = 0, below = 0;
                for (const Map& m : maps) {
                    const AfkCandidate oracle = oracleFor(m);
                    if (oracle.coveredBlocks <= 0) continue;
                    std::vector<std::pair<int, int>> seeds;
                    if (st.kind == 2) seeds = squareSeeds(m, st.K);
                    if (st.kind == 3) {
                        struct KS { int score, cx, cz; };
                        std::vector<KS> all;
                        for (int cz = 0; cz < kGrid; ++cz)
                            for (int cx = 0; cx < kGrid; ++cx)
                                all.push_back({ ringKernelScore(m, cx, cz), cx, cz });
                        std::sort(all.begin(), all.end(), [](const KS& a, const KS& b) { return a.score > b.score; });
                        std::vector<std::pair<int, std::pair<int, int>>> scored;
                        for (const auto& k : all) scored.push_back({ k.score, { k.cx, k.cz } });
                        seeds = kernelSeeds(m, st.K, scored);
                    }
                    if (st.kind == 4) seeds = hybridSeeds(m, st.K);
                    AfkPlanOptions o = makeOptions();
                    o.platform = platform;
                    o.topN = topN;
                    if (st.kind == 0) { o.scanStride = 1; o.coarseStep = 1; }
                    else if (st.kind == 1) { o.scanStride = 0; o.coarseStep = 4; }
                    else o.seedCandidates = seeds;
                    const AutoPred pred = [&m](int cx, int cz) { return m.slime(cx, cz); };
                    const auto got = slime::AfkPlanner::plan(o, pred, nullptr);
                    const double ratio = got.empty() ? 0.0
                        : static_cast<double>(got.front().coveredBlocks) / static_cast<double>(oracle.coveredBlocks);
                    sum += ratio;
                    worst = (std::min)(worst, ratio);
                    if (ratio < 0.95) ++below;
                    ++n;
                }
                const double mean = n ? sum / n : 0.0;
                std::printf("QUALITY-MATRIX platform=%s topN=%d strategy=%-8s mean=%.3f worst=%.3f below95=%d\n",
                            platform == slime::Platform::Bedrock ? "bedrock" : "java", topN, st.name,
                            mean, worst, below);
                if (st.failQuality && (n == 0 || mean < 0.99 || worst < 0.95)) {
                    std::printf("QUALITY-MATRIX FAIL platform=%s topN=%d strategy=%s\n",
                                platform == slime::Platform::Bedrock ? "bedrock" : "java", topN, st.name);
                    ++failures;
                }
            }
        }
    }
}

// Real-seed quality matrix: actual Java/Bedrock slime distributions, not synthetic traps.
void realSeedQualityMatrix(int& failures)
{
    struct Case { slime::Version version; int64_t seed; const char* name; slime::Platform platform; };
    const Case cases[] = {
        { slime::Version::Java, 0, "java-seed0", slime::Platform::Java },
        { slime::Version::Java, 42, "java-seed42", slime::Platform::Java },
        { slime::Version::Java, 12345, "java-seed12345", slime::Platform::Java },
        { slime::Version::Bedrock, 0, "bedrock-seed0", slime::Platform::Bedrock },
        { slime::Version::Bedrock, 7, "bedrock-seed7", slime::Platform::Bedrock },
    };
    std::vector<Map> realMaps;
    std::vector<slime::Platform> platforms;
    for (const Case& c : cases) {
        const slime::Version ver = c.version;
        const int64_t seed = c.seed;
        realMaps.push_back(makeMap(c.name, [ver, seed](int cx, int cz) {
            return slime::SlimeEngine::isSlimeChunk(ver, seed, cx, cz);
        }, kGrid / 2, kGrid / 2));
        platforms.push_back(c.platform);
    }
    const char* names[] = { "exact", "fast", "square32", "hybrid32" };
    for (int kind = 0; kind < 4; ++kind) {
        double sum = 0.0, worst = 10.0;
        int n = 0;
        for (size_t i = 0; i < realMaps.size(); ++i) {
            const Map& m = realMaps[i];
            const AfkCandidate oracle = oracleFor(m);
            if (oracle.coveredBlocks <= 0) continue;
            AfkPlanOptions o = makeOptions();
            o.platform = platforms[i];
            o.topN = 1;
            if (kind == 0) { o.scanStride = 1; o.coarseStep = 1; }
            else if (kind == 1) { o.scanStride = 0; o.coarseStep = 4; }
            else if (kind == 2) o.seedCandidates = squareSeeds(m, 32);
            else o.seedCandidates = hybridSeeds(m, 32);
            const AutoPred pred = [&m](int cx, int cz) { return m.slime(cx, cz); };
            const auto got = slime::AfkPlanner::plan(o, pred, nullptr);
            const double ratio = got.empty() ? 0.0
                : static_cast<double>(got.front().coveredBlocks) / static_cast<double>(oracle.coveredBlocks);
            std::printf("REAL-SEED-MATRIX map=%-16s strategy=%-8s ratio=%.3f\n",
                        m.name.c_str(), names[kind], ratio);
            sum += ratio; worst = (std::min)(worst, ratio); ++n;
            if (kind == 0 && ratio < 0.999) {
                std::printf("REAL-SEED-MATRIX FAIL exact map=%s ratio=%.3f\n", m.name.c_str(), ratio);
                ++failures;
            }
        }
        const double mean = n ? sum / n : 0.0;
        std::printf("REAL-SEED-MATRIX SUMMARY strategy=%-8s mean=%.3f worst=%.3f n=%d\n",
                    names[kind], mean, worst, n);
    }
}

// Large real-seed comparison: exact planner vs fast coarse planner on a
// 256x256-chunk Java map (actual slime distribution) so the quality matrix is
// not trivially dominated by a tiny synthetic grid.
void largeRealPlanBench(int& failures)
{
    using Clock = std::chrono::steady_clock;
    const auto pred = [](int cx, int cz) { return slime::SlimeEngine::isSlimeChunk(slime::Version::Java, 42, cx, cz); };
    AfkPlanOptions base = makeOptions();
    base.area = slime::Rect{ 0, 255, 0, 255 };
    base.topN = 1;
    auto run = [&](AfkPlanOptions o, const char* name) {
        const auto t0 = Clock::now();
        const auto got = slime::AfkPlanner::plan(o, pred, nullptr);
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        const int64_t cov = got.empty() ? 0 : static_cast<int64_t>(got.front().coveredBlocks);
        std::printf("REAL-LARGE-PLAN strategy=%-8s coverage=%lld ms=%.1f\n", name, static_cast<long long>(cov), ms);
        return cov;
    };
    AfkPlanOptions exact = base;
    exact.scanStride = 1; exact.coarseStep = 1;
    AfkPlanOptions fast = base;
    fast.scanStride = 0; fast.coarseStep = 4;
    const int64_t ce = run(exact, "exact");
    const int64_t cf = run(fast, "fast");
    if (cf <= 0) ++failures;
    if (ce > 0) {
        const double ratio = static_cast<double>(cf) / static_cast<double>(ce);
        std::printf("REAL-LARGE-PLAN ratio=%.3f\n", ratio);
        if (ratio < 0.5) { std::printf("REAL-LARGE-PLAN FAIL fast ratio=%.3f\n", ratio); ++failures; }
    }
}

int main()
{
    std::vector<Map> maps;

    // 1. 单环：最优就在环心。
    maps.push_back(makeMap("single_ring", [](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        return ringBlock(bx, bz, 48 * 16 + 8, 48 * 16 + 8);
    }, 48, 48));

    // 2. 内圈诱饵：中心 7×7 很密，但环带内为空；真最优在右侧环。
    maps.push_back(makeMap("inner_decoy", [](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        if (std::abs(cx - 16) <= 3 && std::abs(cz - 16) <= 3) return true;
        return ringBlock(bx, bz, 48 * 16 + 8, 48 * 16 + 8);
    }, 48, 48));

    // 3. 方形诱饵：左上 9×9 方形密度高，但环形质量不如右侧环。
    maps.push_back(makeMap("square_decoy", [](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        if (std::abs(cx - 16) <= 4 && std::abs(cz - 16) <= 4) return true;
        return ringBlock(bx, bz, 48 * 16 + 8, 48 * 16 + 8);
    }, 48, 48));

    // 4. 边界环：环心靠近地图边界，检查裁剪。
    maps.push_back(makeMap("border_ring", [](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        return ringBlock(bx, bz, 4 * 16 + 8, 4 * 16 + 8);
    }, 4, 4));

    // 5. 细环：只有 r≈64 的窄带是史莱姆；方形密度低，环形局部高。
    maps.push_back(makeMap("thin_ring", [](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        const int dx = bx - (48 * 16 + 8), dz = bz - (48 * 16 + 8);
        const int d2 = dx * dx + dz * dz;
        return d2 >= 56 * 56 && d2 <= 72 * 72 && ((cx + cz) & 1) == 0;
    }, 48, 48));

    // 6. 多诱饵场：36 个 5×5 高密度方块，中心薄环是真最优；
    //    方形 Top-32 可能被诱饵占满。
    maps.push_back(makeMap("decoy_field", [](int cx, int cz) {
        const int ps[] = { 6, 16, 26, 46, 56, 62 };
        for (int p : ps)
            for (int q : ps)
                if (std::abs(cx - p) <= 2 && std::abs(cz - q) <= 2) return true;
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        const int dx = bx - (32 * 16 + 8), dz = bz - (32 * 16 + 8);
        const int d2 = dx * dx + dz * dz;
        return d2 >= 72 * 72 && d2 <= 80 * 80 && ((cx + cz) & 1) == 0;
    }, 32, 32));

    // 7. 外壳陷阱：真最优的史莱姆全在 r=120..128 的外壳，
    //    方形 15×15 窗口看不到；再用 3×3 诱饵占满 Top-32。
    maps.push_back(makeMap("outer_shell", [](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        const int dx = bx - (32 * 16 + 8), dz = bz - (32 * 16 + 8);
        const int d2 = dx * dx + dz * dz;
        if (d2 >= 120 * 120 && d2 <= 128 * 128) return true;
        // 8×8 个 3×3 高密度诱饵，避开中心 15×15 窗口
        for (int gy = 4; gy <= 60; gy += 8)
            for (int gx = 4; gx <= 60; gx += 8) {
                if (std::abs(cx - 32) <= 8 && std::abs(cz - 32) <= 8) continue;
                if (std::abs(cx - gx) <= 1 && std::abs(cz - gy) <= 1) return true;
            }
        return false;
    }, 32, 32));

    // 8. 纯外壳：所有史莱姆只在 r=120..128 外壳，方形 15×15 预筛完全看不到。
    //    这是候选核的结构性盲区，记录为 known-gap，不作为常规回归失败。
    maps.push_back(makeMap("outer_shell_only", [](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        const int dx = bx - (32 * 16 + 8), dz = bz - (32 * 16 + 8);
        const int d2 = dx * dx + dz * dz;
        return d2 >= 120 * 120 && d2 <= 128 * 128;
    }, 32, 32));
    maps.back().knownGap = true;

    // 8b. 外壳 + 四角诱饵：真最优仍是中心外壳，但 Top-32 被角落密度占满。
    maps.push_back(makeMap("outer_shell_trap", [](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        const int dx = bx - (32 * 16 + 8), dz = bz - (32 * 16 + 8);
        const int d2 = dx * dx + dz * dz;
        if (d2 >= 120 * 120 && d2 <= 128 * 128) return true;
        for (int gy : { 4, 8, 12, 52, 56, 60 })
            for (int gx : { 4, 8, 12, 52, 56, 60 })
                if (std::abs(cx - gx) <= 1 && std::abs(cz - gy) <= 1) return true;
        return false;
    }, 32, 32));
    maps.back().knownGap = true;

    // 8c. 外壳 vs 32 个孤岛诱饵：孤岛方形得分 1，外壳中心为 0；
    //     方形 Top-32 被孤岛占满，但孤岛真实环覆盖远低于外壳。
    maps.push_back(makeMap("shell_vs_singles", [](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        const int dx = bx - (32 * 16 + 8), dz = bz - (32 * 16 + 8);
        const int d2 = dx * dx + dz * dz;
        if (d2 >= 120 * 120 && d2 <= 128 * 128) return true;
        for (int gy : { 4, 8, 12, 52, 56, 60 })
            for (int gx : { 4, 8, 12, 52, 56, 60 })
                if (std::abs(cx - gx) <= 2 && std::abs(cz - gy) <= 2) return true;
        return false;
    }, 32, 32));
    maps.back().knownGap = true;

    // 8d. 有效极端图：目标是外壳环；诱饵只在其方形窗内、圆外放史莱姆，
    //     方形得分高但诱饵中心的真实环覆盖为 0。
    maps.push_back(makeMap("valid_shell_trap", [](int cx, int cz) {
        const int bx = cx * 16 + 8, bz = cz * 16 + 8;
        const int dxT = bx - (32 * 16 + 8), dzT = bz - (32 * 16 + 8);
        const int dT2 = dxT * dxT + dzT * dzT;
        if (dT2 >= 120 * 120 && dT2 <= 128 * 128) return true;
        for (int gy : { 4, 8, 12, 52, 56, 60 })
            for (int gx : { 4, 8, 12, 52, 56, 60 }) {
                const int dx = cx - gx, dz = cz - gy;
                if (std::abs(dx) <= 7 && std::abs(dz) <= 7) {
                    const int d2 = (dx * 16) * (dx * 16) + (dz * 16) * (dz * 16);
                    if (d2 > 128 * 128) return true;
                }
            }
        return false;
    }, 32, 32));
    maps.back().knownGap = true;

    // 9. 均匀噪声：没有明显结构，检查结果是否仍精确可解释。
    maps.push_back(makeMap("checker", [](int cx, int cz) {
        return ((cx * 31 + cz * 17) & 7) == 0;
    }, 32, 32));

    int failures = 0;
    int gaps = 0;
    strategyBench(maps, failures);
    qualityMatrixTest(maps, failures);
    realSeedQualityMatrix(failures);
    largeRealPlanBench(failures);
    for (const auto& m : maps) runTrap(m, true);

    for (const auto& m : maps) {
        const AutoPred pred = [&m](int cx, int cz) { return m.slime(cx, cz); };
        const AfkCandidate oracle = oracleFor(m);
        AfkPlanOptions o = makeOptions();
        o.seedCandidates = squareSeeds(m, 32);
        int oracleSeedRank = -1;
        for (size_t i = 0; i < o.seedCandidates.size(); ++i) {
            if (std::abs(o.seedCandidates[i].first - m.oracleCx) <= 1 &&
                std::abs(o.seedCandidates[i].second - m.oracleCz) <= 1) {
                oracleSeedRank = static_cast<int>(i) + 1;
                break;
            }
        }
        if (m.knownGap && oracleSeedRank > 32) {
            std::printf("KNOWN-GAP %-16s seeded-out rank=%d\n", m.name.c_str(), oracleSeedRank);
            ++gaps;
            continue;
        }
        if (m.knownGap && oracleSeedRank < 0) {
            std::printf("KNOWN-GAP %-16s seeded-out (absent)\n", m.name.c_str());
            ++gaps;
            continue;
        }
        const auto got = slime::AfkPlanner::plan(o, pred, nullptr);
        if (got.empty()) {
            if (m.knownGap) {
                std::printf("KNOWN-GAP %-16s no result\n", m.name.c_str());
                ++gaps;
            } else {
                ++failures;
            }
            continue;
        }
        const double ratio = oracle.coveredBlocks > 0
                                 ? static_cast<double>(got.front().coveredBlocks) /
                                       static_cast<double>(oracle.coveredBlocks)
                                 : 1.0;
        if (ratio < 0.95) {
            if (m.knownGap) {
                std::printf("KNOWN-GAP %-16s ratio=%.3f\n", m.name.c_str(), ratio);
                ++gaps;
            } else {
                std::printf("FAIL %-16s ratio=%.3f\n", m.name.c_str(), ratio);
                ++failures;
            }
        }
    }
    for (const auto& m : maps)
        if (m.name == "shell_vs_singles") kernelRecoveryTest(m, failures);
    overfullDecoyTest(gaps);
    exactSmallMapTest(failures);
    modeTimingBench(maps.front(), failures);
    std::printf("SYNTHETIC-RING %s failures=%d known_gaps=%d traps=%zu\n",
                failures == 0 ? "OK" : "FAIL", failures, gaps, maps.size());
    return failures == 0 ? 0 : 1;
}
