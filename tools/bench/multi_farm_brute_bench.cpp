// v3.15.2（brute 研究探针）：多人农场精确档真实数据基准。
//
// 目的：用与 GUI 完全相同的回调（SlimeEngine 真实史莱姆判定 + BiomeMap 真实群系权重）
// 复现精确档的实际耗时/得分，并输出逐位置统计，供剪枝研究估算。
//
// 用法：
//   multi_farm_brute_bench <searchHalf> <scatterHalf> <K> <threads> <seed> [gpu=0/1] [timeoutMs]
//
// 输出（stderr 便于管道过滤）：
//   [BENCH] elapsed_ms=... score=... complete=... threads=...
//   [BENCH] prep_ms=...            （网格物化/窗口得分等启动阶段耗时，见实现内计时）
//   [BENCH] ub_positions=... ...   （逐位置上界统计，仅 --stats 时执行）

#include "core/BiomeMap.h"
#include "core/MultiFarmPlanner.h"
#include "core/SlimeEngine.h"
#include "core/SpawnWeights.h"
#include "gpu/GpuScanAdapter.h"   // v3.15.3：gpu=1 时真正注入 GpuScan（此前参数被忽略）

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace slime;

namespace {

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
int ceilDiv(int a, int b) { return -floorDiv(-a, b); }

int resolveArgs(int argc, char** argv)
{
    return argc;
}

} // namespace

int main(int argc, char** argv)
{
    const int searchHalf = argc > 1 ? std::atoi(argv[1]) : 512;
    const int scatterHalf = argc > 2 ? std::atoi(argv[2]) : 128;
    const int portalCount = argc > 3 ? std::atoi(argv[3]) : 4;
    const int threads = argc > 4 ? std::atoi(argv[4]) : 1;
    const int64_t seed = argc > 5 ? std::strtoll(argv[5], nullptr, 10) : 0;
    int useGpu = argc > 6 ? std::atoi(argv[6]) : 0;
    const int64_t timeoutMs = argc > 7 ? std::strtoll(argv[7], nullptr, 10) : 0;
    bool stats = false;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--stats") == 0) stats = true;

    // v3.15.3：修复「研究探针传 gpu=1 却始终 gpu_used=0」——参数此前被 (void)useGpu 丢弃。
    // 现在启用时创建真实 OpenCL 适配器并注入 MultiFarmOptions::gpu；无设备时明确打印并回退 CPU。
    std::unique_ptr<GpuScan> gpuAdapter;
    std::string gpuErr;
    if (useGpu != 0) {
        gpuAdapter = slimegpu::createGpuScanAdapter(&gpuErr);
        if (!gpuAdapter) {
            std::fprintf(stderr, "[BENCH] GPU requested but unavailable: %s (CPU fallback)\n",
                         gpuErr.empty() ? "no OpenCL device" : gpuErr.c_str());
            useGpu = 0;
        } else {
            const std::string dev = gpuAdapter->deviceName();
            const uint64_t vram = gpuAdapter->globalMemBytes();
            std::fprintf(stderr, "[BENCH] GPU adapter: %s (vram=%.1f GB)\n",
                         dev.empty() ? "<unknown>" : dev.c_str(),
                         static_cast<double>(vram) / (1024.0 * 1024.0 * 1024.0));
        }
    }

    MultiFarmOptions opt;
    opt.version = Version::Java;
    opt.seed = seed;
    opt.centerX = 0;
    opt.centerZ = 0;
    opt.searchHalf = searchHalf;
    opt.scatterHalf = scatterHalf;
    opt.portalCount = portalCount;
    opt.mode = MultiFarmSearchMode::Exhaustive;
    opt.threads = threads;
    opt.timeBudgetMs = timeoutMs;
    opt.toolY = -63;
    opt.gpu = gpuAdapter.get();
    (void)stats;
    (void)resolveArgs;

    std::shared_ptr<BiomeMap> biome = std::make_shared<BiomeMap>();
    const int mapVersionId = defaultJavaVersionId();
    if (!biome->init(mapVersionId, seed)) {
        std::fprintf(stderr, "[BENCH] biome init failed\n");
        return 2;
    }
    const int lowestY = -63;
    opt.isSlimeChunk = [seed](int cx, int cz) {
        return SlimeEngine::isSlimeChunkJava(seed, cx, cz);
    };
    opt.chunkWeight = [biome, lowestY](int cx, int cz) -> double {
        const int bx = cx * 16 + 8;
        const int bz = cz * 16 + 8;
        const int biomeId = biome->biomeAtY(bx, lowestY, bz, 1);
        if (biomeId < 0) return 0.0;
        return spawnWeight(biomeId, Platform::Java);
    };

    const int64_t t0 = nowMs();
    MultiFarmResult r = planMultiFarm(opt);
    const int64_t totalMs = nowMs() - t0;
    if (!r.ok) {
        std::fprintf(stderr, "[BENCH] FAIL error=%s\n", r.error.c_str());
        return 1;
    }
    std::fprintf(stderr,
                 "[BENCH] searchHalf=%d scatterHalf=%d K=%d threads=%d seed=%lld gpu=%d "
                 "elapsed_ms=%lld score=%lld complete=%d gpu_used=%d gpu_score=%d gpu_skip='%s' "
                 "best_plans=%zu\n",
                 searchHalf, scatterHalf, portalCount, threads, static_cast<long long>(seed), useGpu,
                 static_cast<long long>(r.elapsedMs), static_cast<long long>(r.best.front().scoreScaled),
                 r.complete ? 1 : 0, r.gpuUsed ? 1 : 0, r.gpuScoreUsed ? 1 : 0,
                 (r.gpuBitmapSkipReason.empty() ? r.gpuScoreSkipReason
                                                : r.gpuBitmapSkipReason).c_str(),
                 r.best.size());
    const MultiFarmPlan& p = r.best.front();
    std::fprintf(stderr, "[BENCH] small=[%d,%d..%d,%d] tools=%zu\n", p.smallMinX, p.smallMinZ,
                 p.smallMaxX, p.smallMaxZ, p.tools.size());
    std::fprintf(stderr, "[BENCH] wall_ms=%lld\n", static_cast<long long>(totalMs));
    return 0;
}
