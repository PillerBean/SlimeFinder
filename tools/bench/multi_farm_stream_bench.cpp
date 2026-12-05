// v3.15.2（brute-stream 研究探针）：全图流式精确档真实数据计时 / 全图投影。
//
// 用法（手工编译，见 tools/bench/build_multi_farm_stream_bench.cmd）：
//   multi_farm_stream_bench <searchHalf> <scatterHalf> <K> <threads> <seed>
//                           [tileLattice=256] [--prune=0/1] [--prod] [--synthetic] [--repeat=N]
//
// 输出：
//   [STREAM] 端到端：elapsed_ms / positions / positions_per_sec / us_per_position（CPU 合计）
//   [STREAM] 阶段分解：materialize/frame/rank/micro/candidate/exchange/merge（CPU 微秒 / 位置）
//   [STREAM] 剪枝率、tile 内存、有效并行度（sum CPU / wall）
//   [STREAM] 全图投影：位置数 5.62e13、按实测吞吐的墙钟年数（12 线程）
//   [PROD]   可选：同范围生产精确档得分 / 耗时 / 剪枝统计（小范围对拍用）
//
// 真实数据与 tools/bench/multi_farm_brute_bench.cpp 同源：SlimeEngine::isSlimeChunkJava +
// BiomeMap::biomeAtY(y=-63) + spawnWeight(Java)。--synthetic 用确定性哈希源（只测吞吐，
// 不代表真实地图剪枝率）。

#include "core/BiomeMap.h"
#include "core/MultiFarmPlanner.h"
#include "core/MultiFarmStream.h"
#include "core/SlimeEngine.h"
#include "core/SpawnWeights.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

using namespace slime;
using namespace slime::multifarm;

namespace {

int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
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

// Java 全图精确档位置数：searchHalf=30,000,000、scatterHalf=512 ⇒ N=(H-s)/8。
double fullMapPositionCount(int searchHalf, int scatterHalf)
{
    const double n = static_cast<double>(searchHalf - scatterHalf) / 8.0;
    return 1.0 + 4.0 * n * (n + 1.0);
}

constexpr double kSecondsPerYear = 365.25 * 24.0 * 3600.0;

} // namespace

int main(int argc, char** argv)
{
    const int searchHalf = argc > 1 ? std::atoi(argv[1]) : 2048;
    const int scatterHalf = argc > 2 ? std::atoi(argv[2]) : 512;
    const int portalCount = argc > 3 ? std::atoi(argv[3]) : 4;
    const int threads = argc > 4 ? std::atoi(argv[4]) : 12;
    const int64_t seed = argc > 5 ? std::strtoll(argv[5], nullptr, 10) : 0;
    int tileLattice = argc > 6 && argv[6][0] != '-' ? std::atoi(argv[6]) : 256;
    int prune = 1;
    bool runProd = false;
    bool synthetic = false;
    int repeat = 1;
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (std::strncmp(a, "--prune=", 8) == 0) prune = std::atoi(a + 8);
        else if (std::strcmp(a, "--prod") == 0) runProd = true;
        else if (std::strcmp(a, "--synthetic") == 0) synthetic = true;
        else if (std::strncmp(a, "--repeat=", 9) == 0) repeat = (std::max)(1, std::atoi(a + 9));
        else if (std::strncmp(a, "--tile=", 7) == 0) tileLattice = std::atoi(a + 7);
    }

    std::shared_ptr<BiomeMap> biome;
    StreamChunkSource src;
    bool sharedBiome = false;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--shared-biome") == 0) sharedBiome = true;
    if (synthetic) {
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
            return kWeights[(h >> 17) % 5];
        };
    } else if (sharedBiome) {
        // 生产 GUI 的回调形态：所有线程共用一个 BiomeMap 实例（内部互斥锁保护生成器）。
        biome = std::make_shared<BiomeMap>();
        if (!biome->init(defaultJavaVersionId(), seed)) {
            std::fprintf(stderr, "[STREAM] biome init failed\n");
            return 2;
        }
        const int lowestY = -63;
        src.isSlime = [seed](int cx, int cz) {
            return SlimeEngine::isSlimeChunkJava(seed, cx, cz);
        };
        src.chunkWeight = [biome, lowestY](int cx, int cz) -> double {
            const int bx = cx * 16 + 8;
            const int bz = cz * 16 + 8;
            const int biomeId = biome->biomeAtY(bx, lowestY, bz, 1);
            if (biomeId < 0) return 0.0;
            return spawnWeight(biomeId, Platform::Java);
        };
    } else {
        // 流式必需：每个工作线程私有 BiomeMap 实例（生成器状态不共享，避免全局互斥串行化）。
        const int lowestY = -63;
        src.isSlime = [seed](int cx, int cz) {
            return SlimeEngine::isSlimeChunkJava(seed, cx, cz);
        };
        src.chunkWeight = [seed, lowestY](int cx, int cz) -> double {
            static thread_local std::unique_ptr<BiomeMap> tlBiome;
            if (!tlBiome) {
                tlBiome = std::make_unique<BiomeMap>();
                tlBiome->init(defaultJavaVersionId(), seed);
            }
            const int bx = cx * 16 + 8;
            const int bz = cz * 16 + 8;
            const int biomeId = tlBiome->biomeAtY(bx, lowestY, bz, 1);
            if (biomeId < 0) return 0.0;
            return spawnWeight(biomeId, Platform::Java);
        };
    }

    StreamOptions so;
    so.centerX = 0;
    so.centerZ = 0;
    so.searchHalf = searchHalf;
    so.scatterHalf = scatterHalf;
    so.portalCount = portalCount;
    so.tileLattice = tileLattice;
    so.threads = threads;
    so.prune = prune != 0;

    if (runProd) {
        MultiFarmOptions o;
        o.version = Version::Java;
        o.seed = seed;
        o.centerX = 0;
        o.centerZ = 0;
        o.searchHalf = searchHalf;
        o.scatterHalf = scatterHalf;
        o.portalCount = portalCount;
        o.mode = MultiFarmSearchMode::Exhaustive;
        o.threads = threads;
        o.timeBudgetMs = 0;
        o.gpu = nullptr;
        o.isSlimeChunk = src.isSlime;
        o.chunkWeight = src.chunkWeight;
        const int64_t t0 = nowMs();
        MultiFarmResult pr = planMultiFarm(o);
        const int64_t ms = nowMs() - t0;
        if (pr.ok) {
            std::fprintf(stderr,
                         "[PROD] elapsed_ms=%lld score=%lld complete=%d best=%zu pruned=%lld "
                         "gpu=%d\n",
                         static_cast<long long>(ms),
                         static_cast<long long>(pr.best.front().scoreScaled), pr.complete ? 1 : 0,
                         pr.best.size(), static_cast<long long>(pr.prunedPositions),
                         pr.gpuScoreUsed ? 1 : 0);
        } else {
            std::fprintf(stderr, "[PROD] FAIL error=%s\n", pr.error.c_str());
        }
    }

    double bestWallPerPos = 0.0;
    double bestCpuPerPos = 0.0;
    StreamResult lastOk;
    for (int rep = 0; rep < repeat; ++rep) {
        const int64_t t0 = nowMs();
        StreamResult r = planMultiFarmStream(so, src);
        const int64_t wallMs = nowMs() - t0;
        if (!r.ok) {
            std::fprintf(stderr, "[STREAM] FAIL error=%s\n", r.error.c_str());
            return 1;
        }
        const StreamStats& st = r.stats;
        const double pos = static_cast<double>(st.positions);
        const double cpuUs = static_cast<double>(st.materializeUs + st.frameUs + st.rankUs +
                                                 st.microUs + st.candidateUs + st.exchangeUs +
                                                 st.mergeUs);
        const double wallUs = static_cast<double>(std::max<int64_t>(1, wallMs)) * 1000.0;
        const double wallPerPos = wallUs / pos;
        const double cpuPerPos = cpuUs / pos;
        const double effectiveParallel = cpuUs / wallUs;
        std::fprintf(stderr,
                     "[STREAM] H=%d s=%d K=%d threads=%d tile=%d prune=%d seed=%lld wall_ms=%lld "
                     "positions=%lld score=%lld complete=%d best=%zu\n",
                     searchHalf, scatterHalf, portalCount, threads, tileLattice, prune,
                     static_cast<long long>(seed), static_cast<long long>(wallMs),
                     static_cast<long long>(st.positions),
                     static_cast<long long>(r.best.front().scoreScaled), r.complete ? 1 : 0,
                     r.best.size());
        std::fprintf(stderr,
                     "[STREAM] pos_per_sec=%.0f us_per_pos_wall=%.3f us_per_pos_cpu=%.3f "
                     "effective_parallel=%.2f evaluated=%lld pruned=%lld prune_rate=%.2f%% "
                     "invalid=%lld tiles=%lld bands=%lld scans_per_eval=%.1f "
                     "ns_per_scan=%.2f preprune=%lld postprune=%lld max_scans=%lld\n",
                     pos / (wallUs / 1e6), wallPerPos, cpuPerPos, effectiveParallel,
                     static_cast<long long>(st.evaluated), static_cast<long long>(st.pruned),
                     100.0 * static_cast<double>(st.pruned) / (pos > 0 ? pos : 1.0),
                     static_cast<long long>(st.invalid), static_cast<long long>(st.tiles),
                     static_cast<long long>(st.bands),
                     st.evaluated > 0 ? static_cast<double>(st.scanned) / st.evaluated : 0.0,
                     st.scanned > 0
                         ? static_cast<double>(st.candidateUs) * 1000.0 /
                               static_cast<double>(st.scanned)
                         : 0.0,
                     static_cast<long long>(st.pruned - st.prunedAfterCandidates),
                     static_cast<long long>(st.prunedAfterCandidates),
                     static_cast<long long>(st.maxScanned));
        auto per = [&](int64_t us) { return static_cast<double>(us) / pos; };
        std::fprintf(stderr,
                     "[STREAM] stage_us_per_pos materialize=%.3f frame=%.3f rank=%.3f micro=%.3f "
                     "candidate=%.3f exchange=%.3f merge=%.4f\n",
                     per(st.materializeUs), per(st.frameUs), per(st.rankUs), per(st.microUs),
                     per(st.candidateUs), per(st.exchangeUs), per(st.mergeUs));
        std::fprintf(stderr, "[STREAM] tile_bytes=%lld total_tile_bytes=%lld\n",
                     static_cast<long long>(st.tileBytes),
                     static_cast<long long>(st.totalTileBytes));

        // 全图投影：直接按实测墙钟吞吐（本机 12 线程）外推，并给出 CPU 口径的上界。
        const double fullPos = fullMapPositionCount(30000000, 512);
        const double wallSecFull = fullPos * wallPerPos / 1e6;
        const double cpuSecFull = fullPos * cpuPerPos / 1e6;
        const double threads12 = 12.0;
        const double wallSecFullPerfect12 = cpuSecFull / threads12;
        std::fprintf(stderr,
                     "[STREAM] projection full_map_positions=%.4g years_at_measured=%.2f "
                     "years_cpu_perfect12=%.2f\n",
                     fullPos, wallSecFull / kSecondsPerYear, wallSecFullPerfect12 / kSecondsPerYear);
        if (bestWallPerPos == 0.0 || wallPerPos < bestWallPerPos) {
            bestWallPerPos = wallPerPos;
            bestCpuPerPos = cpuPerPos;
        }
        lastOk = std::move(r);
    }
    // 汇总（重复测量的最小值，用于消除后台干扰）。
    const double fullPos = fullMapPositionCount(30000000, 512);
    std::fprintf(stderr,
                 "[STREAM] best us_per_pos_wall=%.3f us_per_pos_cpu=%.3f "
                 "years_at_best=%.2f\n",
                 bestWallPerPos, bestCpuPerPos,
                 fullPos * bestWallPerPos / 1e6 / kSecondsPerYear);
    return 0;
}
