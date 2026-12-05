// v3.15.2（brute-stream 研究原型）：全图流式精确档与生产 Exhaustive 档的逐位等价测试。
//
// 判据（与 brute_pruning.md / brute_streaming.md 一致）：
//  - 最优分（scoreScaled）完全相等；
//  - 同分方案集合相等（双方都 < 20 个时按集合比较；超过 20 个时两者都是固定序截断，
//    流式归并顺序与生产海螺序不同，故只要求最优分相同 —— 见 docs/research/3.15.2/brute_streaming.md）；
//  - 流式原型 prune on/off、threads 1/N、tileLattice 不同取值下结果一致（确定性）。
//
// 本文件只新增原型测试，不修改/削弱任何既有精确性断言；生产路径（MultiFarmPlanner）零改动。

#include "core/BiomeMap.h"
#include "core/MultiFarmPlanner.h"
#include "core/MultiFarmStream.h"
#include "core/SlimeEngine.h"
#include "core/SpawnWeights.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace slime;
using namespace slime::multifarm;

namespace {

int g_checks = 0;
int g_fail = 0;

void check(bool ok, const std::string& what)
{
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++g_fail;
    }
}

uint64_t mixHash(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

// 确定性合成数据：史莱姆约 1/9，权重取 {0, 2, 5, 9, 13}（1e0 量级）并带空间起伏。
StreamChunkSource syntheticSource(int64_t seed)
{
    StreamChunkSource src;
    src.isSlime = [seed](int cx, int cz) {
        const uint64_t h = mixHash(static_cast<uint64_t>(cx) * 0x9e3779b97f4a7c15ULL ^
                                   static_cast<uint64_t>(cz) * 0xc2b2ae3d27d4eb4fULL ^
                                   static_cast<uint64_t>(seed));
        return (h % 9) == 0;
    };
    src.chunkWeight = [seed](int cx, int cz) {
        const uint64_t h = mixHash(static_cast<uint64_t>(cx) * 0x9e3779b97f4a7c15ULL +
                                   static_cast<uint64_t>(cz) * 0xc2b2ae3d27d4eb4fULL +
                                   static_cast<uint64_t>(seed) * 131ULL);
        static const double kWeights[5] = { 0.0, 2.0, 5.0, 9.0, 13.0 };
        const int idx = static_cast<int>((h >> 17) % 5);
        // 空间起伏：按 32 chunk 块的区域整体偏移，制造「有更优区域」而非均匀地图。
        const int region = static_cast<int>((static_cast<uint64_t>(cx >> 5) * 7 +
                                             static_cast<uint64_t>(cz >> 5) * 13) % 5);
        return kWeights[(idx + region) % 5];
    };
    return src;
}

// 真实数据源（与 tools/bench/multi_farm_brute_bench.cpp 完全同源：真实史莱姆判定 + 真实群系权重）。
struct RealData {
    std::shared_ptr<BiomeMap> biome;
    int64_t seed = 0;
    int lowestY = -63;

    bool init(int64_t s)
    {
        seed = s;
        biome = std::make_shared<BiomeMap>();
        return biome->init(defaultJavaVersionId(), seed);
    }
    StreamChunkSource source() const
    {
        StreamChunkSource src;
        src.isSlime = [s = seed](int cx, int cz) {
            return SlimeEngine::isSlimeChunkJava(s, cx, cz);
        };
        src.chunkWeight = [b = biome, y = lowestY](int cx, int cz) -> double {
            const int bx = cx * 16 + 8;
            const int bz = cz * 16 + 8;
            const int biomeId = b->biomeAtY(bx, y, bz, 1);
            if (biomeId < 0) return 0.0;
            return spawnWeight(biomeId, Platform::Java);
        };
        return src;
    }
};

struct Case {
    int centerX = 0;
    int centerZ = 0;
    int searchHalf = 128;
    int scatterHalf = 32;
    int portalCount = 2;
    int tileLattice = 64;
    int threads = 1;
    bool prune = true;
};

MultiFarmOptions prodOptions(const Case& c, const StreamChunkSource& src)
{
    MultiFarmOptions o;
    o.version = Version::Java;
    o.seed = 0;
    o.centerX = c.centerX;
    o.centerZ = c.centerZ;
    o.searchHalf = c.searchHalf;
    o.scatterHalf = c.scatterHalf;
    o.portalCount = c.portalCount;
    o.mode = MultiFarmSearchMode::Exhaustive;
    o.threads = 1; // 串行生产路径：确定性且不需要 GPU
    o.timeBudgetMs = 0;
    o.gpu = nullptr;
    o.isSlimeChunk = src.isSlime;
    o.chunkWeight = src.chunkWeight;
    return o;
}

StreamOptions streamOptions(const Case& c)
{
    StreamOptions o;
    o.centerX = c.centerX;
    o.centerZ = c.centerZ;
    o.searchHalf = c.searchHalf;
    o.scatterHalf = c.scatterHalf;
    o.portalCount = c.portalCount;
    o.tileLattice = c.tileLattice;
    o.threads = c.threads;
    o.prune = c.prune;
    o.memoryBudgetBytes = 512LL * 1024 * 1024;
    return o;
}

std::vector<std::vector<std::pair<int, int>>> tieSets(const MultiFarmResult& r)
{
    std::vector<std::vector<std::pair<int, int>>> out;
    for (const MultiFarmPlan& p : r.best) {
        std::vector<std::pair<int, int>> v;
        for (const MultiFarmPortal& port : p.portals) v.emplace_back(port.netherX, port.netherZ);
        out.push_back(std::move(v));
    }
    return out;
}

std::vector<std::vector<std::pair<int, int>>> tieSets(const StreamResult& r)
{
    std::vector<std::vector<std::pair<int, int>>> out;
    for (const StreamPlan& p : r.best) {
        std::vector<std::pair<int, int>> v;
        for (const StreamPortal& port : p.portals) v.emplace_back(port.netherX, port.netherZ);
        out.push_back(std::move(v));
    }
    return out;
}

void compareWithProduction(const Case& c, const RealData* real, const char* label)
{
    std::fprintf(stderr, "[case] %s\n", label);
    const StreamChunkSource src = real ? real->source() : syntheticSource(0x5eed);
    MultiFarmOptions po = prodOptions(c, src);
    MultiFarmResult prod = planMultiFarm(po);
    std::fprintf(stderr, "[case] %s: production done\n", label);
    StreamResult stream = planMultiFarmStream(streamOptions(c), src);
    std::fprintf(stderr, "[case] %s: stream done\n", label);
    char buf[512];
    std::snprintf(buf, sizeof(buf), "%s: production ok", label);
    check(prod.ok, buf);
    std::snprintf(buf, sizeof(buf), "%s: stream ok (err=%s)", label, stream.error.c_str());
    check(stream.ok, buf);
    if (!prod.ok || !stream.ok) return;

    std::snprintf(buf, sizeof(buf), "%s: best score production=%lld stream=%lld", label,
                  static_cast<long long>(prod.best.front().scoreScaled),
                  static_cast<long long>(stream.best.front().scoreScaled));
    check(prod.best.front().scoreScaled == stream.best.front().scoreScaled, buf);

    // 同分方案集合：双方都未触发 20 上限时要求集合完全一致（顺序可不同）。
    if (prod.best.size() < 20 && stream.best.size() < 20) {
        auto ps = tieSets(prod);
        auto ss = tieSets(stream);
        std::sort(ps.begin(), ps.end());
        std::sort(ss.begin(), ss.end());
        std::snprintf(buf, sizeof(buf), "%s: tie sets production=%zu stream=%zu", label, ps.size(),
                      ss.size());
        check(ps == ss, buf);
    }
    std::snprintf(buf, sizeof(buf), "%s: stream complete", label);
    check(stream.complete, buf);
    std::snprintf(buf, sizeof(buf), "%s: stream positions=%lld", label,
                  static_cast<long long>(stream.stats.positions));
    const int64_t expect = static_cast<int64_t>(2 * ((c.searchHalf - c.scatterHalf) / 8) + 1);
    check(stream.stats.positions == expect * expect, buf);
}

void determinismCheck(const Case& c, const RealData* real, const char* label)
{
    const StreamChunkSource src = real ? real->source() : syntheticSource(0x5eed);
    StreamResult a = planMultiFarmStream(streamOptions(c), src);
    StreamResult b = planMultiFarmStream(streamOptions(c), src);
    char buf[512];
    std::snprintf(buf, sizeof(buf), "%s: determinism ok", label);
    check(a.ok && b.ok, buf);
    if (!a.ok || !b.ok) return;
    auto as = tieSets(a);
    auto bs = tieSets(b);
    std::snprintf(buf, sizeof(buf), "%s: determinism score", label);
    check(a.best.front().scoreScaled == b.best.front().scoreScaled, buf);
    std::snprintf(buf, sizeof(buf), "%s: determinism tie set", label);
    check(as == bs, buf);
}

void pruneEquivalenceCheck(const Case& c, const RealData* real, const char* label)
{
    const StreamChunkSource src = real ? real->source() : syntheticSource(0x5eed);
    Case on = c;
    Case off = c;
    on.prune = true;
    off.prune = false;
    StreamResult a = planMultiFarmStream(streamOptions(on), src);
    StreamResult b = planMultiFarmStream(streamOptions(off), src);
    char buf[512];
    std::snprintf(buf, sizeof(buf), "%s: prune on/off both ok", label);
    check(a.ok && b.ok, buf);
    if (!a.ok || !b.ok) return;
    std::snprintf(buf, sizeof(buf), "%s: prune on/off score equal", label);
    check(a.best.front().scoreScaled == b.best.front().scoreScaled, buf);
    auto as = tieSets(a);
    auto bs = tieSets(b);
    std::sort(as.begin(), as.end());
    std::sort(bs.begin(), bs.end());
    std::snprintf(buf, sizeof(buf), "%s: prune on/off tie set equal", label);
    check(as == bs, buf);
    // 剪枝率合理性：不能超过 100%，且 evaluated+pruned(+invalid) == 位置数。
    std::snprintf(buf, sizeof(buf), "%s: prune stats consistent", label);
    check(a.stats.evaluated + a.stats.pruned + a.stats.invalid == a.stats.positions, buf);
}

void testSyntheticMatrix()
{
    const Case cases[] = {
        { 0, 0, 96, 16, 1, 64, 1, true },
        { 0, 0, 128, 32, 2, 64, 1, true },
        { 5, -3, 128, 32, 2, 64, 1, true }, // 中心不在 8 格点阵：ceil/floor 几何
        { 0, 0, 192, 32, 4, 16, 1, true }, // 瓦片不整除位置数
        { 3, 7, 256, 64, 3, 64, 4, true }, // 4 线程
        { 0, 0, 384, 128, 4, 64, 4, true }, // 较大候选/位置数
    };
    for (const Case& c : cases) {
        char label[256];
        std::snprintf(label, sizeof(label),
                      "synthetic H=%d s=%d K=%d tile=%d threads=%d center=(%d,%d)", c.searchHalf,
                      c.scatterHalf, c.portalCount, c.tileLattice, c.threads, c.centerX, c.centerZ);
        compareWithProduction(c, nullptr, label);
    }
    // tileLattice 变化（含 1 格瓦片，最极端流式边界）不应改变结果。
    for (int tile : { 1, 8, 32, 256 }) {
        Case c{ 0, 0, 192, 32, 3, tile, 4, true };
        char label[256];
        std::snprintf(label, sizeof(label), "synthetic tiling tile=%d", tile);
        compareWithProduction(c, nullptr, label);
    }
}

void testRealDataParity(RealData& real)
{
    const Case cases[] = {
        { 0, 0, 128, 32, 2, 64, 1, true },
        { 0, 0, 192, 64, 4, 64, 4, true },
        { 7, -5, 128, 32, 3, 32, 2, true },
    };
    for (const Case& c : cases) {
        char label[256];
        std::snprintf(label, sizeof(label), "real H=%d s=%d K=%d tile=%d threads=%d", c.searchHalf,
                      c.scatterHalf, c.portalCount, c.tileLattice, c.threads);
        compareWithProduction(c, &real, label);
    }
    // 3.15.0 记录的真实数据回归分：H=512 s=128 K=4 seed=0 → 25176265165696。
    Case ref{ 0, 0, 512, 128, 4, 64, 1, true };
    const StreamChunkSource src = real.source();
    MultiFarmOptions po = prodOptions(ref, src);
    MultiFarmResult prod = planMultiFarm(po);
    StreamResult stream = planMultiFarmStream(streamOptions(ref), src);
    check(prod.ok && stream.ok, "reference 25176265165696: both ok");
    if (prod.ok && stream.ok) {
        check(prod.best.front().scoreScaled == 25176265165696LL,
              "reference production H=512/s=128/K=4 score == 25176265165696");
        check(stream.best.front().scoreScaled == 25176265165696LL,
              "reference stream H=512/s=128/K=4 score == 25176265165696");
        check(prod.best.size() == stream.best.size() ||
                  (prod.best.size() >= 20 && stream.best.size() >= 20),
              "reference tie count parity");
    }
}

void testDeterminismAndPrune()
{
    const Case c{ 0, 0, 256, 64, 3, 32, 4, true };
    determinismCheck(c, nullptr, "synthetic determinism threads=4");
    Case c1 = c;
    c1.threads = 1;
    determinismCheck(c1, nullptr, "synthetic determinism threads=1");
    pruneEquivalenceCheck(c, nullptr, "synthetic prune");
    RealData real;
    if (real.init(0)) {
        pruneEquivalenceCheck({ 0, 0, 192, 32, 3, 64, 4, true }, &real, "real prune");
    }
}

void testErrors()
{
    StreamChunkSource src = syntheticSource(1);
    {
        StreamOptions o;
        o.searchHalf = 128;
        o.scatterHalf = 256; // 小方形大于大方形
        StreamResult r = planMultiFarmStream(o, src);
        check(!r.ok, "error: invalid square sizes rejected");
    }
    {
        StreamOptions o;
        o.searchHalf = 2048;
        o.scatterHalf = 640; // 候选 161² = 25921 > 20000，原型明确拒绝
        StreamResult r = planMultiFarmStream(o, src);
        check(!r.ok, "error: candidate count > 20000 rejected");
    }
    {
        StreamOptions o;
        o.portalCount = 9; // 原型局部交换只支持 K<=8（容斥上限）
        StreamResult r = planMultiFarmStream(o, src);
        check(!r.ok, "error: K>8 rejected");
    }
    {
        StreamOptions o;
        o.tileLattice = 1024;
        o.memoryBudgetBytes = 1; // 强制瓦片内存预算失败
        StreamResult r = planMultiFarmStream(o, src);
        check(!r.ok, "error: memory budget rejected");
    }
}

// v3.15.2（brute-stream）：批量权重回填路径与逐 chunk 回调路径的等价性。
void testBatchWeightPath(RealData& real)
{
    const Case c{ 0, 0, 128, 32, 2, 64, 1, true };
    const StreamChunkSource base = real.source();
    StreamChunkSource batched = base;
    batched.weightGrid = [base](int minCX, int minCZ, int w, int h,
                                std::vector<double>& out) -> bool {
        out.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        for (int z = 0; z < h; ++z)
            for (int x = 0; x < w; ++x)
                out[static_cast<size_t>(z) * static_cast<size_t>(w) + static_cast<size_t>(x)] =
                    base.chunkWeight(minCX + x, minCZ + z);
        return true;
    };
    StreamResult a = planMultiFarmStream(streamOptions(c), base);
    StreamResult b = planMultiFarmStream(streamOptions(c), batched);
    check(a.ok && b.ok, "batch weight path: both ok");
    if (!a.ok || !b.ok) return;
    check(a.best.front().scoreScaled == b.best.front().scoreScaled,
          "batch weight path: score equal");
    auto as = tieSets(a);
    auto bs = tieSets(b);
    std::sort(as.begin(), as.end());
    std::sort(bs.begin(), bs.end());
    check(as == bs, "batch weight path: tie sets equal");
}

// v3.15.2（brute-stream）：genAreaY 批量群系采样实验已撤销（原型未采用）：
// BiomeMap::genArea 的批量路径与逐点 biomeAtY(scale=1, y=-63) 在 221 个采样点中有 30 个不一致，
// 说明「批量物化」不能直接复用现有批量 API；逐 chunk 的真实权重成本（≈3.5 µs/chunk）当前
// 仍是全图流式的第一常量瓶颈，后续需要专门的批量采样原语与逐位对拍（见 brute_streaming.md）。

} // namespace

int main()
{
    std::fprintf(stderr, "[stream] synthetic parity matrix\n");
    testSyntheticMatrix();
    std::fprintf(stderr, "[stream] real-data parity\n");
    RealData real;
    if (!real.init(0)) {
        std::fprintf(stderr, "FAIL: biome init\n");
        return 1;
    }
    testRealDataParity(real);
    std::fprintf(stderr, "[stream] determinism / prune equivalence\n");
    testDeterminismAndPrune();
    std::fprintf(stderr, "[stream] batch materialization paths\n");
    testBatchWeightPath(real);
    std::fprintf(stderr, "[stream] error handling\n");
    testErrors();
    if (g_fail == 0) {
        std::fprintf(stderr, "[stream] ALL PASS (%d checks)\n", g_checks);
        return 0;
    }
    std::fprintf(stderr, "[stream] %d/%d checks FAILED\n", g_fail, g_checks);
    return 1;
}
