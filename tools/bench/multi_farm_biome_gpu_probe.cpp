// multi_farm_biome_gpu_probe.cpp - real-GPU probe for the strict-biome work:
//   * full GpuSession strict selfCheck (must include cl_khr_fp64 + biome parity)
//   * direct ChunkWeightRequest parity vs CPU BiomeMap + spawnWeight (int64 1e9)
//   * strict multi-farm exact/fast with the real GPU adapter, zero CPU
//     chunkWeight callbacks, and bit-identical results vs the CPU baseline.
//
// Requires a real GPU with cl_khr_fp64. No OpenCL -> exit 2 (env SLIME_REQUIRE_GPU=1
// turns that into a failure, same convention as the other selftests).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "core/BiomeMap.h"
#include "core/MultiFarmFastPlanner.h"
#include "core/GpuBiomeWeight.h"
#include "core/MultiFarmPlanner.h"
#include "core/SpawnWeights.h"
#include "gpu/GpuScanAdapter.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace slime;

static int g_fail = 0;

static void check(bool ok, const std::string& what)
{
    if (ok) {
        std::printf("[PASS] %s\n", what.c_str());
    } else {
        ++g_fail;
        std::printf("[FAIL] %s\n", what.c_str());
    }
}

static double nowMs()
{
    using C = std::chrono::steady_clock;
    return std::chrono::duration<double, std::milli>(C::now().time_since_epoch()).count();
}

static int versionId(const char* label)
{
    for (const auto& v : javaVersionOptions())
        if (std::strcmp(v.label, label) == 0) return v.id;
    return -1;
}

// CPU reference for a ChunkWeightRequest: BiomeMap::biomeAtY pointwise +
// spawnWeight + planner llround(1e9) quantization (same as selfCheck).
static bool cpuWeightGrid(const ChunkWeightRequest& req, std::vector<int64_t>& out, std::string* err)
{
    WorldGenOptions wg;
    wg.type = static_cast<WorldGenType>(req.worldGenType);
    wg.singleBiomeId = req.singleBiomeId;
    BiomeMap map;
    if (!map.init(req.javaVersionId, req.seed, wg)) {
        if (err) *err = "BiomeMap.init failed";
        return false;
    }
    const Platform platform = req.weightPlatform == 1 ? Platform::Bedrock : Platform::Java;
    out.assign(static_cast<size_t>(req.w) * static_cast<size_t>(req.h), 0);
    for (int iz = 0; iz < req.h; ++iz) {
        for (int ix = 0; ix < req.w; ++ix) {
            const int bx = req.originBlockX + ix * req.stepX;
            const int bz = req.originBlockZ + iz * req.stepZ;
            const int id = map.biomeAtY(bx, req.weightY, bz, req.scale);
            double w = id < 0 ? 0.0 : spawnWeight(id, platform);
            if (!(w > 0.0) || !std::isfinite(w)) w = 0.0;
            out[static_cast<size_t>(iz) * req.w + static_cast<size_t>(ix)] =
                static_cast<int64_t>(std::llround(w * 1000000000.0));
        }
    }
    return true;
}

static bool checkRequestParity(const GpuScan& gpu, const ChunkWeightRequest& req,
                               const std::string& label)
{
    std::vector<int64_t> want, got;
    std::string e;
    const bool cok = cpuWeightGrid(req, want, &e);
    const bool gok = gpu.chunkWeights(req, got, &e);
    if (!cok || !gok) {
        check(false, label + ": CPU/GPU call failed (" + e + ")");
        return false;
    }
    bool same = want.size() == got.size();
    size_t mism = 0, first = 0;
    if (same) {
        for (size_t i = 0; i < want.size(); ++i) {
            if (want[i] != got[i]) {
                if (mism == 0) first = i;
                ++mism;
            }
        }
        same = mism == 0;
    }
    if (!same) {
        check(false, label + ": int64 weight mismatch " + std::to_string(mism) + "/" +
                         std::to_string(want.size()) + " first=" + std::to_string(first) +
                         " cpu=" + (first < want.size() ? std::to_string(want[first]) : "?") +
                         " gpu=" + (first < got.size() ? std::to_string(got[first]) : "?"));
    } else {
        check(true, label + ": " + std::to_string(want.size()) + " cells bit-identical (int64 1e9)");
    }
    return same;
}

static std::string stamp()
{
    const char* e = std::getenv("SLIME_PROBE_STAMP");
    return e ? std::string(e) : std::string();
}

static bool samePlan(const MultiFarmPlan& a, const MultiFarmPlan& b)
{
    if (a.scoreScaled != b.scoreScaled || a.portals.size() != b.portals.size() ||
        a.windows.size() != b.windows.size())
        return false;
    for (size_t i = 0; i < a.portals.size(); ++i) {
        if (a.portals[i].netherX != b.portals[i].netherX ||
            a.portals[i].netherZ != b.portals[i].netherZ ||
            a.portals[i].overX != b.portals[i].overX ||
            a.portals[i].overZ != b.portals[i].overZ)
            return false;
    }
    for (size_t i = 0; i < a.windows.size(); ++i) {
        if (a.windows[i].minX != b.windows[i].minX || a.windows[i].maxX != b.windows[i].maxX ||
            a.windows[i].minZ != b.windows[i].minZ || a.windows[i].maxZ != b.windows[i].maxZ)
            return false;
    }
    return true;
}

static bool samePlanSet(const MultiFarmResult& a, const MultiFarmResult& b)
{
    if (a.best.size() != b.best.size()) return false;
    for (size_t i = 0; i < a.best.size(); ++i)
        if (!samePlan(a.best[i], b.best[i])) return false;
    return true;
}

struct Counts {
    std::atomic<int64_t> slime{0};
    std::atomic<int64_t> weight{0};
};

// Multi-farm options with the real CPU reference weight callback
// (biomeAtY(cx*16+8, -63, cz*16+8, 1) -> spawnWeight(Java)); used for the CPU
// baseline and for the counting callback in strict GPU runs (must stay 0).
static MultiFarmOptions makeBiomeOptions(int versionLabelInt, int64_t seed, int portalCount,
                                         int searchHalf, int scatterHalf, MultiFarmSearchMode mode,
                                         int64_t budgetMs, std::shared_ptr<BiomeMap> map,
                                         Counts* counts, const WorldGenOptions& wg = WorldGenOptions{})
{
    MultiFarmOptions o;
    o.version = Version::Java;
    o.seed = seed;
    o.centerX = 0;
    o.centerZ = 0;
    o.searchHalf = searchHalf;
    o.scatterHalf = scatterHalf;
    o.portalCount = portalCount;
    o.mode = mode;
    o.threads = 0;
    o.timeBudgetMs = budgetMs;
    o.javaVersionId = versionLabelInt;
    o.worldGenType = static_cast<int>(wg.type);
    o.singleBiomeId = wg.singleBiomeId;
    o.weightY = -63;
    o.isSlimeChunk = [seed, counts](int cx, int cz) {
        if (counts) counts->slime.fetch_add(1, std::memory_order_relaxed);
        return SlimeEngine::isSlimeChunkJava(seed, cx, cz);
    };
    o.chunkWeight = [map, counts](int cx, int cz) -> double {
        if (counts) counts->weight.fetch_add(1, std::memory_order_relaxed);
        const int id = map->biomeAtY(cx * 16 + 8, -63, cz * 16 + 8, 1);
        if (id < 0) return 0.0;
        return spawnWeight(id, Platform::Java);
    };
    return o;
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const bool requireGpu = std::getenv("SLIME_REQUIRE_GPU") != nullptr ||
                            (argc > 1 && std::strcmp(argv[1], "--require-gpu") == 0);

    std::printf("=== SlimeFinder strict-biome real-GPU probe %s ===\n", stamp().c_str());
    std::string err;
    auto gpu = slimegpu::createGpuScanAdapter(&err);
    if (!gpu) {
        std::printf("[SKIP] no usable real GPU: %s\n", err.c_str());
        return requireGpu ? 1 : 2;
    }
    std::printf("device: %s | available=%d isGpu=%d globalMem=%.1f GiB\n",
                gpu->deviceName().c_str(), gpu->available() ? 1 : 0,
                gpu->isGpuDevice() ? 1 : 0, static_cast<double>(gpu->globalMemBytes()) / 1073741824.0);

    // ---- 1) selfCheck (must include fp64 + biome_weights_grid parity) ---------
    {
        std::string rep, e;
        const double t0 = nowMs();
        const bool ok = gpu->selfCheck(&rep, &e);
        const double ms = nowMs() - t0;
        std::printf("selfCheck: %s in %.0f ms%s\n", ok ? "PASS" : "FAIL", ms,
                    e.empty() ? "" : (" (err=" + e + ")").c_str());
        // Print the relevant report lines (fp64 / kernels / biome parity / result).
        size_t pos = 0;
        while (pos < rep.size()) {
            const size_t nl = rep.find('\n', pos);
            const std::string line = rep.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            if (line.find("fp64") != std::string::npos || line.find("必需内核") != std::string::npos ||
                line.find("biome_weights_grid") != std::string::npos ||
                line.find("结果:") != std::string::npos)
                std::printf("  | %s\n", line.c_str());
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        check(ok, "GpuScan::selfCheck passes on a real fp64 GPU");
        check(rep.find("biome_weights_grid：") != std::string::npos,
              "selfCheck report covers biome_weights_grid parity");
        check(rep.find("cl_khr_fp64") != std::string::npos, "selfCheck report covers cl_khr_fp64");
    }

    // ---- 2) direct ChunkWeightRequest parity --------------------------------
    {
        std::printf("\n--- direct chunkWeights parity (int64 1e9) ---\n");
        auto req = [&](const char* label, int vid, int64_t seed, int wg, int single, int y, int scale,
                       int ox, int oz, int w, int h, int step, int platform) {
            ChunkWeightRequest r;
            r.javaVersionId = vid;
            r.seed = seed;
            r.worldGenType = wg;
            r.singleBiomeId = single;
            r.weightY = y;
            r.scale = scale;
            r.originBlockX = ox;
            r.originBlockZ = oz;
            r.w = w;
            r.h = h;
            r.stepX = step;
            r.stepZ = step;
            r.weightPlatform = platform;
            checkRequestParity(*gpu, r, label);
        };
        // multi-farm-shaped 1:1 voronoi grids (chunk centres), several versions
        req("1.18.2 multi-farm 64x64 chunks", versionId("1.18.2"), 42, 0, 1, -63, 1,
            -16 * 32 + 8, -16 * 32 + 8, 64, 64, 16, 0);
        req("1.21.3 multi-farm 64x64 chunks", versionId("1.21.3"), -1234567890123456LL, 0, 1, -63, 1,
            -16 * 32 + 8, -16 * 32 + 8, 64, 64, 16, 0);
        req("1.21.5 multi-farm far chunks", versionId("1.21.5"), 987654321098765LL, 0, 1, -63, 1,
            16 * 250000 + 8, -16 * 250000 + 8, 32, 32, 16, 0);
        req("26.3 multi-farm 32x32 chunks", versionId("26.3"), 42, 0, 1, -63, 1,
            16 * 4096 + 8, -16 * 4096 + 8, 32, 32, 16, 0);
        // scale 4 (ring strict / height-refiner shapes)
        req("1.21.3 scale4 Y=39 64x64", versionId("1.21.3"), 42, 0, 1, 39, 4, -2048, -2048, 64, 64, 4, 0);
        req("1.18.2 scale4 Y=-55", versionId("1.18.2"), 42, 0, 1, -55, 4, -2048, -2048, 64, 64, 4, 0);
        req("1.21.5 large scale4 Y=39", versionId("1.21.5"), 42, 1, 1, 39, 4, -512, 512, 48, 48, 4, 0);
        // single biome
        req("26.3 single_biome swamp", versionId("26.3"), 42, 2, 6, -63, 1, -504, 648, 16, 16, 16, 0);
        // Bedrock weight LUT on Java 1.18+ biome map (ring Bedrock >= 1.18 path)
        req("1.21.3 Bedrock LUT 32x32 chunks", versionId("1.21.3"), 42, 0, 1, -63, 1,
            -16 * 16 + 8, -16 * 16 + 8, 32, 32, 16, 1);
    }

    // ---- 3) strict multi-farm exact with real GPU weights -------------------
    {
        std::printf("\n--- strict multi-farm exact (real GPU weights, zero CPU weight callbacks) ---\n");
        const int v = versionId("1.18.2");
        auto map = std::make_shared<BiomeMap>();
        check(map->init(v, 42, WorldGenOptions{}), "CPU reference BiomeMap init (1.18.2 seed 42)");

        Counts cpuCounts;
        MultiFarmOptions cpu = makeBiomeOptions(v, 42, 2, 256, 64, MultiFarmSearchMode::Exhaustive, 0,
                                                map, &cpuCounts);
        const double tc0 = nowMs();
        const MultiFarmResult rc = planMultiFarm(cpu);
        const double cpuMs = nowMs() - tc0;

        Counts gpuCounts;
        MultiFarmOptions go = makeBiomeOptions(v, 42, 2, 256, 64, MultiFarmSearchMode::Exhaustive, 0,
                                               map, &gpuCounts);
        go.gpu = gpu.get();
        go.gpuRequired = true;
        const double tg0 = nowMs();
        const MultiFarmResult rg = planMultiFarm(go);
        const double gpuMs = nowMs() - tg0;

        check(rc.ok && rc.complete && !rc.best.empty(), "exact CPU baseline ok/complete");
        check(rg.ok && rg.complete && !rg.best.empty(),
              "strict GPU exact ok/complete" + (rg.ok ? std::string() : " err=" + rg.error));
        check(rg.gpuStrict && rg.gpuUsed && rg.gpuScoreUsed && rg.gpuTopKUsed,
              "strict GPU exact: bitmap+score+topK used");
        check(rg.gpuWeightUsed, "strict GPU exact: gpuWeightUsed==true");
        check(gpuCounts.weight.load() == 0,
              "strict GPU exact: zero CPU chunkWeight callbacks (count=" +
                  std::to_string(gpuCounts.weight.load()) + ")");
        check(gpuCounts.slime.load() == 0, "strict GPU exact: zero CPU isSlimeChunk callbacks");
        check(cpuCounts.weight.load() > 0, "CPU baseline actually invoked chunkWeight");
        check(samePlanSet(rc, rg), "strict GPU exact: plans bit-identical to CPU baseline");
        std::printf("  exact: CPU %.1f ms | GPU(strict) %.1f ms | weightCalls cpu=%lld gpu=%lld | "
                    "weightGridCells=%lld\n",
                    cpuMs, gpuMs, (long long)cpuCounts.weight.load(),
                    (long long)gpuCounts.weight.load(), (long long)rg.gpuWeightCells);
    }

    // ---- 4) strict multi-farm fast (global mode) with real GPU weights ------
    {
        std::printf("\n--- strict multi-farm fast/global (real GPU weights) ---\n");
        const int v = versionId("1.21.3");
        auto map = std::make_shared<BiomeMap>();
        check(map->init(v, 42, WorldGenOptions{}), "CPU reference BiomeMap init (1.21.3 seed 42)");

        Counts cpuCounts;
        MultiFarmOptions cpu = makeBiomeOptions(v, 42, 2, 512, 128, MultiFarmSearchMode::FastFullMap, 0,
                                                map, &cpuCounts);
        const double tc0 = nowMs();
        const MultiFarmResult rc = planMultiFarm(cpu);
        const double cpuMs = nowMs() - tc0;

        Counts gpuCounts;
        MultiFarmOptions go = makeBiomeOptions(v, 42, 2, 512, 128, MultiFarmSearchMode::FastFullMap, 0,
                                               map, &gpuCounts);
        go.gpu = gpu.get();
        go.gpuRequired = true;
        const double tg0 = nowMs();
        const MultiFarmResult rg = planMultiFarm(go);
        const double gpuMs = nowMs() - tg0;

        check(rc.ok && rc.complete && !rc.best.empty(), "fast CPU baseline ok/complete");
        check(rg.ok && rg.complete && !rg.best.empty(),
              "strict GPU fast ok/complete" + (rg.ok ? std::string() : " err=" + rg.error));
        std::printf("  fast flags: gpuUsed=%d gpuScoreUsed=%d gpuWeightUsed=%d gpuStrict=%d complete=%d"
                    " skipBitmap=[%s] skipScore=[%s] skipWeight=[%s]\n",
                    rg.gpuUsed ? 1 : 0, rg.gpuScoreUsed ? 1 : 0, rg.gpuWeightUsed ? 1 : 0,
                    rg.gpuStrict ? 1 : 0, rg.complete ? 1 : 0,
                    rg.gpuBitmapSkipReason.c_str(), rg.gpuScoreSkipReason.c_str(),
                    rg.gpuWeightSkipReason.c_str());
        check(rg.gpuStrict && rg.gpuUsed && rg.gpuScoreUsed, "strict GPU fast: bitmap+score used");
        check(rg.gpuWeightUsed, "strict GPU fast: gpuWeightUsed==true");
        check(rg.gpuFastEvalUsed && rg.gpuFastEvalPositions > 0,
              "strict GPU fast: fast_eval_positions (candidate pool + local swap + union) used");
        check(rg.gpuFastEvalSkipReason.empty(), "strict GPU fast: no fast-eval skip reason");
        check(gpuCounts.weight.load() == 0,
              "strict GPU fast: zero CPU chunkWeight callbacks (count=" +
                  std::to_string(gpuCounts.weight.load()) + ")");
        check(gpuCounts.slime.load() == 0, "strict GPU fast: zero CPU isSlimeChunk callbacks");
        check(cpuCounts.weight.load() > 0, "fast CPU baseline actually invoked chunkWeight");
        check(samePlanSet(rc, rg), "strict GPU fast: plans bit-identical to CPU baseline");
        std::printf("  fast: CPU %.1f ms | GPU(strict) %.1f ms | weightCalls cpu=%lld gpu=%lld | "
                    "weightGridCells=%lld | gpuFastEvalPositions=%lld gpuFastEvalUs=%lld\n",
                    cpuMs, gpuMs, (long long)cpuCounts.weight.load(),
                    (long long)gpuCounts.weight.load(), (long long)rg.gpuWeightCells,
                    (long long)rg.gpuFastEvalPositions, (long long)rg.gpuFastEvalUs);
    }

    // ---- 4b) strict fast profile config: half128 chunks / scatter64 nether / K4 ----
    // 与 GUI profile（[multi-fast-profile] half=2048 scatter=512 K=4 threads=12）同配置：
    // 记录 GPU fast-eval 接管 candidate/masks/score 后的墙钟与逐位一致性。
    {
        std::printf("\n--- strict multi-farm fast/global PROFILE config (2048/512/K4, budget 0) ---\n");
        const int v = versionId("1.21.3");
        auto map = std::make_shared<BiomeMap>();
        check(map->init(v, 42, WorldGenOptions{}), "profile: CPU reference BiomeMap init (1.21.3 seed 42)");
        Counts cpuCounts;
        MultiFarmOptions cpu = makeBiomeOptions(v, 42, 4, 2048, 512,
                                                MultiFarmSearchMode::FastFullMap, 0, map, &cpuCounts);
        cpu.threads = 12;
        const double tc0 = nowMs();
        const MultiFarmResult rc = planMultiFarm(cpu);
        const double cpuMs = nowMs() - tc0;
        Counts gpuCounts;
        MultiFarmOptions go = makeBiomeOptions(v, 42, 4, 2048, 512,
                                               MultiFarmSearchMode::FastFullMap, 0, map, &gpuCounts);
        go.threads = 12;
        go.gpu = gpu.get();
        go.gpuRequired = true;
        const double tg0 = nowMs();
        const MultiFarmResult rg = planMultiFarm(go);
        const double gpuMs = nowMs() - tg0;
        check(rc.ok && rc.complete && !rc.best.empty(), "profile: CPU baseline ok/complete");
        check(rg.ok && rg.complete && !rg.best.empty(),
              "profile: strict GPU ok/complete" + (rg.ok ? std::string() : " err=" + rg.error));
        check(rg.gpuStrict && rg.gpuUsed && rg.gpuScoreUsed && rg.gpuWeightUsed,
              "profile: GPU bitmap+score+weights used");
        check(rg.gpuFastEvalUsed && rg.gpuFastEvalPositions > 0,
              "profile: GPU fast-eval used");
        check(gpuCounts.weight.load() == 0 && gpuCounts.slime.load() == 0,
              "profile: zero CPU weight/slime callbacks");
        check(samePlanSet(rc, rg), "profile: strict GPU plan bit-identical to CPU baseline");
        std::printf("  profile: CPU %.1f ms | GPU(strict) %.1f ms | gpuFastEvalPositions=%lld "
                    "gpuFastEvalUs=%lld gpuScoreCandidates=%lld gpuBitmapCells=%lld\n",
                    cpuMs, gpuMs, (long long)rg.gpuFastEvalPositions,
                    (long long)rg.gpuFastEvalUs, (long long)rg.gpuScoreCandidates,
                    (long long)rg.gpuBitmapCells);
    }

    // ---- 5) strict exact with large biomes / single biome --------------------
    {
        std::printf("\n--- strict multi-farm exact: large biomes / single biome ---\n");
        auto runWg = [&](const char* tag, int v, const WorldGenOptions& wg) {
            auto map = std::make_shared<BiomeMap>();
            check(map->init(v, 42, wg), std::string(tag) + ": CPU BiomeMap init");
            Counts cpuCounts, gpuCounts;
            MultiFarmOptions cpu = makeBiomeOptions(v, 42, 2, 160, 40,
                                                    MultiFarmSearchMode::Exhaustive, 0, map,
                                                    &cpuCounts, wg);
            const MultiFarmResult rc = planMultiFarm(cpu);
            MultiFarmOptions go = makeBiomeOptions(v, 42, 2, 160, 40,
                                                   MultiFarmSearchMode::Exhaustive, 0, map,
                                                   &gpuCounts, wg);
            go.gpu = gpu.get();
            go.gpuRequired = true;
            const MultiFarmResult rg = planMultiFarm(go);
            check(rc.ok && rc.complete && !rc.best.empty(), std::string(tag) + ": CPU baseline ok");
            check(rg.ok && rg.complete && !rg.best.empty(),
                  std::string(tag) + ": strict GPU exact ok" +
                      (rg.ok ? std::string() : " err=" + rg.error));
            check(rg.gpuStrict && rg.gpuWeightUsed && rg.gpuWeightCells > 0,
                  std::string(tag) + ": gpuWeightUsed true");
            check(gpuCounts.weight.load() == 0 && gpuCounts.slime.load() == 0,
                  std::string(tag) + ": zero CPU weight/slime callbacks");
            check(samePlanSet(rc, rg), std::string(tag) + ": plans bit-identical to CPU baseline");
        };
        runWg("1.21.3 large_biomes", versionId("1.21.3"),
              WorldGenOptions{WorldGenType::LargeBiomes, 1});
        runWg("26.3 single_biome swamp", versionId("26.3"),
              WorldGenOptions{WorldGenType::SingleBiome, 6});
    }

    // ---- 6) strict fast/local (full-map style) with real GPU weights --------
    {
        std::printf("\n--- strict multi-farm fast/local (real GPU weights, budget 300ms) ---\n");
        const int v = versionId("1.21.3");
        auto map = std::make_shared<BiomeMap>();
        check(map->init(v, 42, WorldGenOptions{}), "CPU reference BiomeMap init (local path)");
        Counts gpuCounts;
        MultiFarmOptions go = makeBiomeOptions(v, 42, 2, 4096, 128,
                                               MultiFarmSearchMode::FastFullMap, 300, map,
                                               &gpuCounts);
        go.gpu = gpu.get();
        go.gpuRequired = true;
        const double t0 = nowMs();
        const MultiFarmResult rg = planMultiFarm(go);
        const double ms = nowMs() - t0;
        check(rg.ok && !rg.best.empty(),
              "strict GPU fast/local ok" + (rg.ok ? std::string() : " err=" + rg.error));
        check(rg.gpuStrict && rg.gpuUsed && rg.gpuWeightUsed && rg.gpuWeightCells > 0,
              "strict GPU fast/local: bitmap + GPU weights used");
        check(rg.gpuFastEvalUsed && rg.gpuFastEvalPositions > 0 &&
                  rg.gpuFastEvalSkipReason.empty(),
              "strict GPU fast/local: fast_eval_positions (per-position prefix) used");
        check(rg.gpuFastEvalPositions == rg.scoreStats.sampleCount,
              "strict GPU fast/local: all evaluated positions came from GPU fast-eval (CPU eval=0)");
        check(gpuCounts.weight.load() == 0 && gpuCounts.slime.load() == 0,
              "strict GPU fast/local: zero CPU weight/slime callbacks (weights=" +
                  std::to_string(gpuCounts.weight.load()) + ")");
        std::printf("  fast/local: %.1f ms | gpuWeightCells=%lld gpuScoreUsed=%d complete=%d | "
                    "gpuFastEvalPositions=%lld gpuFastEvalUs=%lld samples=%lld\n",
                    ms, (long long)rg.gpuWeightCells, rg.gpuScoreUsed ? 1 : 0,
                    rg.complete ? 1 : 0, (long long)rg.gpuFastEvalPositions,
                    (long long)rg.gpuFastEvalUs, (long long)rg.scoreStats.sampleCount);

        // v3.19.x（strict-fast-local-wire）：per-position 前缀模式 fast_eval_positions 与
        // CPU evaluateFastPosition 的逐位对拍（真实 GPU 内核 + 实际 RasterStorage.weight 前缀）。
        {
            Counts parityCounts;
            MultiFarmOptions po = makeBiomeOptions(v, 42, 4, 4096, 128,
                                                   MultiFarmSearchMode::FastFullMap, 300, map,
                                                   &parityCounts);
            po.gpu = gpu.get();
            po.gpuRequired = true;
            std::string perr;
            const bool par = fastGpuStrictLocalParity(po, 4, 0, &perr);
            check(par, "strict GPU fast/local: per-position fast-eval parity vs CPU" +
                           (perr.empty() ? std::string() : " (" + perr + ")"));
        }
    }

    // ---- 7) optional exact benchmark: SLIME_MF_EXACT_BENCH=searchHalf,scatterHalf,K ------
    // v3.19.y（strict-mf-local）证据：同一真实群系种子下 CPU 精确档 vs 严格 GPU 精确档。
    // 例：SLIME_MF_EXACT_BENCH=1024,256,4（+ SLIME_MULTI_PROFILE=1 看分阶段耗时）。
    {
        const char* benchEnv = std::getenv("SLIME_MF_EXACT_BENCH");
        if (benchEnv && *benchEnv) {
            int sh = 512, sc = 128, k = 4;
            if (std::sscanf(benchEnv, "%d,%d,%d", &sh, &sc, &k) != 3 || sh <= 0 || sc <= 0 ||
                k <= 0 || sc > sh) {
                check(false, "exact bench: bad SLIME_MF_EXACT_BENCH (want searchHalf,scatterHalf,K)");
            } else {
                std::printf("\n--- exact benchmark: searchHalf=%d scatterHalf=%d K=%d ---\n", sh, sc,
                            k);
                const int v = versionId("1.21.3");
                auto map = std::make_shared<BiomeMap>();
                check(map->init(v, 42, WorldGenOptions{}), "bench: CPU BiomeMap init");
                Counts cpuCounts;
                MultiFarmOptions cpu = makeBiomeOptions(v, 42, k, sh, sc,
                                                        MultiFarmSearchMode::Exhaustive, 0, map,
                                                        &cpuCounts);
                const double tc0 = nowMs();
                const MultiFarmResult rc = planMultiFarm(cpu);
                const double cpuMs = nowMs() - tc0;
                Counts gpuCounts;
                MultiFarmOptions go = makeBiomeOptions(v, 42, k, sh, sc,
                                                       MultiFarmSearchMode::Exhaustive, 0, map,
                                                       &gpuCounts);
                go.gpu = gpu.get();
                go.gpuRequired = true;
                const double tg0 = nowMs();
                const MultiFarmResult rg = planMultiFarm(go);
                const double gpuMs = nowMs() - tg0;
                check(rc.ok && rc.complete && !rc.best.empty(), "exact bench: CPU baseline ok");
                check(rg.ok && rg.complete && !rg.best.empty(),
                      "exact bench: strict GPU ok" +
                          (rg.ok ? std::string() : " err=" + rg.error));
                check(rg.gpuStrict && rg.gpuLocalSearchUsed &&
                          rg.gpuLocalSearchPositions == rg.gpuTopKTotalPositions &&
                          rg.gpuLocalSearchSkipReason.empty(),
                      "exact bench: GPU local search covers all positions");
                check(gpuCounts.weight.load() == 0 && gpuCounts.slime.load() == 0,
                      "exact bench: zero CPU weight/slime callbacks");
                check(samePlanSet(rc, rg), "exact bench: strict GPU plans bit-identical to CPU");
                std::printf(
                    "  exact-bench %d/%d/K%d: CPU %.1f ms | GPU(strict) %.1f ms | positions=%lld "
                    "| gpu_topk_us=%lld gpu_local_us=%lld | speedup=%.2fx\n",
                    sh, sc, k, cpuMs, gpuMs, (long long)rg.gpuTopKTotalPositions,
                    (long long)rg.gpuTopKUs, (long long)rg.gpuLocalSearchUs,
                    gpuMs > 0.0 ? cpuMs / gpuMs : 0.0);
            }
        }
    }

    std::printf("\n=== strict-biome probe: %s (%d failures) ===\n", g_fail == 0 ? "PASS" : "FAIL",
                g_fail);
    return g_fail == 0 ? 0 : 1;
}
