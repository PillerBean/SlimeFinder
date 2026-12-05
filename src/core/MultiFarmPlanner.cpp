// v3.15.0：多人农场核心（近似/anytime）实现。
//
// 说明：
// - Java 现代版：主世界入口 → 下界单方块传送门，下界 16 格搜索半径；
//   因此一个传送门对应主世界约 256×256 窗口。这里按 [center-128, center+127] 的半开窗口建模。
// - 所有候选中心必须落在 8 格点阵上（Nether 整数坐标 ×8）。
// - 得分按 1×1 方块：窗口并集 ∩ 史莱姆区块 ∩ 权重>0；权重先量化到 1e9 定点，
//   保证同分比较是精确整数。
// - 小方形按方形海螺轨迹从搜索中心向外移动；用户只给大小，位置由本模块选择。
// - 时间预算内做启发式搜索；取消/超时返回当前已知最优。工具人数量为近似最优。

#include "core/MultiFarmPlanner.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace slime {
namespace {

constexpr int kWindowHalf = 128;       // 主世界窗口半边长（block）
constexpr int kWindowSide = kWindowHalf * 2;
constexpr int kChunk = 16;
constexpr int64_t kWeightScale = 1000000000LL;
constexpr int kMaxTiePlans = 20;

int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int64_t nowUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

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

struct ChunkMask {
    std::array<uint64_t, 4> w{ 0, 0, 0, 0 };
};

struct ScoreMap {
    std::unordered_map<int64_t, ChunkMask> masks;
    int64_t score = 0;
};

struct SlimeBits {
    bool valid = false;
    bool gpu = false;
    int minCX = 0;
    int minCZ = 0;
    int w = 0;
    int h = 0;
    int wpr = 0;
    std::vector<uint64_t> words;

    bool at(int cx, int cz) const
    {
        if (!valid) return false;
        const int lx = cx - minCX;
        const int lz = cz - minCZ;
        if (lx < 0 || lz < 0 || lx >= w || lz >= h) return false;
        return ((words[static_cast<size_t>(lz) * wpr + (lx >> 6)] >> (lx & 63)) & 1ULL) != 0;
    }
};

struct SmallRect {
    int minX = 0, minZ = 0, maxX = 0, maxZ = 0;
};

struct Candidate {
    int nx = 0, nz = 0;
    int cx = 0, cz = 0;
    int64_t singleScore = 0;
};

bool cancelled(const MultiFarmOptions& o)
{
    return o.cancel && o.cancel->load(std::memory_order_relaxed);
}

bool samePlanPortals(const MultiFarmPlan& a, const MultiFarmPlan& b)
{
    if (a.portals.size() != b.portals.size()) return false;
    for (size_t i = 0; i < a.portals.size(); ++i) {
        if (a.portals[i].netherX != b.portals[i].netherX ||
            a.portals[i].netherZ != b.portals[i].netherZ)
            return false;
    }
    return true;
}

} // namespace

MultiFarmEstimate estimateMultiFarmTime(int searchHalf, int scatterHalf, int portalCount)
{
    MultiFarmEstimate e;
    if (searchHalf <= 0 || scatterHalf <= 0 || scatterHalf > searchHalf || portalCount <= 0) return e;
    const int freeHalf = searchHalf - scatterHalf;
    const int rings = freeHalf / 8;
    e.smallSquareCount = 1 + 4LL * rings * (rings + 1LL);
    const double candPerSmall = static_cast<double>((scatterHalf / 4 + 1));
    const double candidates = candPerSmall * candPerSmall;
    const int pick = portalCount;
    const int pool = (std::max)(pick + 8, pick * 4);
    const double kPool = static_cast<double>(pick) * pool;
    // 回归自本机 4 组实测（K=2/4/6/8，scatter=64/128/192/256），单位为微秒/小方形。
    const double perSmallUs = 38.39 + 0.005 * candidates + 0.8326 * kPool - 0.0273 * kPool * pick;
    const double sec = static_cast<double>(e.smallSquareCount) * (std::max)(35.0, perSmallUs) / 1e6;
    e.ok = true;
    e.seconds = sec;
    e.lowSeconds = sec * 0.75;
    e.highSeconds = sec * 1.35;
    return e;
}

MultiFarmResult planMultiFarm(const MultiFarmOptions& opts)
{
    const int64_t startMs = nowMs();
    MultiFarmResult result;
    result.error.clear();
    result.cancelled = false;
    result.complete = false;
    result.gpuUsed = false;
    result.gpuScoreUsed = false;

    auto fail = [&](const char* why) {
        result.ok = false;
        result.error = why ? why : "multi farm planning failed";
        result.elapsedMs = nowMs() - startMs;
        return result;
    };

    if (opts.version != Version::Java) return fail("multi farm is Java-only");
    if (!opts.isSlimeChunk || !opts.chunkWeight) return fail("missing callbacks");
    if (opts.searchHalf <= 0 || opts.scatterHalf <= 0 || opts.scatterHalf > opts.searchHalf)
        return fail("invalid square sizes");
    if (opts.portalCount <= 0) return fail("invalid portal count");
    const int freeHalf = opts.searchHalf - opts.scatterHalf;
    if (freeHalf < 0) return fail("small square cannot fit in big square");
    {
        const int lattice = (2 * opts.scatterHalf) / 8 + 1;
        if (opts.portalCount > lattice * lattice) return fail("too many portal points");
    }

    // 区块范围：大方形 + 窗口外扩，供可选 GPU 位图与权重缓存使用。
    const int64_t rawMinX = static_cast<int64_t>(opts.centerX) - opts.searchHalf - kWindowHalf;
    const int64_t rawMaxX = static_cast<int64_t>(opts.centerX) + opts.searchHalf + kWindowHalf;
    const int64_t rawMinZ = static_cast<int64_t>(opts.centerZ) - opts.searchHalf - kWindowHalf;
    const int64_t rawMaxZ = static_cast<int64_t>(opts.centerZ) + opts.searchHalf + kWindowHalf;
    if (rawMinX < std::numeric_limits<int>::min() / 2 || rawMaxX > std::numeric_limits<int>::max() / 2 ||
        rawMinZ < std::numeric_limits<int>::min() / 2 || rawMaxZ > std::numeric_limits<int>::max() / 2)
        return fail("search range too large");

    const int minCX = floorDiv(static_cast<int>(rawMinX), kChunk);
    const int maxCX = floorDiv(static_cast<int>(rawMaxX), kChunk);
    const int minCZ = floorDiv(static_cast<int>(rawMinZ), kChunk);
    const int maxCZ = floorDiv(static_cast<int>(rawMaxZ), kChunk);
    const int64_t cw = static_cast<int64_t>(maxCX) - minCX + 1;
    const int64_t ch = static_cast<int64_t>(maxCZ) - minCZ + 1;
    if (cw <= 0 || ch <= 0) return fail("empty chunk range");

    SlimeBits bits;
    // GPU：仅对中等大小区域预取 slime 位图；超大范围退回回调，避免显存/内存爆炸。
    if (opts.gpu && cw * ch <= 16LL * 1024 * 1024) {
        const int w = static_cast<int>(cw);
        const int h = static_cast<int>(ch);
        std::vector<uint64_t> words;
        std::string err;
        if (opts.gpu->scanRectWords(Version::Java, opts.seed, minCX, minCZ, w, h, words, &err) &&
            words.size() >= static_cast<size_t>((w + 63) / 64) * h) {
            bits.valid = true;
            bits.gpu = true;
            bits.minCX = minCX;
            bits.minCZ = minCZ;
            bits.w = w;
            bits.h = h;
            bits.wpr = (w + 63) / 64;
            bits.words = std::move(words);
            result.gpuUsed = true;
        }
    }

    std::unordered_map<int64_t, int64_t> weightScaled;
    std::unordered_map<int64_t, bool> slimeCache;
    std::vector<int64_t> chunkWeightGrid;   // 先声明，填表后供高频查表使用
    auto chunkSlime = [&](int cx, int cz) -> bool {
        if (bits.valid) return bits.at(cx, cz);
        const int64_t k = chunkKey(cx, cz);
        auto it = slimeCache.find(k);
        if (it != slimeCache.end()) return it->second;
        const bool v = opts.isSlimeChunk(cx, cz);
        slimeCache.emplace(k, v);
        return v;
    };
    auto chunkWeightScaled = [&](int cx, int cz) -> int64_t {
        if (!chunkWeightGrid.empty()) {
            const int lx = cx - minCX;
            const int lz = cz - minCZ;
            if (lx >= 0 && lz >= 0 && lx < cw && lz < ch)
                return chunkWeightGrid[static_cast<size_t>(lz) * static_cast<size_t>(cw) +
                                       static_cast<size_t>(lx)];
        }
        const int64_t k = chunkKey(cx, cz);
        auto it = weightScaled.find(k);
        if (it != weightScaled.end()) return it->second;
        double w = opts.chunkWeight(cx, cz);
        if (!(w > 0.0) || !std::isfinite(w)) w = 0.0;
        const int64_t s = static_cast<int64_t>(std::llround(w * static_cast<double>(kWeightScale)));
        weightScaled.emplace(k, s);
        return s;
    };

    // v3.15.1：先把权重网格准备好，并一次性用 GPU 计算全搜索范围的 256×256 窗口得分。
    // 候选中心都在 8 格点阵上，后续单窗口得分变成 O(1) 查表，GPU 承担主要计算量。
    chunkWeightGrid.assign(static_cast<size_t>(cw) * static_cast<size_t>(ch), 0);
    for (int lz = 0; lz < ch; ++lz) {
        for (int lx = 0; lx < cw; ++lx) {
            double w = opts.chunkWeight(minCX + lx, minCZ + lz);
            if (!(w > 0.0) || !std::isfinite(w)) w = 0.0;
            chunkWeightGrid[static_cast<size_t>(lz) * static_cast<size_t>(cw) + static_cast<size_t>(lx)] =
                static_cast<int64_t>(std::llround(w * static_cast<double>(kWeightScale)));
        }
    }
    bool gpuScoreUsed = false;
    std::vector<int64_t> windowScoreCache;
    int scoreNxMin = 0, scoreNxMax = 0, scoreNzMin = 0, scoreNzMax = 0;
    if (bits.valid && bits.gpu && opts.gpu) {
        scoreNxMin = ceilDiv(static_cast<int64_t>(opts.centerX) - opts.searchHalf, 8);
        scoreNxMax = floorDiv(static_cast<int64_t>(opts.centerX) + opts.searchHalf, 8);
        scoreNzMin = ceilDiv(static_cast<int64_t>(opts.centerZ) - opts.searchHalf, 8);
        scoreNzMax = floorDiv(static_cast<int64_t>(opts.centerZ) + opts.searchHalf, 8);
        WindowScoreParams wsp;
        wsp.regionMinCX = minCX;
        wsp.regionMinCZ = minCZ;
        wsp.regionW = static_cast<int>(cw);
        wsp.regionH = static_cast<int>(ch);
        wsp.wpr = bits.wpr;
        wsp.slimeWords = bits.words.data();
        wsp.chunkWeights = chunkWeightGrid.data();
        wsp.nxMin = scoreNxMin;
        wsp.nxMax = scoreNxMax;
        wsp.nzMin = scoreNzMin;
        wsp.nzMax = scoreNzMax;
        wsp.windowHalf = kWindowHalf;
        std::vector<int64_t> gpuScores;
        std::string scoreErr;
        if (scoreNxMax >= scoreNxMin && scoreNzMax >= scoreNzMin &&
            opts.gpu->windowScores(wsp, gpuScores, &scoreErr)) {
            const size_t expect = static_cast<size_t>(scoreNxMax - scoreNxMin + 1) *
                                  static_cast<size_t>(scoreNzMax - scoreNzMin + 1);
            if (gpuScores.size() == expect) {
                windowScoreCache = std::move(gpuScores);
                gpuScoreUsed = true;
                result.gpuScoreUsed = true;
            }
        }
    }
    auto cachedWindowScore = [&](int cx, int cz, bool* found) -> int64_t {
        *found = false;
        if (!gpuScoreUsed || (cx % 8) != 0 || (cz % 8) != 0) return 0;
        const int nx = cx / 8;
        const int nz = cz / 8;
        if (nx < scoreNxMin || nx > scoreNxMax || nz < scoreNzMin || nz > scoreNzMax) return 0;
        const size_t ix = static_cast<size_t>(nx - scoreNxMin);
        const size_t iz = static_cast<size_t>(nz - scoreNzMin);
        const size_t nzCount = static_cast<size_t>(scoreNzMax - scoreNzMin + 1);
        const size_t nxCount = static_cast<size_t>(scoreNxMax - scoreNxMin + 1);
        if (ix >= nxCount || iz >= nzCount) return 0;
        *found = true;
        return windowScoreCache[iz * nxCount + ix];
    };

    auto insideSmall = [](const SmallRect& r, int cx, int cz) {
        return cx >= r.minX && cx <= r.maxX && cz >= r.minZ && cz <= r.maxZ;
    };

    auto candidateCenters = [&](const SmallRect& small, std::vector<Candidate>& out) {
        out.clear();
        const int nMinX = ceilDiv(small.minX, 8);
        const int nMaxX = floorDiv(small.maxX, 8);
        const int nMinZ = ceilDiv(small.minZ, 8);
        const int nMaxZ = floorDiv(small.maxZ, 8);
        if (nMaxX < nMinX || nMaxZ < nMinZ) return false;
        out.reserve(static_cast<size_t>(nMaxX - nMinX + 1) * static_cast<size_t>(nMaxZ - nMinZ + 1));
        for (int nz = nMinZ; nz <= nMaxZ; ++nz) {
            for (int nx = nMinX; nx <= nMaxX; ++nx) {
                Candidate c;
                c.nx = nx;
                c.nz = nz;
                c.cx = nx * 8;
                c.cz = nz * 8;
                out.push_back(c);
            }
        }
        return !out.empty();
    };

    auto singleWindowScore = [&](int cx, int cz) -> int64_t {
        bool found = false;
        const int64_t cached = cachedWindowScore(cx, cz, &found);
        if (found) return cached;
        const int minX = cx - kWindowHalf;
        const int maxX = cx + kWindowHalf - 1;
        const int minZ = cz - kWindowHalf;
        const int maxZ = cz + kWindowHalf - 1;
        int64_t score = 0;
        for (int ccz = floorDiv(minZ, kChunk); ccz <= floorDiv(maxZ, kChunk); ++ccz) {
            for (int ccx = floorDiv(minX, kChunk); ccx <= floorDiv(maxX, kChunk); ++ccx) {
                if (!chunkSlime(ccx, ccz)) continue;
                const int64_t w = chunkWeightScaled(ccx, ccz);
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
    };

    auto buildScoreMap = [&](const std::vector<Candidate>& cs, ScoreMap& sm) {
        sm.masks.clear();
        sm.score = 0;
        for (const Candidate& c : cs) {
            if (cancelled(opts)) break;
            const int minX = c.cx - kWindowHalf;
            const int maxX = c.cx + kWindowHalf - 1;
            const int minZ = c.cz - kWindowHalf;
            const int maxZ = c.cz + kWindowHalf - 1;
            for (int ccz = floorDiv(minZ, kChunk); ccz <= floorDiv(maxZ, kChunk); ++ccz) {
                for (int ccx = floorDiv(minX, kChunk); ccx <= floorDiv(maxX, kChunk); ++ccx) {
                    const int x0 = (std::max)(minX, ccx * kChunk);
                    const int x1 = (std::min)(maxX, ccx * kChunk + kChunk - 1);
                    const int z0 = (std::max)(minZ, ccz * kChunk);
                    const int z1 = (std::min)(maxZ, ccz * kChunk + kChunk - 1);
                    if (x1 < x0 || z1 < z0) continue;
                    ChunkMask& mask = sm.masks[chunkKey(ccx, ccz)];
                    for (int z = z0; z <= z1; ++z) {
                        const int lz = z - ccz * kChunk;
                        const int lx0 = x0 - ccx * kChunk;
                        const int lx1 = x1 - ccx * kChunk;
                        const uint64_t row = ((~0ULL) >> (63 - (lx1 - lx0))) << lx0;
                        mask.w[lz >> 2] |= row << ((lz & 3) * 16);
                    }
                }
            }
        }
        for (const auto& kv : sm.masks) {
            const int cx = static_cast<int>(kv.first >> 32);
            const int cz = static_cast<int>(static_cast<int32_t>(kv.first & 0xffffffffULL));
            if (!chunkSlime(cx, cz)) continue;
            const int64_t w = chunkWeightScaled(cx, cz);
            if (w <= 0) continue;
            int blocks = 0;
            for (uint64_t v : kv.second.w) blocks += std::popcount(v);
            sm.score += static_cast<int64_t>(blocks) * w;
        }
    };

    // v3.15.2：窗口中心在 8 格点阵，chunk 对齐只有 4 种余数；预生成 4 套掩码模板，
    // 局部交换时直接按模板合并到小方形固定网格，避免为每个候选/每次 trial 重建掩码。
    struct MaskTemplate {
        int dx = 0;
        int dz = 0;
        ChunkMask mask;
    };
    auto buildMaskTemplates = [&](int parityX, int parityZ) {
        std::vector<MaskTemplate> out;
        const int cx = parityX ? 8 : 0;
        const int cz = parityZ ? 8 : 0;
        const int minX = cx - kWindowHalf;
        const int maxX = cx + kWindowHalf - 1;
        const int minZ = cz - kWindowHalf;
        const int maxZ = cz + kWindowHalf - 1;
        const int baseCX = floorDiv(minX, kChunk);
        const int baseCZ = floorDiv(minZ, kChunk);
        for (int ccz = baseCZ; ccz <= floorDiv(maxZ, kChunk); ++ccz) {
            for (int ccx = baseCX; ccx <= floorDiv(maxX, kChunk); ++ccx) {
                const int x0 = (std::max)(minX, ccx * kChunk);
                const int x1 = (std::min)(maxX, ccx * kChunk + kChunk - 1);
                const int z0 = (std::max)(minZ, ccz * kChunk);
                const int z1 = (std::min)(maxZ, ccz * kChunk + kChunk - 1);
                if (x1 < x0 || z1 < z0) continue;
                ChunkMask mask;
                for (int z = z0; z <= z1; ++z) {
                    const int lz = z - ccz * kChunk;
                    const int lx0 = x0 - ccx * kChunk;
                    const int lx1 = x1 - ccx * kChunk;
                    const uint64_t row = ((~0ULL) >> (63 - (lx1 - lx0))) << lx0;
                    mask.w[lz >> 2] |= row << ((lz & 3) * 16);
                }
                out.push_back(MaskTemplate{ ccx - baseCX, ccz - baseCZ, mask });
            }
        }
        return out;
    };
    std::array<std::vector<MaskTemplate>, 4> maskTemplates;
    for (int pz = 0; pz < 2; ++pz)
        for (int px = 0; px < 2; ++px)
            maskTemplates[static_cast<size_t>(pz * 2 + px)] = buildMaskTemplates(px, pz);
    struct CandidateMaskRef {
        const std::vector<MaskTemplate>* tmpl = nullptr;
        int baseCX = 0;
        int baseCZ = 0;
    };
    auto maskRefFor = [&](const Candidate& c) {
        const int parityX = (((c.cx % 16) + 16) % 16 == 8) ? 1 : 0;
        const int parityZ = (((c.cz % 16) + 16) % 16 == 8) ? 1 : 0;
        CandidateMaskRef r;
        r.tmpl = &maskTemplates[static_cast<size_t>(parityZ * 2 + parityX)];
        r.baseCX = floorDiv(c.cx - kWindowHalf, kChunk);
        r.baseCZ = floorDiv(c.cz - kWindowHalf, kChunk);
        return r;
    };

    // 近似工具人覆盖：把每个有覆盖的有效区块中心当作目标点，用 24~128 环的候选点贪心覆盖。
    // 1×1 格子的精确几何集合覆盖代价很高；这里输出近似最少人数（目标区块必被覆盖）。
    auto buildTools = [&](const ScoreMap& sm, MultiFarmPlan& plan) {
        std::vector<std::pair<int, int>> targets; // block coords of chunk centers
        targets.reserve(sm.masks.size());
        for (const auto& kv : sm.masks) {
            const int cx = static_cast<int>(kv.first >> 32);
            const int cz = static_cast<int>(static_cast<int32_t>(kv.first & 0xffffffffULL));
            if (!chunkSlime(cx, cz) || chunkWeightScaled(cx, cz) <= 0) continue;
            bool any = false;
            for (uint64_t v : kv.second.w) any = any || v != 0;
            if (any) targets.emplace_back(cx * kChunk + 8, cz * kChunk + 8);
        }
        if (targets.empty()) return;
        struct ToolCand {
            int x, z;
            std::vector<int> cover;
        };
        std::vector<std::pair<int, int>> centers;
        centers.reserve(targets.size() * 8);
        static const int off[8][2] = { { 72, 0 }, { -72, 0 }, { 0, 72 }, { 0, -72 },
                                        { 51, 51 }, { -51, 51 }, { 51, -51 }, { -51, -51 } };
        for (const auto& t : targets) {
            if (cancelled(opts)) return;
            for (const auto& d : off) centers.emplace_back(t.first + d[0], t.second + d[1]);
        }
        std::sort(centers.begin(), centers.end());
        centers.erase(std::unique(centers.begin(), centers.end()), centers.end());
        std::vector<ToolCand> cands;
        cands.reserve(centers.size());
        for (const auto& c : centers) {
            double dx = static_cast<double>(c.first - targets.front().first);
            (void)dx;
            ToolCand tc;
            tc.x = c.first;
            tc.z = c.second;
            tc.cover.reserve(targets.size());
            for (size_t i = 0; i < targets.size(); ++i) {
                // 目标是一个 16×16 区块：候选工具必须让整块都落在 24..128 环带内。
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
        size_t left = targets.size();
        std::unordered_set<int64_t> used;
        while (left > 0) {
            if (cancelled(opts)) return;
            int best = -1;
            size_t bestGain = 0;
            for (size_t ci = 0; ci < cands.size(); ++ci) {
                if ((ci & 255) == 0 && cancelled(opts)) return;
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
                // 兜底：给每个未覆盖目标单独放一个偏移 72 的挂机点
                for (size_t i = 0; i < targets.size(); ++i) {
                    if (covered[i]) continue;
                    MultiFarmTool t;
                    t.x = targets[i].first + 72;
                    t.y = opts.toolY;
                    t.z = targets[i].second;
                    plan.tools.push_back(t);
                    covered[i] = 1;
                    --left;
                }
                break;
            }
            MultiFarmTool t;
            t.x = cands[best].x;
            t.y = opts.toolY;
            t.z = cands[best].z;
            plan.tools.push_back(t);
            const int64_t key = (static_cast<int64_t>(t.x) << 32) ^ static_cast<uint32_t>(t.z);
            used.insert(key);
            for (int idx : cands[best].cover) {
                if (!covered[static_cast<size_t>(idx)]) {
                    covered[static_cast<size_t>(idx)] = 1;
                    --left;
                }
            }
        }
    };

    auto makePlan = [&](const SmallRect& small, const std::vector<Candidate>& cs, int64_t score) {
        MultiFarmPlan p;
        p.smallMinX = small.minX;
        p.smallMinZ = small.minZ;
        p.smallMaxX = small.maxX;
        p.smallMaxZ = small.maxZ;
        p.scoreScaled = score;
        p.score = static_cast<double>(score) / static_cast<double>(kWeightScale);
        p.portals.reserve(cs.size());
        p.windows.reserve(cs.size());
        for (const Candidate& c : cs) {
            MultiFarmPortal port;
            port.netherX = c.nx;
            port.netherZ = c.nz;
            port.overX = c.cx;
            port.overZ = c.cz;
            p.portals.push_back(port);
            MultiFarmWindow w;
            w.minX = c.cx - kWindowHalf;
            w.maxX = c.cx + kWindowHalf - 1;
            w.minZ = c.cz - kWindowHalf;
            w.maxZ = c.cz + kWindowHalf - 1;
            p.windows.push_back(w);
        }
        return p;
    };

    int64_t lastBestMs = startMs;
    int64_t lastBestNotifyMs = 0;
    auto notifyBest = [&](const MultiFarmPlan& p) {
        const int64_t now = nowMs();
        lastBestMs = now;
        // GUI 刷新限速约 10Hz；实际“最近一次最优更新”时间仍按每次最优精确记录。
        if (opts.onBest && (lastBestNotifyMs == 0 || now - lastBestNotifyMs >= 100)) {
            lastBestNotifyMs = now;
            opts.onBest(p, now - startMs);
        }
    };
    auto offer = [&](MultiFarmPlan& p, const std::vector<Candidate>& cs) {
        bool accepted = false;
        bool newBest = false;
        if (result.best.empty()) {
            accepted = true;
            newBest = true;
        } else if (p.scoreScaled > result.best.front().scoreScaled) {
            result.best.clear();
            accepted = true;
            newBest = true;
        } else if (p.scoreScaled == result.best.front().scoreScaled) {
            for (const auto& b : result.best) {
                if (samePlanPortals(b, p)) return;
            }
            accepted = static_cast<int>(result.best.size()) < kMaxTiePlans;
        }
        if (!accepted) return;
        // 只有真正进入候选集的方案才构造昂贵的挂机点覆盖列表；绝大多数 trial 不需要。
        ScoreMap sm;
        buildScoreMap(cs, sm);
        buildTools(sm, p);
        result.best.push_back(p);
        if (newBest) notifyBest(p);
    };

    auto progress = [&](double value) {
        if (!opts.progress) return;
        MultiFarmProgress mp;
        mp.fraction = value;
        mp.bestScore = result.best.empty() ? 0 : result.best.front().scoreScaled;
        const int64_t now = nowMs();
        mp.elapsedMs = now - startMs;
        mp.sinceBestMs = now - lastBestMs;
        opts.progress(mp);
    };

    // 以搜索中心为起点，生成小方形中心的海螺（方形螺旋）轨迹。步长 8：只有 8 格点阵有实际意义。
    auto spiralCenter = [&](int ring, int idx, int step, int& ox, int& oz) {
        if (ring == 0) {
            ox = 0;
            oz = 0;
            return;
        }
        const int per = (2 * ring) / step;
        const int side = (std::max)(1, per);
        int k = idx;
        const int total = 4 * side;
        k %= total;
        const int r = ring;
        if (k < side) { ox = -r + k * step; oz = -r; }
        else if (k < 2 * side) { ox = r; oz = -r + (k - side) * step; }
        else if (k < 3 * side) { ox = r - (k - 2 * side) * step; oz = r; }
        else { ox = -r; oz = r - (k - 3 * side) * step; }
    };

    const int maxRing = freeHalf;
    const int step = 8;
    int64_t lastProgressMs = startMs;
    std::vector<int64_t> gridCellWeight;
    const bool profile = std::getenv("SLIME_MULTI_PROFILE") != nullptr;
    int64_t tCandidatesUs = 0;
    int64_t tMasksUs = 0;
    int64_t tScoreUs = 0;
    int64_t tPlanUs = 0;
    int processed = 0;
    int totalSmallSquares = 0;
    for (int r = 0; r <= maxRing; r += step)
        totalSmallSquares += (r == 0) ? 1 : (4 * (2 * r / step));

    // 初始可行解：中心处小方形 + 按与中心距离最近的 K 个点阵中心
    {
        SmallRect small{ opts.centerX - opts.scatterHalf, opts.centerZ - opts.scatterHalf,
                         opts.centerX + opts.scatterHalf, opts.centerZ + opts.scatterHalf };
        std::vector<Candidate> cs;
        if (candidateCenters(small, cs) && static_cast<int>(cs.size()) >= opts.portalCount) {
            std::sort(cs.begin(), cs.end(), [&](const Candidate& a, const Candidate& b) {
                const int64_t da = (int64_t)(a.cx - opts.centerX) * (a.cx - opts.centerX) +
                                   (int64_t)(a.cz - opts.centerZ) * (a.cz - opts.centerZ);
                const int64_t db = (int64_t)(b.cx - opts.centerX) * (b.cx - opts.centerX) +
                                   (int64_t)(b.cz - opts.centerZ) * (b.cz - opts.centerZ);
                if (da != db) return da < db;
                if (a.nz != b.nz) return a.nz < b.nz;
                return a.nx < b.nx;
            });
            cs.resize(static_cast<size_t>(opts.portalCount));
            ScoreMap sm;
            buildScoreMap(cs, sm);
            MultiFarmPlan initial = makePlan(small, cs, sm.score);
            offer(initial, cs);
            progress(0.01);
        }
    }

    bool anySmall = false;
    bool cancelledByUser = false;
    bool outOfTime = false;
    for (int ring = 0; ring <= maxRing && !cancelled(opts) && !outOfTime; ring += step) {
        const int positions = (ring == 0) ? 1 : 4 * (2 * ring / step);
        for (int pi = 0; pi < positions; ++pi) {
            if (cancelled(opts)) { cancelledByUser = true; break; }
            if (opts.timeBudgetMs > 0 && nowMs() - startMs >= opts.timeBudgetMs) { outOfTime = true; break; }
            if (ring < 0) continue;
            int ox = 0, oz = 0;
            spiralCenter(ring, pi, step, ox, oz);
            if (std::abs(ox) > freeHalf || std::abs(oz) > freeHalf) continue;
            SmallRect small{ opts.centerX + ox - opts.scatterHalf, opts.centerZ + oz - opts.scatterHalf,
                             opts.centerX + ox + opts.scatterHalf, opts.centerZ + oz + opts.scatterHalf };
            if (small.minX < opts.centerX - opts.searchHalf || small.maxX > opts.centerX + opts.searchHalf ||
                small.minZ < opts.centerZ - opts.searchHalf || small.maxZ > opts.centerZ + opts.searchHalf)
                continue;
            const int64_t tStage0 = profile ? nowUs() : 0;
            std::vector<Candidate> cs;
            if (!candidateCenters(small, cs)) continue;
            if (static_cast<int>(cs.size()) < opts.portalCount) continue;
            anySmall = true;
            // 候选很多时按单窗口分数预筛，减小暴力规模；每个小方形取前 K*8 再贪心加固。
            if (cs.size() > 20000) {
                std::sort(cs.begin(), cs.end(), [&](const Candidate& a, const Candidate& b) {
                    const int64_t da = (int64_t)(a.cx - opts.centerX) * (a.cx - opts.centerX) +
                                       (int64_t)(a.cz - opts.centerZ) * (a.cz - opts.centerZ);
                    const int64_t db = (int64_t)(b.cx - opts.centerX) * (b.cx - opts.centerX) +
                                       (int64_t)(b.cz - opts.centerZ) * (b.cz - opts.centerZ);
                    if (da != db) return da < db;
                    if (a.nz != b.nz) return a.nz < b.nz;
                    return a.nx < b.nx;
                });
                cs.resize(20000);
            }
            const int pick = (std::min)(opts.portalCount, static_cast<int>(cs.size()));
            const int poolN = (std::min)(static_cast<int>(cs.size()),
                                        (std::max)(pick + 8, pick * 4));
            for (Candidate& c : cs) c.singleScore = singleWindowScore(c.cx, c.cz);
            // 只需要单窗口分数最高的 poolN 个候选；partial_sort 避免对上千候选全排序。
            const auto betterSingle = [](const Candidate& a, const Candidate& b) {
                if (a.singleScore != b.singleScore) return a.singleScore > b.singleScore;
                if (a.nz != b.nz) return a.nz < b.nz;
                return a.nx < b.nx;
            };
            if (poolN < static_cast<int>(cs.size())) {
                std::partial_sort(cs.begin(), cs.begin() + poolN, cs.end(), betterSingle);
                cs.resize(static_cast<size_t>(poolN));
            } else {
                std::sort(cs.begin(), cs.end(), betterSingle);
            }
            if (profile) tCandidatesUs += nowUs() - tStage0;
            std::vector<int> sel(pick);
            std::vector<char> inSel(cs.size(), 0);
            for (int i = 0; i < pick; ++i) { sel[i] = i; inSel[i] = 1; }
            const int gridMinCX = floorDiv(small.minX - kWindowHalf, kChunk);
            const int gridMinCZ = floorDiv(small.minZ - kWindowHalf, kChunk);
            const int gridMaxCX = floorDiv(small.maxX + kWindowHalf - 1, kChunk);
            const int gridMaxCZ = floorDiv(small.maxZ + kWindowHalf - 1, kChunk);
            const int gridW = gridMaxCX - gridMinCX + 1;
            const int gridH = gridMaxCZ - gridMinCZ + 1;
            const int64_t tMask0 = profile ? nowUs() : 0;
            gridCellWeight.resize(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
            for (int lz = 0; lz < gridH; ++lz) {
                for (int lx = 0; lx < gridW; ++lx) {
                    const int cx = gridMinCX + lx;
                    const int cz = gridMinCZ + lz;
                    int64_t w = chunkSlime(cx, cz) ? chunkWeightScaled(cx, cz) : 0;
                    gridCellWeight[static_cast<size_t>(lz) * static_cast<size_t>(gridW) +
                                   static_cast<size_t>(lx)] = (w > 0) ? w : 0;
                }
            }
            std::vector<CandidateMaskRef> maskRefs(static_cast<size_t>(poolN));
            for (int i = 0; i < poolN; ++i) maskRefs[static_cast<size_t>(i)] = maskRefFor(cs[static_cast<size_t>(i)]);
            if (profile) tMasksUs += nowUs() - tMask0;
            const int64_t tScore0 = profile ? nowUs() : 0;
            std::vector<ChunkMask> unionMasks(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
            std::vector<uint32_t> unionStamp(unionMasks.size(), 0);
            std::vector<int> unionTouched;
            unionTouched.reserve(static_cast<size_t>(gridW) * static_cast<size_t>(gridH));
            uint32_t unionGeneration = 0;
            auto scoreOnly = [&](const std::vector<int>& idx) -> int64_t {
                ++unionGeneration;
                if (unionGeneration == 0) {
                    std::fill(unionStamp.begin(), unionStamp.end(), 0);
                    unionGeneration = 1;
                }
                unionTouched.clear();
                for (int i : idx) {
                    const CandidateMaskRef& ref = maskRefs[static_cast<size_t>(i)];
                    for (const MaskTemplate& mt : *ref.tmpl) {
                        const int ccx = ref.baseCX + mt.dx;
                        const int ccz = ref.baseCZ + mt.dz;
                        const int localIdx = (ccz - gridMinCZ) * gridW + (ccx - gridMinCX);
                        const size_t at = static_cast<size_t>(localIdx);
                        if (unionStamp[at] != unionGeneration) {
                            unionStamp[at] = unionGeneration;
                            unionMasks[at] = mt.mask;
                            unionTouched.push_back(localIdx);
                        } else {
                            ChunkMask& dst = unionMasks[at];
                            dst.w[0] |= mt.mask.w[0];
                            dst.w[1] |= mt.mask.w[1];
                            dst.w[2] |= mt.mask.w[2];
                            dst.w[3] |= mt.mask.w[3];
                        }
                    }
                }
                int64_t score = 0;
                for (int localIdx : unionTouched) {
                    const int64_t w = gridCellWeight[static_cast<size_t>(localIdx)];
                    if (w <= 0) continue;
                    int blocks = 0;
                    for (uint64_t v : unionMasks[static_cast<size_t>(localIdx)].w) blocks += std::popcount(v);
                    score += static_cast<int64_t>(blocks) * w;
                }
                return score;
            };
            int64_t bestLocal = scoreOnly(sel);
            for (int pass = 0; pass < 2 && !cancelled(opts); ++pass) {
                bool improved = false;
                for (int si = 0; si < pick && !improved; ++si) {
                    for (int ci = 0; ci < poolN; ++ci) {
                        if (inSel[static_cast<size_t>(ci)]) continue;
                        std::vector<int> trial = sel;
                        trial[static_cast<size_t>(si)] = ci;
                        const int64_t v = scoreOnly(trial);
                        if (v > bestLocal) {
                            inSel[static_cast<size_t>(sel[static_cast<size_t>(si)])] = 0;
                            inSel[static_cast<size_t>(ci)] = 1;
                            sel = std::move(trial);
                            bestLocal = v;
                            improved = true;
                            break;
                        }
                    }
                }
                if (!improved) break;
                if (opts.timeBudgetMs > 0 && nowMs() - startMs >= opts.timeBudgetMs) break;
            }
            if (profile) tScoreUs += nowUs() - tScore0;
            std::vector<Candidate> picked;
            picked.reserve(sel.size());
            for (int i : sel) picked.push_back(cs[static_cast<size_t>(i)]);
            const int64_t tPlan0 = profile ? nowUs() : 0;
            MultiFarmPlan plan = makePlan(small, picked, bestLocal);
            offer(plan, picked);
            if (profile) tPlanUs += nowUs() - tPlan0;
            ++processed;
            const int64_t nowProgress = nowMs();
            if (opts.progress && ((processed % 4) == 0 || nowProgress - lastProgressMs >= 100)) {
                lastProgressMs = nowProgress;
                progress(totalSmallSquares > 0 ? (std::min)(0.99, static_cast<double>(processed) /
                                                                     static_cast<double>(totalSmallSquares))
                                              : 0.0);
            }
        }
        if (cancelledByUser || outOfTime) break;
    }
    if (cancelled(opts)) cancelledByUser = true;

    result.cancelled = cancelledByUser;
    result.complete = !cancelledByUser && !outOfTime && anySmall;
    if (result.best.empty())
        return fail("no feasible plan");
    result.ok = true;
    result.elapsedMs = nowMs() - startMs;
    if (profile) {
        std::fprintf(stderr,
                     "[multi-profile] total=%lldms cand=%lldms masks=%lldms score=%lldms plan=%lldms small=%d\n",
                     static_cast<long long>(result.elapsedMs),
                     static_cast<long long>(tCandidatesUs / 1000),
                     static_cast<long long>(tMasksUs / 1000),
                     static_cast<long long>(tScoreUs / 1000),
                     static_cast<long long>(tPlanUs / 1000), processed);
    }
    return result;
}

} // namespace slime
