// v3.15.2：多人农场「快速全图档」研究/回归探针（纯核心，无 Qt/GUI；不随发布包分发）。
//
// 用途：
// - 用与 GUI 完全一致的史莱姆判定（SlimeEngine）与群系权重（BiomeMap + spawnWeight）回调，
//   测量快速档在不同时间预算下的得分/耗时，并与精确档（可行范围内）比较质量差距；
// - 通过环境变量覆盖参数，便于批量实验：
//     SLIME_MF_SEED / SLIME_MF_CENTER_X / SLIME_MF_CENTER_Z / SLIME_MF_SEARCH_HALF /
//     SLIME_MF_SCATTER_HALF / SLIME_MF_K / SLIME_MF_THREADS /
//     SLIME_MF_MODE (fast|exact) / SLIME_MF_BUDGET_MS (逗号分隔的预算列表；0=无限) /
//     SLIME_MF_REPEAT (默认 1) /
//     SLIME_MF_GPU=1（注入真实 GpuScan；默认 0 = 不触碰 OpenCL）/
//     SLIME_MF_GPU_MICRO=1（只跑 GPU 微基准后退出：小矩形扫描开销、窗口得分表吞吐、
//                          局部栅格回调成本、候选评分 CPU 成本）
// - 输出一行一个配置（key=value，便于脚本解析）：
//     [MF] mode=fast half=1024 scatter=128 K=2 budget_ms=2000 elapsed_ms=... complete=...
//          cancelled=0 ok=1 score=... scaled=... portals=2 tools=... samples=...
//   注入 GPU 时额外输出 [MF] gpu requested/used/score/cells/candidates/reason 一行。
//
// 说明：本工具只用于研究与验证；正式产品路径仍是 GUI 的 planMultiFarm。

#include "core/BiomeMap.h"
#include "core/MultiFarmFastPlanner.h"
#include "core/MultiFarmPlanner.h"
#include "core/SlimeEngine.h"
#include "core/SpawnWeights.h"
#include "gpu/GpuScanAdapter.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

int envInt(const char* name, int def)
{
    const char* v = std::getenv(name);
    return (v && *v) ? std::atoi(v) : def;
}

int64_t envI64(const char* name, int64_t def)
{
    const char* v = std::getenv(name);
    return (v && *v) ? static_cast<int64_t>(std::atoll(v)) : def;
}

int64_t nowMsSteady()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::vector<int64_t> parseBudgets(const char* text)
{
    std::vector<int64_t> out;
    if (!text || !*text) {
        out.push_back(2000);
        return out;
    }
    std::string s(text);
    size_t pos = 0;
    while (pos <= s.size()) {
        const size_t comma = s.find(',', pos);
        const std::string part = s.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        if (!part.empty()) out.push_back(std::atoll(part.c_str()));
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    if (out.empty()) out.push_back(0);
    return out;
}

const char* modeName(slime::MultiFarmSearchMode m)
{
    return m == slime::MultiFarmSearchMode::FastFullMap ? "fast" : "exact";
}

int64_t nowUsSteady()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int probeFloorDiv(int a, int b)
{
    const int q = a / b;
    const int r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
}

uint64_t mix64(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

// v3.15.5（fast-gpu 可行性 spike）：GPU 微基准。回答三个设计问题：
//   1) 局部栅格（scatter=128 → 实际 ~35×35 区块）单次 GPU 位图扫描的固定开销有多大？
//      （决定“逐位置 GPU 位图”是否可能回本）
//   2) window_scores 内核在中等/较大网格上的吞吐（候选/秒）与端到端回读成本，
//      （决定快速档全局窗口得分表的可行规模上限）
//   3) 与 CPU 对照：单位置局部栅格回调成本（isSlime + 10% 权重）、候选单窗口评分前缀和成本。
//      （决定 GPU 只能吃掉哪一段，真加速上限是多少）
// 权重用确定性 mix64 合成（不是群系回调）：本基准只看内核/传输成本，数值不参与判定。
void runFastGpuMicrobench(const slime::GpuScan& gpu, int64_t seed, slime::BiomeMap& biome,
                          int lowestY)
{
    const auto slimeCb = [seed](int cx, int cz) {
        return slime::SlimeEngine::isSlimeChunkJava(seed, cx, cz);
    };
    const auto weightCb = [&biome, lowestY](int cx, int cz) -> double {
        const int biomeId = biome.biomeAtY(cx * 16 + 8, lowestY, cz * 16 + 8, 1);
        if (biomeId < 0) return 0.0;
        return slime::spawnWeight(biomeId, slime::Platform::Java);
    };

    std::printf("[MF-MICRO] gpu device=%s vram=%llu\n", gpu.deviceName().c_str(),
                static_cast<unsigned long long>(gpu.globalMemBytes()));

    // ---- 1) 局部栅格位图（35×35 区块，远坐标，每次不同位置）单次调用开销 ----
    {
        const int w = 35;
        const int h = 35;
        std::vector<uint64_t> words;
        std::string err;
        // 预热一次（内核/队列首次提交）。
        gpu.scanRectWords(slime::Version::Java, seed, 0, 0, w, h, words, &err);
        const int reps = 30;
        const int64_t t0 = nowUsSteady();
        int okCount = 0;
        for (int i = 0; i < reps; ++i) {
            const int mx = 1000000 + i * 9973;
            const int mz = -2000000 - i * 7919;
            if (gpu.scanRectWords(slime::Version::Java, seed, mx, mz, w, h, words, &err)) ++okCount;
        }
        const int64_t us = nowUsSteady() - t0;
        std::printf("[MF-MICRO] gpu_scan_local35 ok=%d/%d per_call_us=%.3f cells=%d\n", okCount,
                    reps, static_cast<double>(us) / reps, w * h);
    }

    // ---- 2) 单位置局部栅格 CPU 回调成本（与 planner 的 RasterStorage::build 同构） ----
    {
        const int rasterChunks = (2 * 128 + 2 * 128) / 16 + 3;   // scatter=128 → 35
        const int w = rasterChunks;
        const int h = rasterChunks;
        std::vector<uint8_t> slime(static_cast<size_t>(w) * h);
        std::vector<int64_t> prefix(static_cast<size_t>(w + 1) * (h + 1));
        const auto buildOne = [&](int baseCX, int baseCZ) {
            const int stride = h + 1;
            int64_t weightCalls = 0;
            for (int lx = 0; lx < w; ++lx) {
                const int cx = baseCX + lx;
                int64_t* prevRow = prefix.data() + static_cast<size_t>(lx) * stride;
                int64_t* curRow = prefix.data() + static_cast<size_t>(lx + 1) * stride;
                int64_t rowAcc = 0;
                for (int lz = 0; lz < h; ++lz) {
                    const int cz = baseCZ + lz;
                    const bool s = slimeCb(cx, cz);
                    slime[static_cast<size_t>(lz) * w + lx] = s ? 1 : 0;
                    int64_t wv = 0;
                    if (s) {
                        ++weightCalls;
                        const double raw = weightCb(cx, cz);
                        if (raw > 0.0 && std::isfinite(raw))
                            wv = static_cast<int64_t>(std::llround(raw * 1e9));
                    }
                    rowAcc += wv;
                    curRow[lz + 1] = prevRow[lz + 1] + rowAcc;
                }
            }
            return weightCalls;
        };
        buildOne(0, 0);   // 预热
        const int reps = 20;
        const int64_t t0 = nowUsSteady();
        int64_t weightCalls = 0;
        for (int i = 0; i < reps; ++i) weightCalls += buildOne(i * 4096, -i * 4096);
        const int64_t us = nowUsSteady() - t0;
        std::printf("[MF-MICRO] cpu_raster35 per_pos_us=%.3f weight_calls_per_pos=%.1f cells=%d\n",
                    static_cast<double>(us) / reps,
                    static_cast<double>(weightCalls) / reps, w * h);
    }

    // ---- 3) 单窗口评分 CPU 前缀和成本（快速档候选评分同构） ----
    {
        const int rasterChunks = 35;
        const int w = rasterChunks;
        const int h = rasterChunks;
        const int minCX = -18;
        const int minCZ = -18;
        std::vector<int64_t> prefix(static_cast<size_t>(w + 1) * (h + 1));
        // 合成权重前缀和（数值无关，只看访存/算术成本）。
        const int stride = h + 1;
        for (int lx = 0; lx < w; ++lx) {
            const int64_t* prevRow = prefix.data() + static_cast<size_t>(lx) * stride;
            int64_t* curRow = prefix.data() + static_cast<size_t>(lx + 1) * stride;
            int64_t rowAcc = 0;
            for (int lz = 0; lz < h; ++lz) {
                rowAcc += static_cast<int64_t>(
                    mix64(static_cast<uint64_t>(lx) * 131 + static_cast<uint64_t>(lz)) % 900000000ULL);
                curRow[lz + 1] = prevRow[lz + 1] + rowAcc;
            }
        }
        const auto rectSum = [&](int lx0, int lz0, int lx1, int lz1) -> int64_t {
            const int64_t d = prefix[static_cast<size_t>(lx1 + 1) * stride + lz1 + 1];
            const int64_t b = prefix[static_cast<size_t>(lx0) * stride + lz1 + 1];
            const int64_t c = prefix[static_cast<size_t>(lx1 + 1) * stride + lz0];
            const int64_t a = prefix[static_cast<size_t>(lx0) * stride + lz0];
            return d - b - c + a;
        };
        struct Span {
            int c0, c1, width;
        };
        const auto windowScore = [&](int cx, int cz) -> int64_t {
            const int minX = cx - 128;
            const int maxX = cx + 127;
            const int minZ = cz - 128;
            const int maxZ = cz + 127;
            const int xc0 = probeFloorDiv(minX, 16);
            const int xc1 = probeFloorDiv(maxX, 16);
            const int zc0 = probeFloorDiv(minZ, 16);
            const int zc1 = probeFloorDiv(maxZ, 16);
            Span xs[3];
            Span zs[3];
            int nx = 0;
            int nz = 0;
            {
                const bool firstPartial = (minX - xc0 * 16) != 0;
                const bool lastPartial = ((maxX + 1) - (xc1 * 16)) != 16;
                const int i0 = firstPartial ? xc0 + 1 : xc0;
                const int i1 = lastPartial ? xc1 - 1 : xc1;
                if (firstPartial) xs[nx++] = Span{xc0, xc0, (xc0 + 1) * 16 - minX};
                if (i0 <= i1) xs[nx++] = Span{i0, i1, 16};
                if (lastPartial) xs[nx++] = Span{xc1, xc1, maxX - xc1 * 16 + 1};
            }
            {
                const bool firstPartial = (minZ - zc0 * 16) != 0;
                const bool lastPartial = ((maxZ + 1) - (zc1 * 16)) != 16;
                const int i0 = firstPartial ? zc0 + 1 : zc0;
                const int i1 = lastPartial ? zc1 - 1 : zc1;
                if (firstPartial) zs[nz++] = Span{zc0, zc0, (zc0 + 1) * 16 - minZ};
                if (i0 <= i1) zs[nz++] = Span{i0, i1, 16};
                if (lastPartial) zs[nz++] = Span{zc1, zc1, maxZ - zc1 * 16 + 1};
            }
            int64_t score = 0;
            for (int i = 0; i < nx; ++i) {
                for (int j = 0; j < nz; ++j) {
                    const int64_t area = static_cast<int64_t>(xs[i].width) * zs[j].width;
                    score += area * rectSum(xs[i].c0 - minCX, zs[j].c0 - minCZ, xs[i].c1 - minCX,
                                            zs[j].c1 - minCZ);
                }
            }
            return score;
        };
        const int candidates = 33 * 33;   // scatter=128 的候选点阵
        int64_t sink = 0;
        const int reps = 200;
        const int64_t t0 = nowUsSteady();
        for (int r = 0; r < reps; ++r) {
            for (int i = 0; i < candidates; ++i) {
                const int nx = (i % 33) - 16;
                const int nz = (i / 33) - 16;
                sink += windowScore(nx * 8, nz * 8);
            }
        }
        (void)sink;
        const double us = static_cast<double>(nowUsSteady() - t0) / reps;
        std::printf(
            "[MF-MICRO] cpu_window_score candidates=%d per_pos_us=%.3f per_candidate_ns=%.2f "
            "sink=%lld\n",
            candidates, us, us * 1000.0 / candidates, static_cast<long long>(sink));
    }

    // ---- 4) window_scores 内核：中等/较大网格的端到端吞吐（真实权重数组 + GPU 位图） ----
    const int halves[] = { 1024, 2048, 4096, 8192 };
    for (int halfBlocks : halves) {
        const int dimChunks = (2 * halfBlocks + 2 * 128) / 16 + 3;
        const int regionW = dimChunks;
        const int regionH = dimChunks;
        const int minCX = -regionW / 2;
        const int minCZ = -regionH / 2;
        std::vector<uint64_t> words;
        std::string err;
        const int64_t tScan0 = nowUsSteady();
        if (!gpu.scanRectWords(slime::Version::Java, seed, minCX, minCZ, regionW, regionH, words,
                               &err)) {
            std::printf("[MF-MICRO] gpu_scan_grid_%d FAILED err=%s\n", dimChunks, err.c_str());
            continue;
        }
        const int64_t scanUs = nowUsSteady() - tScan0;
        const int wpr = (regionW + 63) / 64;
        // 权重数组：只给史莱姆区块赋合成权重（内核只读取史莱姆区块的权重）。
        std::vector<int64_t> weights(static_cast<size_t>(regionW) * regionH, 0);
        int64_t slimeCount = 0;
        for (int lx = 0; lx < regionW; ++lx) {
            for (int lz = 0; lz < regionH; ++lz) {
                const uint64_t word = words[static_cast<size_t>(lz) * wpr + (lx >> 6)];
                if (((word >> (lx & 63)) & 1ULL) == 0ULL) continue;
                ++slimeCount;
                weights[static_cast<size_t>(lz) * regionW + lx] = static_cast<int64_t>(
                    200000000ULL + mix64(static_cast<uint64_t>(lx) * 65537 +
                                         static_cast<uint64_t>(lz) * 131) %
                                           800000000ULL);
            }
        }
        const int nxCount = 2 * (halfBlocks / 8) + 1;
        slime::WindowScoreParams p;
        p.regionMinCX = minCX;
        p.regionMinCZ = minCZ;
        p.regionW = regionW;
        p.regionH = regionH;
        p.wpr = wpr;
        p.slimeWords = words.data();
        p.chunkWeights = weights.data();
        p.nxMin = -(halfBlocks / 8);
        p.nxMax = halfBlocks / 8;
        p.nzMin = -(halfBlocks / 8);
        p.nzMax = halfBlocks / 8;
        p.windowHalf = 128;
        std::vector<int64_t> out;
        const int64_t tScore0 = nowUsSteady();
        const bool ok = gpu.windowScores(p, out, &err);
        const int64_t scoreUs = nowUsSteady() - tScore0;
        const int64_t candidates = static_cast<int64_t>(nxCount) * nxCount;
        if (!ok || static_cast<int64_t>(out.size()) != candidates) {
            std::printf("[MF-MICRO] gpu_window_scores_%d FAILED ok=%d out=%zu err=%s\n", dimChunks,
                        ok ? 1 : 0, out.size(), err.c_str());
            continue;
        }
        std::printf(
            "[MF-MICRO] gpu_window_scores half=%d grid=%d cells=%lld slime=%lld candidates=%lld "
            "scan_us=%lld score_us=%lld total_us=%lld cand_per_ms=%.1f out_MB=%.2f\n",
            halfBlocks, dimChunks, static_cast<long long>(regionW) * regionH,
            static_cast<long long>(slimeCount), static_cast<long long>(candidates),
            static_cast<long long>(scanUs), static_cast<long long>(scoreUs),
            static_cast<long long>(scanUs + scoreUs),
            candidates * 1000.0 / (static_cast<double>(scoreUs) + 1.0),
            out.size() * 8.0 / (1024.0 * 1024.0));
    }

    // ---- 5) 密集批次的瓦片：ring=256 的并集 bbox（48×48 区块）单次 GPU 扫描开销 ----
    {
        const int w = 48;
        const int h = 48;
        std::vector<uint64_t> words;
        std::string err;
        gpu.scanRectWords(slime::Version::Java, seed, 0, 0, w, h, words, &err);
        const int reps = 30;
        const int64_t t0 = nowUsSteady();
        for (int i = 0; i < reps; ++i)
            gpu.scanRectWords(slime::Version::Java, seed, i * 5123, -i * 4099, w, h, words, &err);
        const int64_t us = nowUsSteady() - t0;
        std::printf("[MF-MICRO] gpu_scan_tile48 per_call_us=%.3f cells=%d\n",
                    static_cast<double>(us) / reps, w * h);
    }
    // ---- 6) v3.15.5：快速档 GPU 路径一致性探针（窗口得分表 / 稠密局部瓦片 vs CPU） ----
    {
        slime::MultiFarmOptions o;
        o.version = slime::Version::Java;
        o.seed = seed;
        o.centerX = 0;
        o.centerZ = 0;
        o.searchHalf = 1024;
        o.scatterHalf = 128;
        o.portalCount = 2;
        o.toolY = lowestY;
        o.gpu = &gpu;
        o.isSlimeChunk = slimeCb;
        o.chunkWeight = weightCb;
        std::string tableErr;
        const bool tableOk = slime::fastGpuScoreTableParity(o, &tableErr);
        std::printf("[MF-MICRO] parity_score_table ok=%d err='%s'\n", tableOk ? 1 : 0,
                    tableErr.c_str());
        std::string tileErr;
        const bool tileOk = slime::fastGpuTileRasterParity(o, 256, &tileErr);
        std::printf("[MF-MICRO] parity_tile_raster ok=%d err='%s'\n", tileOk ? 1 : 0,
                    tileErr.c_str());
    }
    std::printf("[MF-MICRO] done\n");
    std::fflush(stdout);
}

// v3.15.5（fast-gpu）：GPU 状态快速探针（判断当前 GPU 是否被其它进程/驱动降速占用，
// 避免把外部争用误读成本路径性能）。只做 1 次中等规模扫描 + 1 次小窗口得分表。
void runFastGpuSmoke(const slime::GpuScan& gpu, int64_t seed)
{
    std::vector<uint64_t> words;
    std::string err;
    const int w = 1024;
    const int h = 1024;
    gpu.scanRectWords(slime::Version::Java, seed, 0, 0, w, h, words, &err);   // 预热
    const int reps = 5;
    const int64_t t0 = nowUsSteady();
    for (int i = 0; i < reps; ++i)
        gpu.scanRectWords(slime::Version::Java, seed, i * 4096, -i * 4096, w, h, words, &err);
    const double scanMs = static_cast<double>(nowUsSteady() - t0) / reps / 1000.0;
    // 中等窗口得分表（half=1024 方块 → 66,049 候选）。
    const int dimChunks = (2 * 1024 + 2 * 128) / 16 + 3;
    gpu.scanRectWords(slime::Version::Java, seed, 0, 0, dimChunks, dimChunks, words, &err);
    const int wpr = (dimChunks + 63) / 64;
    std::vector<int64_t> weights(static_cast<size_t>(dimChunks) * dimChunks, 0);
    for (int lz = 0; lz < dimChunks; ++lz)
        for (int lx = 0; lx < dimChunks; ++lx) {
            const uint64_t word = words[static_cast<size_t>(lz) * wpr + (lx >> 6)];
            if (((word >> (static_cast<unsigned>(lx) & 63U)) & 1ULL) == 0ULL) continue;
            weights[static_cast<size_t>(lz) * dimChunks + lx] = 500000000LL;
        }
    slime::WindowScoreParams p;
    p.regionMinCX = 0;
    p.regionMinCZ = 0;
    p.regionW = dimChunks;
    p.regionH = dimChunks;
    p.wpr = wpr;
    p.slimeWords = words.data();
    p.chunkWeights = weights.data();
    p.nxMin = -128;
    p.nxMax = 128;
    p.nzMin = -128;
    p.nzMax = 128;
    p.windowHalf = 128;
    std::vector<int64_t> out;
    const int64_t t1 = nowUsSteady();
    const bool ok = gpu.windowScores(p, out, &err);
    const double scoresMs = static_cast<double>(nowUsSteady() - t1) / 1000.0;
    std::printf("[MF-SMOKE] scan_1024x1024_ms=%.3f window_scores_66049 ok=%d ms=%.3f\n", scanMs,
                ok ? 1 : 0, scoresMs);
    std::fflush(stdout);
}

} // namespace

int main()
{
    const int64_t seed = envI64("SLIME_MF_SEED", 0);
    const int centerX = envInt("SLIME_MF_CENTER_X", 0);
    const int centerZ = envInt("SLIME_MF_CENTER_Z", 0);
    const int searchHalf = envInt("SLIME_MF_SEARCH_HALF", 1024);
    const int scatterHalf = envInt("SLIME_MF_SCATTER_HALF", 128);
    const int portalCount = envInt("SLIME_MF_K", 2);
    const int threads = envInt("SLIME_MF_THREADS", 0);
    const char* modeText = std::getenv("SLIME_MF_MODE");
    const bool wantFast = !modeText || !*modeText || std::strcmp(modeText, "fast") == 0;
    const int repeat = (std::max)(1, envInt("SLIME_MF_REPEAT", 1));

    slime::BiomeMap biome;
    const int versionId = slime::defaultJavaVersionId();
    if (!biome.init(versionId, seed)) {
        std::fprintf(stderr, "[MF] biome init failed\n");
        return 2;
    }
    const int lowestY = versionId >= 5 ? -63 : 1;

    std::printf("[MF] config seed=%lld version=%d center=(%d,%d) half=%d scatter=%d K=%d "
                "threads=%d lowestY=%d\n",
                static_cast<long long>(seed), versionId, centerX, centerZ, searchHalf, scatterHalf,
                portalCount, threads, lowestY);
    {
        const slime::MultiFarmEstimate quality =
            slime::estimateMultiFarmFastTime(searchHalf, scatterHalf, portalCount);
        std::printf("[MF] estimate mode=fast-quality ok=%d samples=%lld seconds=%.3f "
                    "low=%.3f high=%.3f\n",
                    quality.ok ? 1 : 0, static_cast<long long>(quality.smallSquareCount),
                    quality.seconds, quality.lowSeconds, quality.highSeconds);
        const char* budgetText = std::getenv("SLIME_MF_BUDGET_MS");
        if (budgetText && *budgetText) {
            // v3.15.2（fast-hours 研究）：逐一输出预算列表里每个预算的估计；
            // SLIME_MF_ESTIMATE_ONLY=1 时只打印估计（不跑搜索），便于成本模型对拍。
            const std::vector<int64_t> estimateBudgets = parseBudgets(budgetText);
            const bool estimateOnly = std::getenv("SLIME_MF_ESTIMATE_ONLY") != nullptr;
            for (int64_t budget : estimateBudgets) {
                if (budget <= 0) continue;
                const slime::MultiFarmEstimate budgetEst =
                    slime::estimateMultiFarmFastTime(searchHalf, scatterHalf, portalCount, budget);
                std::printf("[MF] estimate mode=fast-budget budget_ms=%lld ok=%d samples=%lld "
                            "seconds=%.3f low=%.3f high=%.3f\n",
                            static_cast<long long>(budget), budgetEst.ok ? 1 : 0,
                            static_cast<long long>(budgetEst.smallSquareCount),
                            budgetEst.seconds, budgetEst.lowSeconds, budgetEst.highSeconds);
            }
            if (estimateOnly) {
                std::fflush(stdout);
                return 0;
            }
        }
        std::fflush(stdout);
    }

    // v3.15.2（fast-tier 研究）：回调单次成本标定（与 planner 的成本模型常数对齐）。
    if (std::getenv("SLIME_MF_CALIBRATE")) {
        const int n = 20000;
        int64_t sinkSlime = 0;
        int64_t sinkWeight = 0;
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) sinkSlime += slime::SlimeEngine::isSlimeChunkJava(seed, i, i * 3);
        auto t1 = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) {
            const int biomeId = biome.biomeAtY(i * 16 + 8, lowestY, i * 48 + 8, 1);
            sinkWeight += slime::spawnWeight(biomeId, slime::Platform::Java) > 0.0 ? 1 : 0;
        }
        auto t2 = std::chrono::steady_clock::now();
        const double us1 = std::chrono::duration<double, std::micro>(t1 - t0).count() / n;
        const double us2 = std::chrono::duration<double, std::micro>(t2 - t1).count() / n;
        std::printf("[MF] calibrate slime_us=%.3f weight_us=%.3f sink=%lld/%lld\n", us1, us2,
                    static_cast<long long>(sinkSlime), static_cast<long long>(sinkWeight));
        std::fflush(stdout);
    }

    // v3.15.5（fast-gpu）：可选注入真实 GpuScan（默认关闭，不触碰 OpenCL，保持历史数据点可比）。
    std::unique_ptr<slime::GpuScan> gpuHolder;
    const bool gpuWanted = envInt("SLIME_MF_GPU", 0) != 0;
    if (gpuWanted) {
        const int64_t t0 = nowMsSteady();
        std::string gpuErr;
        gpuHolder = slimegpu::createGpuScanAdapter(&gpuErr);
        std::printf("[MF] gpu requested=1 available=%d init_ms=%lld err=%s\n", gpuHolder ? 1 : 0,
                    static_cast<long long>(nowMsSteady() - t0), gpuErr.c_str());
        if (gpuHolder) {
            std::printf("[MF] gpu device=%s vram=%llu cu=%u\n", gpuHolder->deviceName().c_str(),
                        static_cast<unsigned long long>(gpuHolder->globalMemBytes()),
                        gpuHolder->computeUnits());
        } else {
            std::fprintf(stderr, "[MF] gpu requested but unavailable: %s\n", gpuErr.c_str());
        }
        std::fflush(stdout);
        if (gpuHolder && std::getenv("SLIME_MF_GPU_MICRO")) {
            runFastGpuMicrobench(*gpuHolder, seed, biome, lowestY);
            return 0;
        }
        if (gpuHolder && std::getenv("SLIME_MF_GPU_SMOKE")) {
            runFastGpuSmoke(*gpuHolder, seed);
            return 0;
        }
    }

    for (int rep = 0; rep < repeat; ++rep) {
        const std::vector<int64_t> budgets = parseBudgets(std::getenv("SLIME_MF_BUDGET_MS"));
        for (int64_t budget : budgets) {
            slime::MultiFarmOptions opt;
            opt.version = slime::Version::Java;
            opt.seed = seed;
            opt.centerX = centerX;
            opt.centerZ = centerZ;
            opt.searchHalf = searchHalf;
            opt.scatterHalf = scatterHalf;
            opt.portalCount = portalCount;
            opt.mode = wantFast ? slime::MultiFarmSearchMode::FastFullMap
                                : slime::MultiFarmSearchMode::Exhaustive;
            opt.threads = threads;
            opt.timeBudgetMs = budget;
            opt.toolY = lowestY;
            opt.gpu = gpuHolder.get();
            opt.isSlimeChunk = [seed](int cx, int cz) {
                return slime::SlimeEngine::isSlimeChunkJava(seed, cx, cz);
            };
            opt.chunkWeight = [&biome, lowestY](int cx, int cz) -> double {
                const int bx = cx * 16 + 8;
                const int bz = cz * 16 + 8;
                const int biomeId = biome.biomeAtY(bx, lowestY, bz, 1);
                if (biomeId < 0) return 0.0;
                return slime::spawnWeight(biomeId, slime::Platform::Java);
            };

            const int64_t t0 = nowMsSteady();
            slime::MultiFarmResult r = slime::planMultiFarm(opt);
            const int64_t elapsed = nowMsSteady() - t0;

            int64_t scaled = r.ok && !r.best.empty() ? r.best.front().scoreScaled : 0;
            int portals = r.ok && !r.best.empty() ? static_cast<int>(r.best.front().portals.size()) : 0;
            int tools = r.ok && !r.best.empty() ? static_cast<int>(r.best.front().tools.size()) : 0;
            const char* err = r.error.empty() ? "-" : r.error.c_str();
            std::printf("[MF] rep=%d mode=%s half=%d scatter=%d K=%d budget_ms=%lld elapsed_ms=%lld "
                        "ok=%d complete=%d cancelled=%d score=%.6f scaled=%lld portals=%d tools=%d "
                        "ties=%zu err=%s\n",
                        rep, modeName(opt.mode), searchHalf, scatterHalf, portalCount,
                        static_cast<long long>(budget), static_cast<long long>(elapsed),
                        r.ok ? 1 : 0, r.complete ? 1 : 0, r.cancelled ? 1 : 0,
                        r.ok && !r.best.empty() ? r.best.front().score : 0.0,
                        static_cast<long long>(scaled), portals, tools, r.best.size(), err);
            if (gpuWanted) {
                std::printf("[MF] gpu rep=%d requested=%d used=%d score=%d bitmap_cells=%lld "
                            "score_candidates=%lld bitmap_reason='%s' score_reason='%s'\n",
                            rep, r.gpuRequested ? 1 : 0, r.gpuUsed ? 1 : 0,
                            r.gpuScoreUsed ? 1 : 0, static_cast<long long>(r.gpuBitmapCells),
                            static_cast<long long>(r.gpuScoreCandidates),
                            r.gpuBitmapSkipReason.c_str(), r.gpuScoreSkipReason.c_str());
            }
            std::fflush(stdout);
        }
    }
    return 0;
}
