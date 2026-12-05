// v3.15.2（brute 研究）：保最优性加速/上界剪枝基础件实现。数学与结论见头文件注释与
// docs/research/3.15.2/brute_pruning.md。

#include "core/MultiFarmPrune.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <limits>

namespace slime {
namespace multifarm {
namespace {

constexpr int kWindowHalf = 128;
constexpr int kChunk = 16;

// 与 MultiFarmPlanner 内部一致的 floor 除法（负数安全）。
int floorDiv(int a, int b)
{
    const int q = a / b;
    const int r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
}

} // namespace

bool buildWindowScoreFrame(const GridView& grid, int nxMin, int nxMax, int nzMin, int nzMax,
                           int64_t budgetBytes, WindowScoreFrame& out)
{
    out.clear();
    if (!grid.slime || !grid.weight || grid.w <= 0 || grid.h <= 0) return false;
    if (nxMax < nxMin || nzMax < nzMin) return false;
    const int64_t nxCount = static_cast<int64_t>(nxMax) - nxMin + 1;
    const int64_t nzCount = static_cast<int64_t>(nzMax) - nzMin + 1;
    if (nxCount > std::numeric_limits<int>::max() || nzCount > std::numeric_limits<int>::max())
        return false;

    // 峰值内存：行前缀 HP((h+1)×nxCount) + 结果表(nzCount×nxCount) + 单行前缀(w+1)。
    const int64_t bytes = (static_cast<int64_t>(grid.h) + 1) * nxCount * 8 +
                          nzCount * nxCount * 8 + (static_cast<int64_t>(grid.w) + 1) * 8;
    if (budgetBytes > 0 && bytes > budgetBytes) return false;

    // ---- 第一维（chunk 行内 x 方向）：每个 chunk 行的窗口水平分 H_r[nx] ----
    // H_r[nx] = Σ_c overlapX(c)·v[r][c]；窗口 x 覆盖 [8nx-128, 8nx+127]。
    // 用行前缀 + 「整块 16 倍 − 首尾半格修正」O(1) 得到（窗口按 8 block 对齐，
    // 与 16 block 的 chunk 网格只有 0/8 两种相位，k=(16-e)∈{0,8}）。
    std::vector<int64_t> hp((static_cast<size_t>(grid.h) + 1) * static_cast<size_t>(nxCount),
                            0);
    std::vector<int64_t> pref(static_cast<size_t>(grid.w) + 1, 0);
    for (int lr = 0; lr < grid.h; ++lr) {
        const uint8_t* slimeRow = grid.slime + static_cast<size_t>(lr) * grid.w;
        const int64_t* weightRow = grid.weight + static_cast<size_t>(lr) * grid.w;
        pref[0] = 0;
        for (int i = 0; i < grid.w; ++i) {
            int64_t v = 0;
            if (slimeRow[i]) {
                const int64_t w = weightRow[i];
                if (w > 0) v = w;
            }
            pref[static_cast<size_t>(i) + 1] = pref[static_cast<size_t>(i)] + v;
        }
        const int64_t* prev = hp.data() + static_cast<size_t>(lr) * static_cast<size_t>(nxCount);
        int64_t* cur = hp.data() + static_cast<size_t>(lr + 1) * static_cast<size_t>(nxCount);
        for (int64_t ix = 0; ix < nxCount; ++ix) {
            const int nx = nxMin + static_cast<int>(ix);
            const int a = nx * 8 - kWindowHalf;
            const int c0 = floorDiv(a, kChunk);
            const int c1 = floorDiv(a + 255, kChunk);
            const int lc0 = c0 - grid.minCX;
            const int lc1 = c1 - grid.minCX;
            if (lc0 < 0 || lc1 >= grid.w || lc1 < lc0) return false;
            const int ox = a - c0 * kChunk;                 // 0 或 8
            const int e = a + 256 - c1 * kChunk;            // 16 或 8
            const int64_t sumV = pref[static_cast<size_t>(lc1) + 1] -
                                 pref[static_cast<size_t>(lc0)];
            const int64_t v0 = pref[static_cast<size_t>(lc0) + 1] -
                               pref[static_cast<size_t>(lc0)];
            const int64_t v1 = pref[static_cast<size_t>(lc1) + 1] -
                               pref[static_cast<size_t>(lc1)];
            const int64_t h = 16 * sumV - static_cast<int64_t>(ox) * v0 -
                              static_cast<int64_t>(16 - e) * v1;
            cur[static_cast<size_t>(ix)] = prev[static_cast<size_t>(ix)] + h;
        }
    }

    // ---- 第二维（chunk 行方向）：HP 行前缀 + 与 x 方向同构的半格修正 ----
    out.minNx = nxMin;
    out.maxNx = nxMax;
    out.minNz = nzMin;
    out.maxNz = nzMax;
    out.nxCount = static_cast<int>(nxCount);
    out.nzCount = static_cast<int>(nzCount);
    out.scores.assign(static_cast<size_t>(nxCount * nzCount), 0);
    const int nxc = static_cast<int>(nxCount);
    for (int64_t iz = 0; iz < nzCount; ++iz) {
        const int nz = nzMin + static_cast<int>(iz);
        const int a = nz * 8 - kWindowHalf;
        const int r0 = floorDiv(a, kChunk);
        const int r1 = floorDiv(a + 255, kChunk);
        const int lr0 = r0 - grid.minCZ;
        const int lr1 = r1 - grid.minCZ;
        if (lr0 < 0 || lr1 >= grid.h || lr1 < lr0) return false;
        const int oz = a - r0 * kChunk;                     // 0 或 8
        const int e = a + 256 - r1 * kChunk;                // 16 或 8
        const int64_t* row0 = hp.data() + static_cast<size_t>(lr0) * static_cast<size_t>(nxc);
        const int64_t* row0p =
            hp.data() + static_cast<size_t>(lr0 + 1) * static_cast<size_t>(nxc);
        const int64_t* row1 = hp.data() + static_cast<size_t>(lr1) * static_cast<size_t>(nxc);
        const int64_t* row1p =
            hp.data() + static_cast<size_t>(lr1 + 1) * static_cast<size_t>(nxc);
        int64_t* dst = out.scores.data() + static_cast<size_t>(iz) * static_cast<size_t>(nxc);
        const int64_t ozMul = static_cast<int64_t>(oz);
        const int64_t tailMul = static_cast<int64_t>(16 - e);
        for (int ix = 0; ix < nxc; ++ix) {
            const int64_t sumH = row1p[ix] - row0[ix];
            const int64_t h0 = row0p[ix] - row0[ix];
            const int64_t h1 = row1p[ix] - row1[ix];
            dst[ix] = 16 * sumH - ozMul * h0 - tailMul * h1;
        }
    }
    return true;
}

void buildWindowRank(const WindowScoreFrame& frame, WindowRank& out)
{
    out.clear();
    if (!frame.valid()) return;
    const int64_t count = static_cast<int64_t>(frame.nxCount) * frame.nzCount;
    if (count <= 0 || count > std::numeric_limits<int32_t>::max()) return;
    out.frame = &frame;
    out.order.resize(static_cast<size_t>(count));
    for (int64_t i = 0; i < count; ++i) out.order[static_cast<size_t>(i)] = static_cast<int32_t>(i);
    const int nxc = frame.nxCount;
    const int64_t* scores = frame.scores.data();
    std::sort(out.order.begin(), out.order.end(), [&](int32_t a, int32_t b) {
        const int64_t sa = scores[a];
        const int64_t sb = scores[b];
        if (sa != sb) return sa > sb;
        const int az = static_cast<int>(a) / nxc;
        const int bz = static_cast<int>(b) / nxc;
        if (az != bz) return az < bz;
        return (static_cast<int>(a) % nxc) < (static_cast<int>(b) % nxc);
    });
}

bool collectTopWindows(const WindowRank& rank, int nx0, int nx1, int nz0, int nz1, int poolN,
                       int maxScan, std::vector<RankedWindow>& out, bool* exhausted)
{
    out.clear();
    if (exhausted) *exhausted = false;
    if (!rank.valid() || poolN <= 0) {
        if (exhausted) *exhausted = true;
        return true;
    }
    const WindowScoreFrame& frame = *rank.frame;
    const int nxc = frame.nxCount;
    int scanned = 0;
    for (int32_t idx : rank.order) {
        if (maxScan >= 0 && scanned >= maxScan) {
            out.clear();
            return false;
        }
        ++scanned;
        const int iz = static_cast<int>(idx) / nxc;
        const int ix = static_cast<int>(idx) % nxc;
        const int nx = frame.minNx + ix;
        const int nz = frame.minNz + iz;
        if (nx >= nx0 && nx <= nx1 && nz >= nz0 && nz <= nz1) {
            out.push_back(RankedWindow{ nx, nz, frame.scores[static_cast<size_t>(idx)] });
            if (static_cast<int>(out.size()) >= poolN) return true;
        }
    }
    if (exhausted) *exhausted = true;
    return true;
}

int64_t topKSumInRect(const WindowScoreFrame& frame, int nx0, int nx1, int nz0, int nz1, int k)
{
    if (!frame.valid() || k <= 0) return 0;
    nx0 = (std::max)(nx0, frame.minNx);
    nx1 = (std::min)(nx1, frame.maxNx);
    nz0 = (std::max)(nz0, frame.minNz);
    nz1 = (std::min)(nz1, frame.maxNz);
    if (nx1 < nx0 || nz1 < nz0) return 0;
    // 小顶堆式的「k 个最大」维护；k 通常 ≤ 16，顺序表足够快。
    std::vector<int64_t> top;
    top.reserve(static_cast<size_t>(k));
    for (int nz = nz0; nz <= nz1; ++nz) {
        const int64_t* row = frame.scores.data() +
                             static_cast<size_t>(nz - frame.minNz) *
                                 static_cast<size_t>(frame.nxCount) +
                             static_cast<size_t>(nx0 - frame.minNx);
        const int n = nx1 - nx0 + 1;
        for (int i = 0; i < n; ++i) {
            const int64_t s = row[i];
            if (static_cast<int>(top.size()) < k) {
                top.push_back(s);
                std::push_heap(top.begin(), top.end(), std::greater<int64_t>());
            } else if (s > top.front()) {
                std::pop_heap(top.begin(), top.end(), std::greater<int64_t>());
                top.back() = s;
                std::push_heap(top.begin(), top.end(), std::greater<int64_t>());
            }
        }
    }
    int64_t sum = 0;
    for (int64_t v : top) sum += v;
    return sum;
}

int64_t unionUpperBoundTopK(const WindowScoreFrame& frame, int nx0, int nx1, int nz0, int nz1,
                            int k)
{
    return topKSumInRect(frame, nx0, nx1, nz0, nz1, k);
}

int64_t ChunkWeightPrefix::sum(int cx0, int cx1, int cz0, int cz1) const noexcept
{
    if (!valid() || cx1 < cx0 || cz1 < cz0) return 0;
    cx0 = (std::max)(cx0, minCX);
    cx1 = (std::min)(cx1, minCX + w - 1);
    cz0 = (std::max)(cz0, minCZ);
    cz1 = (std::min)(cz1, minCZ + h - 1);
    if (cx1 < cx0 || cz1 < cz0) return 0;
    const int stride = w + 1;
    const int lx0 = cx0 - minCX;
    const int lx1 = cx1 - minCX + 1;
    const int lz0 = cz0 - minCZ;
    const int lz1 = cz1 - minCZ + 1;
    const auto at = [&](int x, int z) -> int64_t {
        return prefix[static_cast<size_t>(z) * static_cast<size_t>(stride) +
                      static_cast<size_t>(x)];
    };
    return at(lx1, lz1) - at(lx0, lz1) - at(lx1, lz0) + at(lx0, lz0);
}

bool buildChunkWeightPrefix(const GridView& grid, ChunkWeightPrefix& out)
{
    out.clear();
    if (!grid.slime || !grid.weight || grid.w <= 0 || grid.h <= 0) return false;
    out.minCX = grid.minCX;
    out.minCZ = grid.minCZ;
    out.w = grid.w;
    out.h = grid.h;
    const size_t stride = static_cast<size_t>(grid.w) + 1;
    out.prefix.assign((static_cast<size_t>(grid.h) + 1) * stride, 0);
    for (int lz = 0; lz < grid.h; ++lz) {
        const uint8_t* slimeRow = grid.slime + static_cast<size_t>(lz) * grid.w;
        const int64_t* weightRow = grid.weight + static_cast<size_t>(lz) * grid.w;
        int64_t rowSum = 0;
        for (int lx = 0; lx < grid.w; ++lx) {
            int64_t v = 0;
            if (slimeRow[lx]) {
                const int64_t w = weightRow[lx];
                if (w > 0) v = w;
            }
            rowSum += v;
            out.prefix[static_cast<size_t>(lz + 1) * stride + static_cast<size_t>(lx) + 1] =
                out.prefix[static_cast<size_t>(lz) * stride + static_cast<size_t>(lx) + 1] +
                rowSum;
        }
    }
    return true;
}

int64_t fullCoverUpperBound(const ChunkWeightPrefix& prefix, int cx0, int cx1, int cz0, int cz1)
{
    return 256 * prefix.sum(cx0, cx1, cz0, cz1);
}

// ---------------------------------------------------------------------------
// 8 格微格权重前缀和 + 容斥并集评分
// ---------------------------------------------------------------------------

int64_t MicrocellWeightPrefix::rectScore(int minX, int maxX, int minZ, int maxZ) const noexcept
{
    if (!valid() || minX > maxX || minZ > maxZ) return 0;
    // 窗口边界都是 8 的倍数 ⇒ 除以 8 是精确的微格下标 [mx0, mx1)。
    const int mx0 = minX / 8;
    const int mx1 = (maxX + 1) / 8;
    const int mz0 = minZ / 8;
    const int mz1 = (maxZ + 1) / 8;
    const int ox = originBlockX / 8;
    const int oz = originBlockZ / 8;
    int ix0 = mx0 - ox;
    int ix1 = mx1 - ox;
    int iz0 = mz0 - oz;
    int iz1 = mz1 - oz;
    ix0 = (std::max)(ix0, 0);
    iz0 = (std::max)(iz0, 0);
    ix1 = (std::min)(ix1, microW);
    iz1 = (std::min)(iz1, microH);
    if (ix1 <= ix0 || iz1 <= iz0) return 0;
    const int stride = microW + 1;
    const auto at = [&](int x, int z) -> int64_t {
        return prefix[static_cast<size_t>(z) * static_cast<size_t>(stride) +
                      static_cast<size_t>(x)];
    };
    return at(ix1, iz1) - at(ix0, iz1) - at(ix1, iz0) + at(ix0, iz0);
}

bool buildMicrocellWeightPrefix(const GridView& grid, MicrocellWeightPrefix& out)
{
    out.clear();
    if (!grid.slime || !grid.weight || grid.w <= 0 || grid.h <= 0) return false;
    if (grid.w > std::numeric_limits<int>::max() / 2 ||
        grid.h > std::numeric_limits<int>::max() / 2)
        return false;
    out.originBlockX = grid.minCX * kChunk;
    out.originBlockZ = grid.minCZ * kChunk;
    out.microW = grid.w * 2;
    out.microH = grid.h * 2;
    const size_t stride = static_cast<size_t>(out.microW) + 1;
    out.prefix.assign((static_cast<size_t>(out.microH) + 1) * stride, 0);
    // 一个 chunk 行 = 两个 8 格微格行（内容相同：v0,v0,v1,v1,...）。
    // 逐微格行做「行前缀 + 上一行累加」的标准二维前缀和。
    std::vector<int64_t> rowPref(static_cast<size_t>(out.microW) + 1, 0);
    for (int lz = 0; lz < grid.h; ++lz) {
        const uint8_t* slimeRow = grid.slime + static_cast<size_t>(lz) * grid.w;
        const int64_t* weightRow = grid.weight + static_cast<size_t>(lz) * grid.w;
        rowPref[0] = 0;
        for (int lx = 0; lx < grid.w; ++lx) {
            int64_t v = 0;
            if (slimeRow[lx]) {
                const int64_t w = weightRow[lx];
                if (w > 0) v = w * 64; // 一个 8×8 微格 = 64 个 1×1 方块
            }
            rowPref[static_cast<size_t>(2 * lx) + 1] = rowPref[static_cast<size_t>(2 * lx)] + v;
            rowPref[static_cast<size_t>(2 * lx) + 2] = rowPref[static_cast<size_t>(2 * lx) + 1] + v;
        }
        for (int rz = 0; rz < 2; ++rz) {
            const size_t zSrc = static_cast<size_t>(2 * lz + rz);
            int64_t* dst = out.prefix.data() + (zSrc + 1) * stride;
            const int64_t* src = out.prefix.data() + zSrc * stride;
            for (int x = 0; x <= out.microW; ++x)
                dst[static_cast<size_t>(x)] = src[static_cast<size_t>(x)] + rowPref[static_cast<size_t>(x)];
        }
    }
    return true;
}

int64_t unionScoreInclusionExclusion(const MicrocellWeightPrefix& prefix, const int* minXs,
                                     const int* maxXs, const int* minZs, const int* maxZs,
                                     int count)
{
    if (!prefix.valid() || count <= 0 || count > kMaxInclusionExclusionWindows) return 0;
    if (!minXs || !maxXs || !minZs || !maxZs) return 0;
    struct Rect {
        int x0, x1, z0, z1;
    };
    static constexpr unsigned kMaxMasks = 1u << kMaxInclusionExclusionWindows;
    Rect rects[kMaxMasks];
    const unsigned total = 1u << count;
    int64_t score = 0;
    for (unsigned mask = 1; mask < total; ++mask) {
        const int i = std::countr_zero(mask);
        const unsigned rest = mask & (mask - 1);
        Rect r;
        if (rest == 0) {
            r.x0 = minXs[i];
            r.x1 = maxXs[i];
            r.z0 = minZs[i];
            r.z1 = maxZs[i];
        } else {
            const Rect& pr = rects[rest];
            if (pr.x0 > pr.x1 || pr.z0 > pr.z1) {
                // 父交集为空 ⇒ 本交集必为空，直接记录空矩形（后续超集同样跳过）。
                rects[mask] = Rect{ 1, 0, 1, 0 };
                continue;
            }
            r.x0 = (std::max)(pr.x0, minXs[i]);
            r.x1 = (std::min)(pr.x1, maxXs[i]);
            r.z0 = (std::max)(pr.z0, minZs[i]);
            r.z1 = (std::min)(pr.z1, maxZs[i]);
        }
        rects[mask] = r;
        if (r.x0 > r.x1 || r.z0 > r.z1) continue;
        const int64_t s = prefix.rectScore(r.x0, r.x1, r.z0, r.z1);
        if (std::popcount(mask) & 1)
            score += s;
        else
            score -= s;
    }
    return score;
}

} // namespace multifarm
} // namespace slime
