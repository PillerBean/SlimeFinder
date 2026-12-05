// v3.15.2（brute-stream 研究原型）：全图流式精确档实现。
// 数学/证明/实验见 docs/research/3.15.2/brute_streaming.md。
//
// 设计要点（与 MultiFarmStream.h 注释一致）：
//  - 位置空间 = 大方形内 8 格点阵 (i,j)∈[-m,m]²；每个瓦片物化自己那块 chunk 数据 +
//    窗口得分表 + z 行块排名 + 微格前缀 + chunk 权重前缀（内存只与瓦片大小有关）。
//  - 每位置候选池 = 对与矩形相交的 z 行块做 k 路归并（块内按 betterSingle 全序排序），
//    过滤到本位置小方形矩形；结果集合/顺序与逐点 top-poolN 逐位相同（全序与位置无关）。
//  - 局部交换、上界剪枝、同分方案接受规则与 MultiFarmPlanner.cpp 的生产精确路径一致。
//  - 并行：行带（band）内多线程、band 与瓦片都按离搜索中心由近到远的固定序处理/归并，
//    切分/归并顺序与线程调度无关 ⇒ 最优分 + ≤20 同分方案集合是确定性结果。
//    瓦片完成后立即原子抬高剪枝下界（只做严格不等式跳过，证明不受影响）。

#include "core/MultiFarmStream.h"

#include "core/MultiFarmPrune.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace slime {
namespace multifarm {
namespace {

constexpr int kWindowHalf = 128;
constexpr int kChunk = 16;
constexpr int64_t kWeightScale = 1000000000LL;
constexpr int kMaxTiePlans = 20;
constexpr int kMaxCandidates = 20000; // 生产路径的「候选过多距离预筛」阈值（原型不支持）
constexpr int kMaxThreads = 64;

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

int64_t nowUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// 位置/候选几何：全部与生产路径同构（候选点阵 = ceil/floor 小方形边界；窗口按 8 格点阵）。
struct Geometry {
    int centerX = 0;
    int centerZ = 0;
    int searchHalf = 0;
    int scatterHalf = 0;
    int portalCount = 0;
    int m = 0;        // 位置点阵半径（|i|<=m）
    int nxOffMin = 0; // 候选窗口中心相对位置 i 的偏移
    int nxOffMax = 0;
    int nzOffMin = 0;
    int nzOffMax = 0;
    int candPerDimX = 0;
    int candPerDimZ = 0;
    int64_t totalCandidates = 0;
    int64_t totalPositions = 0;

    int positionCount() const { return 2 * m + 1; }
    int smallMinX(int i) const { return centerX + 8 * i - scatterHalf; }
    int smallMinZ(int j) const { return centerZ + 8 * j - scatterHalf; }
    int smallMaxX(int i) const { return centerX + 8 * i + scatterHalf; }
    int smallMaxZ(int j) const { return centerZ + 8 * j + scatterHalf; }
};

bool buildGeometry(const StreamOptions& o, Geometry& g, std::string& err)
{
    if (o.searchHalf <= 0 || o.scatterHalf <= 0 || o.scatterHalf > o.searchHalf) {
        err = "invalid square sizes";
        return false;
    }
    if (o.portalCount < 1 || o.portalCount > kMaxInclusionExclusionWindows) {
        err = "stream prototype supports portalCount 1..8";
        return false;
    }
    g.centerX = o.centerX;
    g.centerZ = o.centerZ;
    g.searchHalf = o.searchHalf;
    g.scatterHalf = o.scatterHalf;
    g.portalCount = o.portalCount;
    g.m = (o.searchHalf - o.scatterHalf) / 8;
    if (g.m < 0) {
        err = "small square cannot fit in big square";
        return false;
    }
    g.nxOffMin = ceilDiv(o.centerX - o.scatterHalf, 8);
    g.nxOffMax = floorDiv(o.centerX + o.scatterHalf, 8);
    g.nzOffMin = ceilDiv(o.centerZ - o.scatterHalf, 8);
    g.nzOffMax = floorDiv(o.centerZ + o.scatterHalf, 8);
    g.candPerDimX = g.nxOffMax - g.nxOffMin + 1;
    g.candPerDimZ = g.nzOffMax - g.nzOffMin + 1;
    if (g.candPerDimX <= 0 || g.candPerDimZ <= 0) {
        err = "empty candidate range";
        return false;
    }
    g.totalCandidates = static_cast<int64_t>(g.candPerDimX) * g.candPerDimZ;
    g.totalPositions = static_cast<int64_t>(g.positionCount()) * g.positionCount();
    if (g.totalCandidates < g.portalCount) {
        err = "no feasible plan";
        return false;
    }
    if (g.totalCandidates > kMaxCandidates) {
        err = "stream prototype requires candidate count <= 20000 (use smaller scatterHalf)";
        return false;
    }
    return true;
}

struct Candidate {
    int nx = 0;
    int nz = 0;
    int64_t score = 0;
};

// 排名条目直接带窗口坐标（避免查询期整数除法/取模）。
struct RankedEntry {
    int32_t nx = 0;
    int32_t nz = 0;
    int64_t score = 0;
};

struct Picks {
    int count = 0;
    int nx[kMaxInclusionExclusionWindows] = { 0 };
    int nz[kMaxInclusionExclusionWindows] = { 0 };
};

struct TieEntry {
    int32_t smallMinX = 0;
    int32_t smallMinZ = 0;
    Picks picks;
};

// 一个瓦片的缓冲：chunk 数据 + 各类前缀/排名 + 每线程候选/交换暂存。
struct TileBuffer {
    int minCX = 0;
    int minCZ = 0;
    int cw = 0;
    int ch = 0;
    int nxMin = 0;
    int nxMax = -1;
    int nzMin = 0;
    int nzMax = -1;
    std::vector<uint8_t> slime;
    std::vector<int64_t> weight;
    WindowScoreFrame frame;
    // 全局排名的 z 行块分层索引：每 kRankBlockRows 个窗口行为一块，块内按
    // (score desc, nz asc, nx asc) 排序；位置候选 = 块间 k 路归并 + 矩形过滤。
    static constexpr int kRankBlockRows = 16;
    std::vector<RankedEntry> blockRank; // 各块首尾相接
    std::vector<int32_t> blockOffsets;  // numBlocks+1
    std::vector<int32_t> blockCursor;   // 每块当前归并游标
    std::vector<int32_t> heapBlocks;    // 归并堆（块号）
    int firstBlockNz = 0;
    int numBlocks = 0;
    MicrocellWeightPrefix micro;
    ChunkWeightPrefix chunkPrefix;
    std::vector<RankedWindow> cands;
    std::vector<int> selection;
    std::vector<int> trial;
    std::vector<char> inSelection;
    int64_t bytes = 0;
};

struct StreamStatsLocal {
    int64_t positions = 0;
    int64_t evaluated = 0;
    int64_t pruned = 0;
    int64_t invalid = 0;
    int64_t prunedAfterCandidates = 0;
    int64_t scanned = 0;
    int64_t maxScanned = 0;
    int64_t tiles = 0;
    int64_t materializeUs = 0;
    int64_t frameUs = 0;
    int64_t rankUs = 0;
    int64_t microUs = 0;
    int64_t candidateUs = 0;
    int64_t exchangeUs = 0;
};

struct TileResult {
    bool valid = false;
    int64_t bestScore = std::numeric_limits<int64_t>::min();
    std::vector<TieEntry> ties; // ties[0].score == bestScore；同分方案按 (j,i) 序
};

void noteTie(TileResult& tr, int64_t score, const TieEntry& e)
{
    if (!tr.valid || score > tr.bestScore) {
        tr.valid = true;
        tr.bestScore = score;
        tr.ties.clear();
        tr.ties.push_back(e);
        return;
    }
    if (score != tr.bestScore) return;
    if (tr.ties.size() >= static_cast<size_t>(kMaxTiePlans)) return;
    const Picks& a = e.picks;
    for (const TieEntry& kept : tr.ties) {
        if (kept.picks.count != a.count) continue;
        bool same = true;
        for (int k = 0; k < a.count; ++k) {
            if (kept.picks.nx[k] != a.nx[k] || kept.picks.nz[k] != a.nz[k]) {
                same = false;
                break;
            }
        }
        if (same) return;
    }
    tr.ties.push_back(e);
}

// 物化一段 chunk 区域的 slime/weight（真实回调）。
// 若 source.weightGrid 提供批量回填，则权重走批量路径（逐格数值必须与 chunkWeight 完全相同）；
// slime 仍是 O(1) 哈希，保持逐 chunk 回调。
void materializeGrid(const StreamChunkSource& src, int minCX, int minCZ, int cw, int ch,
                     std::vector<uint8_t>& slime, std::vector<int64_t>& weight)
{
    slime.resize(static_cast<size_t>(cw) * static_cast<size_t>(ch));
    weight.resize(static_cast<size_t>(cw) * static_cast<size_t>(ch));
    std::vector<double> wgrid;
    const bool batchWeight =
        src.weightGrid && src.weightGrid(minCX, minCZ, cw, ch, wgrid) &&
        wgrid.size() == static_cast<size_t>(cw) * static_cast<size_t>(ch);
    for (int lz = 0; lz < ch; ++lz) {
        const int cz = minCZ + lz;
        for (int lx = 0; lx < cw; ++lx) {
            const int cx = minCX + lx;
            const size_t at =
                static_cast<size_t>(lz) * static_cast<size_t>(cw) + static_cast<size_t>(lx);
            slime[at] = src.isSlime(cx, cz) ? 1 : 0;
            double w = batchWeight ? wgrid[at] : src.chunkWeight(cx, cz);
            if (!(w > 0.0) || !std::isfinite(w)) w = 0.0;
            weight[at] = static_cast<int64_t>(std::llround(w * static_cast<double>(kWeightScale)));
        }
    }
}

int64_t estimateTileBytes(int cw, int ch, int nxCount, int nzCount)
{
    const int64_t windowCount = static_cast<int64_t>(nxCount) * static_cast<int64_t>(nzCount);
    const int64_t rankBytes = windowCount * static_cast<int64_t>(sizeof(RankedEntry));
    return static_cast<int64_t>(cw) * ch *
               static_cast<int64_t>(sizeof(uint8_t) + sizeof(int64_t)) +
           windowCount * static_cast<int64_t>(sizeof(int64_t)) + rankBytes +
           (2LL * cw + 1) * (2LL * ch + 1) * static_cast<int64_t>(sizeof(int64_t)) +
           (static_cast<int64_t>(cw) + 1) * (ch + 1) * static_cast<int64_t>(sizeof(int64_t));
}

// 瓦片几何：位置 [i0,i0+iCount) × [j0,j0+jCount)。
struct TileRange {
    int i0 = 0;
    int iCount = 0;
    int j0 = 0;
    int jCount = 0;
};

struct TileShape {
    int nxMin = 0, nxMax = 0, nzMin = 0, nzMax = 0;
    int gridMinCX = 0, gridMinCZ = 0, gridW = 0, gridH = 0;
};

TileShape tileShape(const Geometry& g, const TileRange& t)
{
    TileShape s;
    s.nxMin = t.i0 + g.nxOffMin;
    s.nxMax = t.i0 + t.iCount - 1 + g.nxOffMax;
    s.nzMin = t.j0 + g.nzOffMin;
    s.nzMax = t.j0 + t.jCount - 1 + g.nzOffMax;
    const int blockMinX = 8 * s.nxMin - kWindowHalf;
    const int blockMaxX = 8 * s.nxMax + kWindowHalf - 1;
    const int blockMinZ = 8 * s.nzMin - kWindowHalf;
    const int blockMaxZ = 8 * s.nzMax + kWindowHalf - 1;
    s.gridMinCX = floorDiv(blockMinX, kChunk);
    s.gridMinCZ = floorDiv(blockMinZ, kChunk);
    s.gridW = floorDiv(blockMaxX, kChunk) - s.gridMinCX + 1;
    s.gridH = floorDiv(blockMaxZ, kChunk) - s.gridMinCZ + 1;
    return s;
}

bool buildTile(const Geometry& g, const TileRange& t, const StreamChunkSource& src,
               int64_t budgetBytes, TileBuffer& buf, StreamStatsLocal& st, std::string& err)
{
    const TileShape sh = tileShape(g, t);
    const int nxCount = sh.nxMax - sh.nxMin + 1;
    const int nzCount = sh.nzMax - sh.nzMin + 1;
    const int64_t bytes = estimateTileBytes(sh.gridW, sh.gridH, nxCount, nzCount);
    buf.bytes = bytes;
    if (budgetBytes > 0 && bytes > budgetBytes) {
        err = "stream tile exceeds memory budget (reduce tileLattice)";
        return false;
    }
    int64_t t0 = nowUs();
    materializeGrid(src, sh.gridMinCX, sh.gridMinCZ, sh.gridW, sh.gridH, buf.slime, buf.weight);
    st.materializeUs += nowUs() - t0;

    buf.minCX = sh.gridMinCX;
    buf.minCZ = sh.gridMinCZ;
    buf.cw = sh.gridW;
    buf.ch = sh.gridH;
    buf.nxMin = sh.nxMin;
    buf.nxMax = sh.nxMax;
    buf.nzMin = sh.nzMin;
    buf.nzMax = sh.nzMax;

    GridView gv;
    gv.minCX = sh.gridMinCX;
    gv.minCZ = sh.gridMinCZ;
    gv.w = sh.gridW;
    gv.h = sh.gridH;
    gv.slime = buf.slime.data();
    gv.weight = buf.weight.data();

    t0 = nowUs();
    if (!buildWindowScoreFrame(gv, sh.nxMin, sh.nxMax, sh.nzMin, sh.nzMax, 0, buf.frame)) {
        err = "window score frame build failed";
        return false;
    }
    st.frameUs += nowUs() - t0;

    t0 = nowUs();
    {
        auto betterEntry = [](const RankedEntry& a, const RankedEntry& b) {
            if (a.score != b.score) return a.score > b.score;
            if (a.nz != b.nz) return a.nz < b.nz;
            return a.nx < b.nx;
        };
        buf.firstBlockNz = sh.nzMin;
        buf.numBlocks = (nzCount + TileBuffer::kRankBlockRows - 1) / TileBuffer::kRankBlockRows;
        buf.blockOffsets.assign(static_cast<size_t>(buf.numBlocks) + 1, 0);
        buf.blockRank.clear();
        buf.blockRank.reserve(static_cast<size_t>(nxCount) * nzCount);
        for (int b = 0; b < buf.numBlocks; ++b) {
            buf.blockOffsets[static_cast<size_t>(b)] =
                static_cast<int32_t>(buf.blockRank.size());
            const int iz0 = b * TileBuffer::kRankBlockRows;
            const int iz1 = (std::min)(iz0 + TileBuffer::kRankBlockRows, nzCount);
            const size_t begin = buf.blockRank.size();
            for (int iz = iz0; iz < iz1; ++iz) {
                const int nz = sh.nzMin + iz;
                const int64_t* row = buf.frame.scores.data() +
                                     static_cast<size_t>(iz) * static_cast<size_t>(nxCount);
                for (int ix = 0; ix < nxCount; ++ix) {
                    RankedEntry e;
                    e.nx = static_cast<int32_t>(sh.nxMin + ix);
                    e.nz = static_cast<int32_t>(nz);
                    e.score = row[ix];
                    buf.blockRank.push_back(e);
                }
            }
            std::sort(buf.blockRank.begin() + static_cast<std::ptrdiff_t>(begin),
                      buf.blockRank.end(), betterEntry);
        }
        buf.blockOffsets[static_cast<size_t>(buf.numBlocks)] =
            static_cast<int32_t>(buf.blockRank.size());
    }
    st.rankUs += nowUs() - t0;

    t0 = nowUs();
    if (!buildMicrocellWeightPrefix(gv, buf.micro)) {
        err = "microcell prefix build failed";
        return false;
    }
    st.microUs += nowUs() - t0;

    if (!buildChunkWeightPrefix(gv, buf.chunkPrefix)) {
        err = "chunk weight prefix build failed";
        return false;
    }
    return true;
}

int64_t scoreSelectionIe(const MicrocellWeightPrefix& micro,
                         const std::vector<RankedWindow>& cands, const std::vector<int>& idx,
                         int count)
{
    int minXs[kMaxInclusionExclusionWindows];
    int maxXs[kMaxInclusionExclusionWindows];
    int minZs[kMaxInclusionExclusionWindows];
    int maxZs[kMaxInclusionExclusionWindows];
    for (int k = 0; k < count; ++k) {
        const RankedWindow& c = cands[static_cast<size_t>(idx[static_cast<size_t>(k)])];
        const int cx = c.nx * 8;
        const int cz = c.nz * 8;
        minXs[k] = cx - kWindowHalf;
        maxXs[k] = cx + kWindowHalf - 1;
        minZs[k] = cz - kWindowHalf;
        maxZs[k] = cz + kWindowHalf - 1;
    }
    return unionScoreInclusionExclusion(micro, minXs, maxXs, minZs, maxZs, count);
}

struct PositionOutcome {
    enum Kind { kEvaluated, kPruned, kInvalid } kind = kInvalid;
    int64_t score = 0;
    Picks picks;
};

// 单位置评估：与 MultiFarmPlanner.cpp 生产精确路径逐步骤同构。
PositionOutcome evaluatePosition(const Geometry& g, TileBuffer& tile, int i, int j,
                                 int64_t bestSeen, bool prune, StreamStatsLocal& st)
{
    PositionOutcome out;
    ++st.positions;
    const int nx0 = i + g.nxOffMin;
    const int nx1 = i + g.nxOffMax;
    const int nz0 = j + g.nzOffMin;
    const int nz1 = j + g.nzOffMax;
    const uint32_t spanX = static_cast<uint32_t>(nx1 - nx0);

    // 满覆盖上界 U2（候选扫描前，O(1)）：并集 ⊆ 小方形外扩 128 的区域 R。
    const int rMinCX = floorDiv(g.smallMinX(i) - kWindowHalf, kChunk);
    const int rMaxCX = floorDiv(g.smallMaxX(i) + kWindowHalf - 1, kChunk);
    const int rMinCZ = floorDiv(g.smallMinZ(j) - kWindowHalf, kChunk);
    const int rMaxCZ = floorDiv(g.smallMaxZ(j) + kWindowHalf - 1, kChunk);
    const int64_t fullUb = fullCoverUpperBound(tile.chunkPrefix, rMinCX, rMaxCX, rMinCZ, rMaxCZ);
    if (prune && fullUb < bestSeen) {
        out.kind = PositionOutcome::kPruned;
        ++st.pruned;
        return out;
    }

    const int pick = (std::min)(g.portalCount, static_cast<int>(g.totalCandidates));
    const int poolN = (std::min)(static_cast<int>(g.totalCandidates),
                                 (std::max)(pick + 8, pick * 4));
    const int64_t tCand0 = nowUs();
    // 候选保留：z 行块 k 路归并 + 小方形矩形过滤。
    // 归并序严格等于 betterSingle 全序 ⇒ 候选池集合/顺序与「逐点枚举 + top-poolN」逐位相同。
    tile.cands.clear();
    size_t scanCount = 0;
    tile.blockCursor.assign(static_cast<size_t>(tile.numBlocks), 0);
    auto inRegion = [&](const RankedEntry& e) {
        return static_cast<uint32_t>(e.nx - nx0) <= spanX && e.nz >= nz0 && e.nz <= nz1;
    };
    auto advanceToValid = [&](int block, int32_t& cur) -> bool {
        const int32_t end = tile.blockOffsets[static_cast<size_t>(block) + 1];
        while (cur < end) {
            ++scanCount;
            if (inRegion(tile.blockRank[static_cast<size_t>(cur)])) return true;
            ++cur;
        }
        return false;
    };
    auto blockWorse = [&](int a, int b) {
        const RankedEntry& ea =
            tile.blockRank[static_cast<size_t>(tile.blockCursor[static_cast<size_t>(a)])];
        const RankedEntry& eb =
            tile.blockRank[static_cast<size_t>(tile.blockCursor[static_cast<size_t>(b)])];
        if (ea.score != eb.score) return ea.score < eb.score;
        if (ea.nz != eb.nz) return ea.nz > eb.nz;
        return ea.nx > eb.nx;
    };
    std::vector<int32_t>& heap = tile.heapBlocks;
    heap.clear();
    const int32_t lastNz = tile.firstBlockNz +
                           static_cast<int32_t>(tile.numBlocks) * TileBuffer::kRankBlockRows - 1;
    for (int b = 0; b < tile.numBlocks; ++b) {
        const int32_t bnz0 = tile.firstBlockNz + b * TileBuffer::kRankBlockRows;
        const int32_t bnz1 = (std::min)(bnz0 + TileBuffer::kRankBlockRows - 1, lastNz);
        if (bnz1 < nz0 || bnz0 > nz1) continue;
        int32_t cur = tile.blockOffsets[static_cast<size_t>(b)];
        if (!advanceToValid(b, cur)) continue;
        tile.blockCursor[static_cast<size_t>(b)] = cur;
        heap.push_back(b);
        std::push_heap(heap.begin(), heap.end(), blockWorse);
    }
    while (static_cast<int>(tile.cands.size()) < poolN && !heap.empty()) {
        std::pop_heap(heap.begin(), heap.end(), blockWorse);
        const int block = heap.back();
        heap.pop_back();
        const int32_t cur = tile.blockCursor[static_cast<size_t>(block)];
        const RankedEntry& e = tile.blockRank[static_cast<size_t>(cur)];
        tile.cands.push_back(RankedWindow{ e.nx, e.nz, e.score });
        int32_t next = cur + 1;
        if (advanceToValid(block, next)) {
            tile.blockCursor[static_cast<size_t>(block)] = next;
            heap.push_back(block);
            std::push_heap(heap.begin(), heap.end(), blockWorse);
        }
    }
    st.scanned += static_cast<int64_t>(scanCount);
    if (static_cast<int64_t>(scanCount) > st.maxScanned)
        st.maxScanned = static_cast<int64_t>(scanCount);
    if (static_cast<int>(tile.cands.size()) < poolN) {
        out.kind = PositionOutcome::kInvalid;
        ++st.invalid;
        st.candidateUs += nowUs() - tCand0;
        return out;
    }
    st.candidateUs += nowUs() - tCand0;

    // top-pick 单窗口和上界 U1 与 U2 取 min；严格小于当前最优才剪。
    if (prune) {
        int64_t ub = 0;
        for (int k = 0; k < pick; ++k) ub += tile.cands[static_cast<size_t>(k)].score;
        if (fullUb < ub) ub = fullUb;
        if (ub < bestSeen) {
            out.kind = PositionOutcome::kPruned;
            ++st.pruned;
            ++st.prunedAfterCandidates;
            return out;
        }
    }

    const int64_t tScore0 = nowUs();
    std::vector<int>& selection = tile.selection;
    std::vector<int>& trial = tile.trial;
    std::vector<char>& inSelection = tile.inSelection;
    selection.resize(static_cast<size_t>(pick));
    inSelection.assign(tile.cands.size(), 0);
    for (int k = 0; k < pick; ++k) {
        selection[static_cast<size_t>(k)] = k;
        inSelection[static_cast<size_t>(k)] = 1;
    }
    int64_t bestLocal = scoreSelectionIe(tile.micro, tile.cands, selection, pick);
    for (int pass = 0; pass < 2; ++pass) {
        bool improved = false;
        for (int si = 0; si < pick && !improved; ++si) {
            for (int ci = 0; ci < poolN; ++ci) {
                if (inSelection[static_cast<size_t>(ci)]) continue;
                trial = selection;
                trial[static_cast<size_t>(si)] = ci;
                const int64_t v = scoreSelectionIe(tile.micro, tile.cands, trial, pick);
                if (v > bestLocal) {
                    inSelection[static_cast<size_t>(selection[static_cast<size_t>(si)])] = 0;
                    inSelection[static_cast<size_t>(ci)] = 1;
                    selection.swap(trial);
                    bestLocal = v;
                    improved = true;
                    break;
                }
            }
        }
        if (!improved) break;
    }
    st.exchangeUs += nowUs() - tScore0;

    out.kind = PositionOutcome::kEvaluated;
    out.score = bestLocal;
    out.picks.count = pick;
    for (int k = 0; k < pick; ++k) {
        const RankedWindow& c =
            tile.cands[static_cast<size_t>(selection[static_cast<size_t>(k)])];
        out.picks.nx[k] = c.nx;
        out.picks.nz[k] = c.nz;
    }
    ++st.evaluated;
    return out;
}

// 评估一个瓦片内所有位置，输出瓦片局部最优 + 同分方案（按 (j,i) 固定序）。
void evaluateTile(const Geometry& g, const TileRange& t, TileBuffer& tile, int64_t bestSeen,
                  bool prune, StreamStatsLocal& st, TileResult& out)
{
    out.valid = false;
    out.bestScore = std::numeric_limits<int64_t>::min();
    out.ties.clear();
    for (int j = t.j0; j < t.j0 + t.jCount; ++j) {
        for (int i = t.i0; i < t.i0 + t.iCount; ++i) {
            PositionOutcome po = evaluatePosition(g, tile, i, j, bestSeen, prune, st);
            if (po.kind != PositionOutcome::kEvaluated) continue;
            TieEntry e;
            e.smallMinX = g.smallMinX(i);
            e.smallMinZ = g.smallMinZ(j);
            e.picks = po.picks;
            noteTie(out, po.score, e);
        }
    }
}

// 生产语义的同分判定：只比较 portal 序列（netherX/netherZ）。
bool samePicks(const Picks& a, const StreamPlan& plan)
{
    if (static_cast<int>(plan.portals.size()) != a.count) return false;
    for (int k = 0; k < a.count; ++k) {
        if (plan.portals[static_cast<size_t>(k)].netherX != a.nx[k] ||
            plan.portals[static_cast<size_t>(k)].netherZ != a.nz[k])
            return false;
    }
    return true;
}

StreamPlan makePlan(const Geometry& g, const TieEntry& e)
{
    StreamPlan p;
    p.scoreScaled = 0; // 由调用方填
    p.smallMinX = e.smallMinX;
    p.smallMinZ = e.smallMinZ;
    p.smallMaxX = e.smallMinX + 2 * g.scatterHalf;
    p.smallMaxZ = e.smallMinZ + 2 * g.scatterHalf;
    p.portals.reserve(static_cast<size_t>(e.picks.count));
    for (int k = 0; k < e.picks.count; ++k) {
        StreamPortal port;
        port.netherX = e.picks.nx[k];
        port.netherZ = e.picks.nz[k];
        port.overX = e.picks.nx[k] * 8;
        port.overZ = e.picks.nz[k] * 8;
        p.portals.push_back(port);
    }
    return p;
}

// 中心初始解：与生产一致（候选按到搜索中心的距离升序、再 nz/nx），并集得分用微格容斥精确求。
bool buildInitialPlan(const Geometry& g, const StreamChunkSource& src, StreamPlan& plan,
                      std::string& err)
{
    const int blockMinX = 8 * g.nxOffMin - kWindowHalf;
    const int blockMaxX = 8 * g.nxOffMax + kWindowHalf - 1;
    const int blockMinZ = 8 * g.nzOffMin - kWindowHalf;
    const int blockMaxZ = 8 * g.nzOffMax + kWindowHalf - 1;
    const int minCX = floorDiv(blockMinX, kChunk);
    const int minCZ = floorDiv(blockMinZ, kChunk);
    const int cw = floorDiv(blockMaxX, kChunk) - minCX + 1;
    const int ch = floorDiv(blockMaxZ, kChunk) - minCZ + 1;
    std::vector<uint8_t> slime;
    std::vector<int64_t> weight;
    materializeGrid(src, minCX, minCZ, cw, ch, slime, weight);
    GridView gv;
    gv.minCX = minCX;
    gv.minCZ = minCZ;
    gv.w = cw;
    gv.h = ch;
    gv.slime = slime.data();
    gv.weight = weight.data();
    MicrocellWeightPrefix micro;
    if (!buildMicrocellWeightPrefix(gv, micro)) {
        err = "initial microcell prefix build failed";
        return false;
    }
    std::vector<Candidate> cands;
    cands.reserve(static_cast<size_t>(g.totalCandidates));
    for (int nz = g.nzOffMin; nz <= g.nzOffMax; ++nz) {
        for (int nx = g.nxOffMin; nx <= g.nxOffMax; ++nx) {
            Candidate c;
            c.nx = nx;
            c.nz = nz;
            cands.push_back(c);
        }
    }
    std::sort(cands.begin(), cands.end(), [&](const Candidate& a, const Candidate& b) {
        const int64_t ca = static_cast<int64_t>(a.nx * 8 - g.centerX) *
                               (a.nx * 8 - g.centerX) +
                           static_cast<int64_t>(a.nz * 8 - g.centerZ) *
                               (a.nz * 8 - g.centerZ);
        const int64_t cb = static_cast<int64_t>(b.nx * 8 - g.centerX) *
                               (b.nx * 8 - g.centerX) +
                           static_cast<int64_t>(b.nz * 8 - g.centerZ) *
                               (b.nz * 8 - g.centerZ);
        if (ca != cb) return ca < cb;
        if (a.nz != b.nz) return a.nz < b.nz;
        return a.nx < b.nx;
    });
    if (static_cast<int>(cands.size()) < g.portalCount) return false;
    Picks picks;
    picks.count = g.portalCount;
    for (int k = 0; k < g.portalCount; ++k) {
        picks.nx[k] = cands[static_cast<size_t>(k)].nx;
        picks.nz[k] = cands[static_cast<size_t>(k)].nz;
    }
    int minXs[kMaxInclusionExclusionWindows];
    int maxXs[kMaxInclusionExclusionWindows];
    int minZs[kMaxInclusionExclusionWindows];
    int maxZs[kMaxInclusionExclusionWindows];
    for (int k = 0; k < picks.count; ++k) {
        minXs[k] = picks.nx[k] * 8 - kWindowHalf;
        maxXs[k] = picks.nx[k] * 8 + kWindowHalf - 1;
        minZs[k] = picks.nz[k] * 8 - kWindowHalf;
        maxZs[k] = picks.nz[k] * 8 + kWindowHalf - 1;
    }
    const int64_t score =
        unionScoreInclusionExclusion(micro, minXs, maxXs, minZs, maxZs, picks.count);
    plan.scoreScaled = score;
    plan.smallMinX = g.smallMinX(0);
    plan.smallMinZ = g.smallMinZ(0);
    plan.smallMaxX = g.smallMaxX(0);
    plan.smallMaxZ = g.smallMaxZ(0);
    plan.portals.reserve(static_cast<size_t>(picks.count));
    for (int k = 0; k < picks.count; ++k) {
        StreamPortal port;
        port.netherX = picks.nx[k];
        port.netherZ = picks.nz[k];
        port.overX = picks.nx[k] * 8;
        port.overZ = picks.nz[k] * 8;
        plan.portals.push_back(port);
    }
    return true;
}

int resolveThreads(const StreamOptions& o)
{
    int threads = o.threads;
    if (threads <= 0) {
        threads = static_cast<int>(std::thread::hardware_concurrency());
        if (threads <= 0) threads = 1;
    }
    if (threads > kMaxThreads) threads = kMaxThreads;
    return threads;
}

} // namespace

StreamResult planMultiFarmStream(const StreamOptions& opts, const StreamChunkSource& source)
{
    StreamResult result;
    const int64_t startMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
    auto fail = [&](const std::string& why) {
        result.ok = false;
        result.error = why;
        result.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count() -
                           startMs;
        return result;
    };
    if (!source.isSlime || !source.chunkWeight) return fail("missing source callbacks");

    Geometry g;
    std::string err;
    if (!buildGeometry(opts, g, err)) return fail(err);

    const int threads = resolveThreads(opts);
    const int tileLattice = (std::max)(1, opts.tileLattice);
    const int posCount = g.positionCount();

    StreamStats stats;
    stats.threads = threads;
    stats.positions = g.totalPositions;

    std::atomic<int64_t> bestSeen{ std::numeric_limits<int64_t>::min() };
    std::vector<StreamPlan> best;
    auto noteBest = [&](int64_t score) {
        int64_t prev = bestSeen.load(std::memory_order_relaxed);
        while (score > prev &&
               !bestSeen.compare_exchange_weak(prev, score, std::memory_order_relaxed)) {
        }
    };
    auto acceptPlan = [&](int64_t score, const TieEntry& e) -> bool {
        StreamPlan plan = makePlan(g, e);
        plan.scoreScaled = score;
        if (best.empty()) {
            best.push_back(std::move(plan));
            noteBest(score);
            return true;
        }
        if (score > best.front().scoreScaled) {
            best.clear();
            best.push_back(std::move(plan));
            noteBest(score);
            return true;
        }
        if (score != best.front().scoreScaled) return false;
        if (samePicks(e.picks, plan)) return false;
        if (static_cast<int>(best.size()) >= kMaxTiePlans) return false;
        best.push_back(std::move(plan));
        return true;
    };

    // 1) 中心初始解（与生产同语义：保证任何超时/取消路径至少一个可行结果，并作为剪枝下界）。
    StreamPlan initialPlan;
    if (!buildInitialPlan(g, source, initialPlan, err)) return fail(err);
    {
        TieEntry e;
        e.smallMinX = initialPlan.smallMinX;
        e.smallMinZ = initialPlan.smallMinZ;
        e.picks.count = static_cast<int>(initialPlan.portals.size());
        for (int k = 0; k < e.picks.count; ++k) {
            e.picks.nx[k] = initialPlan.portals[static_cast<size_t>(k)].netherX;
            e.picks.nz[k] = initialPlan.portals[static_cast<size_t>(k)].netherZ;
        }
        if (!acceptPlan(initialPlan.scoreScaled, e)) return fail("initial plan rejected");
    }

    // 2) 行带（band）流式：band 内并行、band 与带内瓦片都按「离中心由近到远」的固定序处理/归并。
    const int nxTiles = (posCount + tileLattice - 1) / tileLattice;
    int bandTileRows = 1;
    if (threads > 1 && nxTiles > 0) {
        bandTileRows = (threads + nxTiles - 1) / nxTiles;
        bandTileRows = (std::max)(1, (std::min)(bandTileRows, 8));
    }
    const int bandStep = bandTileRows * tileLattice;
    const int bandCountEst = (posCount + bandStep - 1) / bandStep;
    std::vector<int> bandOrder(static_cast<size_t>(bandCountEst));
    for (int b = 0; b < bandCountEst; ++b) bandOrder[static_cast<size_t>(b)] = b;
    std::sort(bandOrder.begin(), bandOrder.end(), [&](int a, int b) {
        const int ca = std::abs(2 * a - (bandCountEst - 1));
        const int cb = std::abs(2 * b - (bandCountEst - 1));
        if (ca != cb) return ca < cb;
        return a < b;
    });
    std::vector<int> tileOrder(static_cast<size_t>(nxTiles));
    for (int t = 0; t < nxTiles; ++t) tileOrder[static_cast<size_t>(t)] = t;
    std::sort(tileOrder.begin(), tileOrder.end(), [&](int a, int b) {
        const int ca = std::abs(2 * a - (nxTiles - 1));
        const int cb = std::abs(2 * b - (nxTiles - 1));
        if (ca != cb) return ca < cb;
        return a < b;
    });

    std::vector<std::unique_ptr<TileBuffer>> tileBufs(static_cast<size_t>(threads));
    for (auto& b : tileBufs) b = std::make_unique<TileBuffer>();
    std::vector<StreamStatsLocal> localStats(static_cast<size_t>(threads));
    std::vector<TileResult> tileResults(static_cast<size_t>(nxTiles));

    std::mutex errMutex;
    int64_t tileBytes = 0;
    int64_t tileCount = 0;
    int64_t bandCount = 0;
    bool tileFailed = false;
    for (int ob = 0; ob < bandCountEst && !tileFailed; ++ob) {
        const int b = bandOrder[static_cast<size_t>(ob)];
        const int j0 = -g.m + b * bandStep;
        const int rowsToProcess = (std::min)(bandStep, posCount - b * bandStep);
        if (rowsToProcess <= 0) continue;
        std::atomic<int> nextTile{ 0 };
        const int tilesThisBand = nxTiles;
        auto worker = [&](int wid) {
            TileBuffer& buf = *tileBufs[static_cast<size_t>(wid)];
            StreamStatsLocal& st = localStats[static_cast<size_t>(wid)];
            for (;;) {
                const int oi = nextTile.fetch_add(1, std::memory_order_relaxed);
                if (oi >= tilesThisBand) break;
                const int ti = tileOrder[static_cast<size_t>(oi)];
                TileRange range;
                range.i0 = -g.m + ti * tileLattice;
                range.iCount = (std::min)(tileLattice, g.m + 1 - range.i0);
                range.j0 = j0;
                range.jCount = rowsToProcess;
                std::string tileErr;
                if (!buildTile(g, range, source, opts.memoryBudgetBytes, buf, st, tileErr)) {
                    {
                        std::lock_guard<std::mutex> lk(errMutex);
                        if (err.empty()) err = tileErr;
                    }
                    tileFailed = true;
                    nextTile.store(tilesThisBand);
                    return;
                }
                const int64_t bytes = buf.bytes;
                if (bytes > tileBytes) tileBytes = bytes;
                ++st.tiles;
                TileResult& tr = tileResults[static_cast<size_t>(ti)];
                evaluateTile(g, range, buf, bestSeen.load(std::memory_order_relaxed), opts.prune, st,
                             tr);
                // 增量抬高剪枝下界：瓦片局部最优是已实际评估出的可行方案的分（≤ 最终最优），
                // 只用于严格不等式跳过 ⇒ 不影响最优分/同分方案集合（σ==最终最优的位置不会被剪）。
                if (opts.prune && tr.valid) noteBest(tr.bestScore);
            }
        };
        if (threads <= 1) {
            worker(0);
        } else {
            std::vector<std::thread> pool;
            pool.reserve(static_cast<size_t>(threads));
            for (int w = 0; w < threads; ++w) pool.emplace_back([&, w] { worker(w); });
            for (std::thread& th : pool) th.join();
        }
        ++bandCount;
        // 主线程按固定瓦片序归并（同分集合/顺序确定性）。
        const int64_t tMerge0 = nowUs();
        for (int oi = 0; oi < tilesThisBand; ++oi) {
            const int ti = tileOrder[static_cast<size_t>(oi)];
            const TileResult& tr = tileResults[static_cast<size_t>(ti)];
            if (!tr.valid) continue;
            ++tileCount;
            for (const TieEntry& e : tr.ties) {
                if (!acceptPlan(tr.bestScore, e)) break;
            }
        }
        stats.mergeUs += nowUs() - tMerge0;
    }

    // 3) 汇总统计。
    for (const StreamStatsLocal& st : localStats) {
        stats.evaluated += st.evaluated;
        stats.pruned += st.pruned;
        stats.prunedAfterCandidates += st.prunedAfterCandidates;
        stats.invalid += st.invalid;
        stats.scanned += st.scanned;
        if (st.maxScanned > stats.maxScanned) stats.maxScanned = st.maxScanned;
        stats.tiles += st.tiles;
        stats.materializeUs += st.materializeUs;
        stats.frameUs += st.frameUs;
        stats.rankUs += st.rankUs;
        stats.microUs += st.microUs;
        stats.candidateUs += st.candidateUs;
        stats.exchangeUs += st.exchangeUs;
    }
    stats.bands = bandCount;
    stats.tileBytes = tileBytes;
    stats.totalTileBytes = tileBytes * threads;
    (void)tileCount;
    if (tileFailed) return fail(err.empty() ? "stream tile build failed" : err);

    result.ok = !best.empty();
    if (!result.ok) return fail("no feasible plan");
    result.best = std::move(best);
    result.complete = true;
    result.stats = stats;
    result.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count() -
                       startMs;
    return result;
}

} // namespace multifarm
} // namespace slime
