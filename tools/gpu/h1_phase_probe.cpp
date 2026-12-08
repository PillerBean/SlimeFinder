// h1_phase_probe.cpp - v3.16.x H1 相位复用 streaming 内核（隔离原型）对拍/基准探针。
//
// 默认关闭：仅当环境变量 SLIME_RING_H1_PHASE=1 时执行；否则打印一行后退出 0。
//
// 验证内容：
//   1. bitmap 门禁（nBand=15，2 个 group）：30 个平面 × 272×270 bitmap 与 CPU
//      isSlimeChunkJava 逐位一致，同时与旧 scan_java_words 逐位一致；
//      其中一个 group 特意覆盖一个已知 rare-rejection 命中坐标（验证 host rare 注入）。
//   2. rare 门禁：关闭 rare 修正时上述位丢失（证明修正必要且映射正确）。
//   3. 命中多重集门禁：阶段 A/B 发射的 (x,z,count) 多重集与 CPU 参考
//      （bitmap → 15×15 窗口计数）完全一致，覆盖 thr=41（生产 0.18 覆盖阈值）与 thr=38。
//   4. fallback 门禁：未启用 / nBand 不支持 / int32 越界 / group 数非法时返回 false。
//   5. 基准：相位路径（fill+stage）vs 旧 H1 density_stream_h1 端到端。
//
// 构建：ninja -C build slime_h1_phase_probe
// 运行：$env:SLIME_RING_H1_PHASE="1"; .\build\slime_h1_phase_probe.exe
// 诊断：$env:SLIME_H1_PHASE_TIMING="1"（内核拆分）、SLIME_H1_PHASE_NO_RARE=1（关闭修正，
//       本探针 rare 门禁会自行开关该变量，不需要外部设置）。
#include "core/JavaRare.h"
#include "core/SlimeEngine.h"
#include "gpu/GpuScanAdapter.h"
#include "gpu/GpuSession.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <tuple>
#include <vector>

using slime::SlimeEngine;
using slimegpu::GpuSession;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int kPhaseStride = 131072;   // 2^17
constexpr int kStride = 256;           // 锚点 tile 网格步长
constexpr int kBmw = 272;              // bitmap 列数
constexpr int kBmh = 270;              // bitmap 行数
constexpr int kBmWords = 9;            // ceil(272/32)
constexpr int kPlaneWords = kBmh * kBmWords;   // 2430

int gPass = 0;
int gFail = 0;

void check(bool ok, const char* name, const std::string& detail)
{
    if (ok) {
        ++gPass;
        std::printf("[PASS] %s %s\n", name, detail.c_str());
    } else {
        ++gFail;
        std::printf("[FAIL] %s %s\n", name, detail.c_str());
    }
}

bool envIsOne(const char* name)
{
    const char* e = std::getenv(name);
    return e && e[0] == '1' && e[1] == '\0';
}

void setEnv(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value)
        setenv(name, value, 1);
    else
        unsetenv(name);
#endif
}

// Java nextInt(10) 首抽 bits 的奇偶（仅用于说明 rare 坐标落在偶侧还是奇侧平面）。
uint32_t firstDrawParity(int64_t seed, int32_t x, int32_t z)
{
    auto mul32 = [](int32_t a, int32_t b) {
        return static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b));
    };
    const int32_t t1 = mul32(mul32(x, x), 4987142);
    const int32_t t2 = mul32(x, 5947611);
    const int32_t zz = mul32(z, z);
    const int64_t t3 = static_cast<int64_t>(zz) * 4392871LL;
    const int32_t t4 = mul32(z, 389711);
    uint64_t s = static_cast<uint64_t>(seed) + static_cast<uint64_t>(static_cast<int64_t>(t1)) +
                 static_cast<uint64_t>(static_cast<int64_t>(t2)) +
                 static_cast<uint64_t>(t3) + static_cast<uint64_t>(static_cast<int64_t>(t4));
    s = (s ^ (987234911ULL ^ 0x5DEECE66DULL)) & 0xFFFFFFFFFFFFULL;
    s = (s * 0x5DEECE66DULL + 0xBULL) & 0xFFFFFFFFFFFFULL;
    return static_cast<uint32_t>(s >> 17) & 1u;
}

// CPU 参考 bitmap：272×270（锚点位图 + 14 halo），行主序。
void cpuTileBitmap(int64_t seed, int32_t tileX, int32_t tileZ, std::vector<uint8_t>& out)
{
    out.assign(static_cast<size_t>(kBmw) * kBmh, 0);
    for (int z = 0; z < kBmh; ++z) {
        uint8_t* row = out.data() + static_cast<size_t>(z) * kBmw;
        for (int x = 0; x < kBmw; ++x) {
            row[x] = SlimeEngine::isSlimeChunkJava(seed, tileX + x, tileZ + z) ? 1 : 0;
        }
    }
}

size_t bitmapMismatch(const std::vector<uint32_t>& raw, size_t groupIdx, int plane, int nBand,
                      const std::vector<uint8_t>& cpu, int* firstDx, int* firstDz)
{
    const size_t planeBase = (groupIdx * static_cast<size_t>(2 * nBand) + static_cast<size_t>(plane)) *
                             kPlaneWords;
    size_t mism = 0;
    for (int z = 0; z < kBmh; ++z) {
        for (int x = 0; x < kBmw; ++x) {
            const uint32_t word = raw[planeBase + static_cast<size_t>(z) * kBmWords + (x >> 5)];
            const int got = static_cast<int>((word >> (x & 31)) & 1u);
            const int want = cpu[static_cast<size_t>(z) * kBmw + x];
            if (got != want) {
                if (mism == 0 && firstDx && firstDz) {
                    *firstDx = x;
                    *firstDz = z;
                }
                ++mism;
            }
        }
    }
    return mism;
}

// 旧 scan_java_words 逐位对拍（每个平面 rect 单独一次 scanJavaWords；5 个 ulong/行）。
size_t oldFillMismatch(GpuSession& gpu, int64_t seed, int32_t tileX, int32_t tileZ,
                       const std::vector<uint32_t>& raw, size_t groupIdx, int plane, int nBand,
                       std::string* err)
{
    std::vector<uint64_t> old;
    const int wpr = (kBmw + 63) / 64;   // 5
    if (!gpu.scanJavaWords(seed, tileX, tileZ, kBmw, kBmh, old, err)) return static_cast<size_t>(-1);
    const size_t planeBase = (groupIdx * static_cast<size_t>(2 * nBand) + static_cast<size_t>(plane)) *
                             kPlaneWords;
    size_t mism = 0;
    for (int z = 0; z < kBmh; ++z) {
        for (int x = 0; x < kBmw; ++x) {
            const int got = static_cast<int>((raw[planeBase + static_cast<size_t>(z) * kBmWords + (x >> 5)] >>
                                              (x & 31)) & 1u);
            const uint64_t ow = old[static_cast<size_t>(z) * wpr + (x >> 6)];
            const int want = static_cast<int>((ow >> (x & 63)) & 1ULL);
            if (got != want) ++mism;
        }
    }
    return mism;
}

struct RefHit {
    int x = 0;
    int z = 0;
    int count = 0;
};

// CPU 参考：bitmap（272×270）→ 锚点 256×256 的 15×15 窗口计数，取 >=thr。
void cpuHitsForTile(const std::vector<uint8_t>& bmp, int32_t originX, int32_t originZ, int thr,
                    std::vector<RefHit>& out)
{
    // 二维前缀和（kBmh+1）×（kBmw+1）
    const int W = kBmw, H = kBmh;
    std::vector<int> pref(static_cast<size_t>(H + 1) * (W + 1), 0);
    const auto at = [&](int z, int x) { return pref[static_cast<size_t>(z) * (W + 1) + x]; };
    auto pat = [&](int z, int x) -> int& { return pref[static_cast<size_t>(z) * (W + 1) + x]; };
    for (int z = 0; z < H; ++z) {
        for (int x = 0; x < W; ++x) {
            pat(z + 1, x + 1) = bmp[static_cast<size_t>(z) * W + x] + at(z, x + 1) + at(z + 1, x) - at(z, x);
        }
    }
    const auto win = [&](int z, int x) {
        return at(z + 15, x + 15) - at(z, x + 15) - at(z + 15, x) + at(z, x);
    };
    for (int z = 0; z < 256; ++z) {
        for (int x = 0; x < 256; ++x) {
            const int c = win(z, x);
            if (c >= thr) out.push_back(RefHit{ originX + x, originZ + z, c });
        }
    }
}

using HitKey = std::tuple<int, int, int>;   // (x, z, count)

std::vector<HitKey> keysFromKernel(const std::vector<GpuSession::WindowCountHit>& hits)
{
    std::vector<HitKey> v;
    v.reserve(hits.size());
    for (const auto& h : hits) v.emplace_back(h.x, h.z, static_cast<int>(h.count));
    std::sort(v.begin(), v.end());
    return v;
}

std::vector<HitKey> keysFromRef(const std::vector<RefHit>& hits)
{
    std::vector<HitKey> v;
    v.reserve(hits.size());
    for (const auto& h : hits) v.emplace_back(h.x, h.z, h.count);
    std::sort(v.begin(), v.end());
    return v;
}

// group(0,0) 基 tile 原点；平面 p = k*nBand+b 的 tile 原点 = base + (kP, bP)。
GpuSession::H1PhaseParams makeParams(int64_t seed, int32_t baseX, int32_t baseZ, int groupsX,
                                     int groupsZ, int nBand, int thr, uint32_t maxHits)
{
    GpuSession::H1PhaseParams p;
    p.worldSeed = seed;
    p.baseX = baseX;
    p.baseZ = baseZ;
    p.groupsX = groupsX;
    p.groupsZ = groupsZ;
    p.nBand = nBand;
    p.thr = thr;
    p.axMin = baseX;
    p.axMax = baseX + (groupsX - 1) * kStride + kPhaseStride + 255;
    p.azMin = baseZ;
    p.azMax = baseZ + (groupsZ - 1) * kStride + (nBand - 1) * kPhaseStride + 255;
    p.maxHits = maxHits;
    return p;
}

double timeCall(const std::function<bool()>& fn, int reps)
{
    double best = 1e30;
    for (int i = 0; i < reps; ++i) {
        const auto t0 = Clock::now();
        if (!fn()) return -1.0;
        const double ms =
            std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        best = std::min(best, ms);
    }
    return best;
}

} // namespace

// 生产 prescanSeeds 种子哈希（与 tools/gpu/ocl_probe.cpp benchPrescan 完全相同口径）。
//   用于 RING_HALF=131072 / 1875000 的 hash 门禁（旧路径与相位路径对比）。
void benchPrescanHash(slime::GpuScan* gpu, int64_t half)
{
    slime::PrescanParams pp;
    pp.version = slime::Version::Java;
    pp.worldSeed = 42;
    pp.minX = static_cast<int>(-half);
    pp.maxX = static_cast<int>(half);
    pp.minZ = static_cast<int>(-half);
    pp.maxZ = static_cast<int>(half);
    pp.windowSize = 15;
    pp.minCoverage = 0.20;
    pp.bandRows = 4096;
    pp.topPerBand = 512;
    pp.maxSeeds = 4000;
    pp.minSeparation = 16;
    std::atomic<bool> cancel{ false };
    std::vector<slime::PrescanSeed> seeds;
    std::string err;
    const auto t0 = Clock::now();
    const bool ok = gpu->prescanSeeds(pp, cancel, seeds, &err);
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&](uint64_t v) {
        hash ^= v;
        hash *= 1099511628211ULL;
    };
    for (const auto& sd : seeds) {
        mix(static_cast<uint32_t>(sd.cx));
        mix(static_cast<uint32_t>(sd.cz));
        mix(static_cast<uint32_t>(sd.count));
    }
    std::printf("[PRESCAN] %s half=%d area=%lld ok=%d seeds=%zu hash=%016llx %.1f ms\n", "Java",
                static_cast<int>(half), static_cast<long long>(2LL * half + 1) * (2LL * half + 1),
                ok ? 1 : 0, seeds.size(), static_cast<unsigned long long>(hash), ms);
    if (!ok) std::printf("[PRESCAN] err=%s\n", err.c_str());
}

int main(int argc, char** argv)
{
    bool prescanHash = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--prescan-hash") == 0) prescanHash = true;
    }
    std::printf("=== SlimeFinder H1 phase-streaming probe (v3.16.x prototype, isolated) ===\n");
    if (prescanHash) {
        // 生产 prescanSeeds seed hash 门禁：env 由调用方决定（旧路径/相位路径）。
        std::string aerr;
        auto adapter = slimegpu::createGpuScanAdapter(&aerr);
        if (!adapter) {
            std::printf("[SKIP] GPU 不可用: %s\n", aerr.c_str());
            return 0;
        }
        std::printf("[PHASE] SLIME_RING_H1_PHASE=%s, SLIME_H1_PHASE_MIN_EFF=%s\n",
                    envIsOne("SLIME_RING_H1_PHASE") ? "1" : "0",
                    std::getenv("SLIME_H1_PHASE_MIN_EFF") ? std::getenv("SLIME_H1_PHASE_MIN_EFF")
                                                          : "(default 0.5)");
        const char* h = std::getenv("SLIME_PRESCAN_HALF");
        const int64_t half = h ? std::strtoll(h, nullptr, 10) : 131072;
        benchPrescanHash(adapter.get(), half);
        return 0;
    }
    if (!envIsOne("SLIME_RING_H1_PHASE")) {
        std::printf("[PHASE] disabled: 设置 SLIME_RING_H1_PHASE=1 后运行本探针（默认行为不变）\n");
        return 0;
    }
    GpuSession gpu;
    std::string err;
    if (!gpu.init(&err)) {
        std::printf("[SKIP] GPU 不可用: %s\n", err.c_str());
        return 0;
    }
    const auto& dev = gpu.device();
    std::printf("GPU: %s | 平台: %s | OpenCL: %s | CU: %llu | 本地内存: %llu KB | 模块: %s\n",
                dev.name.c_str(), dev.platformName.c_str(), dev.deviceVersion.c_str(),
                static_cast<unsigned long long>(dev.maxComputeUnits),
                static_cast<unsigned long long>(dev.localMemBytes / 1024), gpu.modulePath().c_str());

    const int64_t seed = 42;
    // seed=42 的已知 rare-rejection 命中（见 gpu_phase_words_prototype.md §5/§7）。
    const int rareX = 45652, rareZ = 33255;
    if (!SlimeEngine::isSlimeChunkJava(seed, rareX, rareZ)) {
        std::printf("[SKIP] 已知 rare 命中坐标与 CPU 参考不符（%d,%d）\n", rareX, rareZ);
        return 2;
    }
    const uint32_t rareParity = firstDrawParity(seed, rareX, rareZ);
    // 把 rare 坐标放进平面 p=(1,0)（k=1,b=0）的 tile：基 tile 原点 = (x-P-dx, z-dz)。
    const int rareDx = 37, rareDz = 41;
    const int32_t rareBaseX = rareX - kPhaseStride - rareDx;
    const int32_t rareBaseZ = rareZ - rareDz;
    // 普通 group（无已知 rare）：靠近原点，便于与旧路径/CPU 对拍。
    const int32_t plainBaseX = 0;
    const int32_t plainBaseZ = 0;

    // ---------------- 1) bitmap 门禁 ----------------
    std::printf("\n--- 1) 30 平面 bitmap 逐位对拍（CPU + 旧 scan_java_words） ---\n");
    struct BitmapCase {
        const char* name;
        int32_t baseX;
        int32_t baseZ;
        std::vector<uint32_t> raw;
        std::vector<std::vector<uint8_t>> cpu;   // 30 个平面的 CPU bitmap
    };
    BitmapCase plainCase, rareCase;
    {
        plainCase.name = "plain";
        plainCase.baseX = plainBaseX;
        plainCase.baseZ = plainBaseZ;
        rareCase.name = "rare";
        rareCase.baseX = rareBaseX;
        rareCase.baseZ = rareBaseZ;
        for (BitmapCase* c : { &plainCase, &rareCase }) {
            auto p = makeParams(seed, c->baseX, c->baseZ, 1, 1, 15, 225, 1024);
            std::vector<GpuSession::WindowCountHit> hits;
            uint32_t total = 0;
            std::string e2;
            if (!gpu.h1PhaseGroups(p, hits, &total, &e2, &c->raw)) {
                std::printf("[FAIL] h1PhaseGroups(%s) 失败: %s\n", c->name, e2.c_str());
                ++gFail;
                continue;
            }
            size_t cpuMism = 0, oldMism = 0, planes = 0;
            int firstDx = -1, firstDz = -1;
            c->cpu.resize(30);
            for (int k = 0; k < 2; ++k) {
                for (int b = 0; b < 15; ++b) {
                    const int plane = k * 15 + b;
                    const int32_t tx = c->baseX + k * kPhaseStride;
                    const int32_t tz = c->baseZ + b * kPhaseStride;
                    cpuTileBitmap(seed, tx, tz, c->cpu[plane]);
                    cpuMism += bitmapMismatch(c->raw, 0, plane, 15, c->cpu[plane], &firstDx, &firstDz);
                    const size_t om = oldFillMismatch(gpu, seed, tx, tz, c->raw, 0, plane, 15, &e2);
                    if (om == static_cast<size_t>(-1)) {
                        std::printf("[FAIL] 旧内核 scanJavaWords 失败: %s\n", e2.c_str());
                        oldMism = static_cast<size_t>(-1);
                    } else {
                        oldMism += om;
                    }
                    ++planes;
                }
            }
            char detail[512];
            std::snprintf(detail, sizeof(detail),
                          "case=%s planes=%zu chunks=%zu cpu_mism=%zu old_mism=%zu first_diff=(%d,%d)",
                          c->name, planes, planes * static_cast<size_t>(kBmw) * kBmh, cpuMism, oldMism,
                          firstDx, firstDz);
            check(cpuMism == 0 && oldMism == 0, "bitmap 30 平面对拍", detail);
        }
    }

    // ---------------- 2) rare 门禁 ----------------
    std::printf("\n--- 2) rare-rejection 修正门禁 ---\n");
    {
        // 平面 p=(1,0)：k=1, b=0；若 (k^b)&1 != parity 则为奇侧（常规恒 0），修正仍必须置位。
        const int plane = 15;   // k=1,b=0 => p = 1*15+0
        const size_t bitIndex = static_cast<size_t>(rareDz) * kBmWords + (static_cast<size_t>(rareDx) >> 5);
        const size_t planeBase = (static_cast<size_t>(plane)) * kPlaneWords;
        const uint32_t correctedWord = rareCase.raw.empty() ? 0u : rareCase.raw[planeBase + bitIndex];
        const bool correctedBit = ((correctedWord >> (rareDx & 31)) & 1u) != 0u;
        // 重新以 NO_RARE 跑同一 group。
        setEnv("SLIME_H1_PHASE_NO_RARE", "1");
        std::vector<uint32_t> noRareRaw;
        {
            auto p = makeParams(seed, rareCase.baseX, rareCase.baseZ, 1, 1, 15, 225, 1024);
            std::vector<GpuSession::WindowCountHit> hits;
            uint32_t total = 0;
            std::string e3;
            const bool ok = gpu.h1PhaseGroups(p, hits, &total, &e3, &noRareRaw);
            if (!ok) std::printf("[FAIL] NO_RARE 重跑失败: %s\n", e3.c_str());
        }
        setEnv("SLIME_H1_PHASE_NO_RARE", nullptr);
        const uint32_t noRareWord = noRareRaw.empty() ? 0u : noRareRaw[planeBase + bitIndex];
        const bool noRareBit = ((noRareWord >> (rareDx & 31)) & 1u) != 0u;
        // CPU 真值：该坐标最终命中。
        const bool cpuHit = SlimeEngine::isSlimeChunkJava(seed, rareX, rareZ);
        char detail[512];
        std::snprintf(detail, sizeof(detail),
                      "rare=(%d,%d) plane=%d parity00=%u evenSide=%d cpu_hit=%d corrected_bit=%d "
                      "no_rare_bit=%d",
                      rareX, rareZ, plane, rareParity,
                      static_cast<int>((((1 ^ 0) & 1) == static_cast<int>(rareParity))), cpuHit ? 1 : 0,
                      correctedBit ? 1 : 0, noRareBit ? 1 : 0);
        check(cpuHit && correctedBit && !noRareBit, "rare 修正必要且映射正确", detail);
    }

    // ---------------- 3) 命中多重集门禁 ----------------
    std::printf("\n--- 3) 阶段 A/B 命中多重集（vs CPU 15x15 参考） ---\n");
    {
        const int thrs[] = { 41, 38 };
        for (int thr : thrs) {
            auto p = makeParams(seed, plainCase.baseX, plainCase.baseZ, 1, 1, 15, thr, 2000000);
            std::vector<GpuSession::WindowCountHit> hits;
            uint32_t total = 0;
            std::string e4;
            const bool ok = gpu.h1PhaseGroups(p, hits, &total, &e4);
            std::vector<RefHit> ref;
            if (plainCase.cpu.size() == 30) {
                for (int k = 0; k < 2; ++k) {
                    for (int b = 0; b < 15; ++b) {
                        const int plane = k * 15 + b;
                        const int32_t tx = plainCase.baseX + k * kPhaseStride;
                        const int32_t tz = plainCase.baseZ + b * kPhaseStride;
                        cpuHitsForTile(plainCase.cpu[plane], tx, tz, thr, ref);
                    }
                }
            }
            const auto kk = keysFromKernel(hits);
            const auto kr = keysFromRef(ref);
            const bool same = ok && kk == kr && total == kr.size();
            char detail[512];
            std::snprintf(detail, sizeof(detail),
                          "thr=%d kernel_hits=%zu total=%u cpu_hits=%zu multiset_ok=%d%s", thr, kk.size(),
                          total, kr.size(), same ? 1 : 0, ok ? "" : " (kernel 调用失败)");
            check(same, "命中多重集一致", detail);
        }
    }

    // ---------------- 4) nBand=1 变体 bitmap 门禁 ----------------
    std::printf("\n--- 4) nBand=1 变体（2 平面）bitmap 对拍 ---\n");
    {
        auto p = makeParams(seed, plainBaseX, plainBaseZ, 1, 1, 1, 225, 1024);
        std::vector<GpuSession::WindowCountHit> hits;
        std::vector<uint32_t> raw;
        uint32_t total = 0;
        std::string e5;
        if (!gpu.h1PhaseGroups(p, hits, &total, &e5, &raw)) {
            std::printf("[FAIL] nBand=1 h1PhaseGroups 失败: %s\n", e5.c_str());
            ++gFail;
        } else {
            size_t mism = 0;
            for (int k = 0; k < 2; ++k) {
                std::vector<uint8_t> cpu;
                cpuTileBitmap(seed, plainBaseX + k * kPhaseStride, plainBaseZ, cpu);
                mism += bitmapMismatch(raw, 0, k, 1, cpu, nullptr, nullptr);
            }
            char detail[256];
            std::snprintf(detail, sizeof(detail), "planes=2 chunks=%d cpu_mism=%zu",
                          2 * kBmw * kBmh, mism);
            check(mism == 0, "nBand=1 bitmap 对拍", detail);
        }
    }

    // ---------------- 5) 多 seed bitmap 哈希门禁（缩小版；替代 4000 全图门禁） ----------------
    // 说明：完整门禁（4000 seed × 全图 SHA256）依赖生产分带派发接入，本原型做不到；
    //   这里用 64 个确定性 seed × nBand=1 group 的 bitmap FNV-1a 哈希与 CPU 对比，
    //   作为“多 seed 一致性”的缩小证据（明确标注，不冒充完整门禁）。
    std::printf("\n--- 5) 多 seed bitmap 哈希门禁（缩小版：512 seeds × nBand=1） ---\n");
    {
        auto fnv = [](const std::vector<uint32_t>& v) {
            uint64_t h = 1469598103934665603ULL;
            for (uint32_t w : v) {
                h ^= w;
                h *= 1099511628211ULL;
            }
            return h;
        };
        std::mt19937_64 rng(0x5EED5EED1234ULL);
        const int seedCount = 512;
        size_t mismSeeds = 0;
        uint64_t hashKernelAll = 1469598103934665603ULL;
        uint64_t hashCpuAll = 1469598103934665603ULL;
        std::string e6;
        for (int si = 0; si < seedCount; ++si) {
            const int64_t s = static_cast<int64_t>(rng());
            const int32_t bx = static_cast<int32_t>(rng() % 4000001ULL) - 2000000;
            const int32_t bz = static_cast<int32_t>(rng() % 4000001ULL) - 2000000;
            auto p = makeParams(s, bx, bz, 1, 1, 1, 225, 1024);
            std::vector<GpuSession::WindowCountHit> hits;
            std::vector<uint32_t> raw;
            uint32_t total = 0;
            if (!gpu.h1PhaseGroups(p, hits, &total, &e6, &raw)) {
                std::printf("[FAIL] 多 seed 调用失败(seed=%lld): %s\n", static_cast<long long>(s),
                            e6.c_str());
                ++mismSeeds;
                continue;
            }
            std::vector<uint32_t> cpuWords(raw.size(), 0);
            bool bad = false;
            for (int k = 0; k < 2; ++k) {
                std::vector<uint8_t> cpu;
                cpuTileBitmap(s, bx + k * kPhaseStride, bz, cpu);
                const size_t planeBase = static_cast<size_t>(k) * kPlaneWords;
                for (int z = 0; z < kBmh; ++z) {
                    for (int x = 0; x < kBmw; ++x) {
                        if (cpu[static_cast<size_t>(z) * kBmw + x]) {
                            cpuWords[planeBase + static_cast<size_t>(z) * kBmWords + (x >> 5)] |=
                                1u << (x & 31);
                        }
                    }
                }
                if (bitmapMismatch(raw, 0, k, 1, cpu, nullptr, nullptr) != 0) bad = true;
            }
            const uint64_t hk = fnv(raw);
            const uint64_t hc = fnv(cpuWords);
            if (hk != hc) bad = true;
            if (bad) ++mismSeeds;
            hashKernelAll ^= hk;
            hashKernelAll *= 1099511628211ULL;
            hashCpuAll ^= hc;
            hashCpuAll *= 1099511628211ULL;
        }
        char detail[256];
        std::snprintf(detail, sizeof(detail),
                      "seeds=%d nBand=1 mismatched_seeds=%zu hash_kernel=%016llx hash_cpu=%016llx",
                      seedCount, mismSeeds, static_cast<unsigned long long>(hashKernelAll),
                      static_cast<unsigned long long>(hashCpuAll));
        check(mismSeeds == 0 && hashKernelAll == hashCpuAll, "多 seed bitmap 哈希（缩小版）", detail);
    }

    // ---------------- 6) fallback 门禁 ----------------
    std::printf("\n--- 6) fallback 门禁（不满足条件必须返回 false） ---\n");
    {
        std::vector<GpuSession::WindowCountHit> hits;
        uint32_t total = 0;
        std::string e5;
        // 4.1 显式关闭（AMD 默认自动启用，因此这里用 =0 验证关闭路径）
        setEnv("SLIME_RING_H1_PHASE", "0");
        auto p = makeParams(seed, 0, 0, 1, 1, 15, 41, 1024);
        const bool offOk = !gpu.h1PhaseGroups(p, hits, &total, &e5);
        setEnv("SLIME_RING_H1_PHASE", "1");
        check(offOk, "fallback 未启用", "h1PhaseGroups=false");
        // 4.2 nBand 不支持
        p = makeParams(seed, 0, 0, 1, 1, 8, 41, 1024);
        const bool nBandOk = !gpu.h1PhaseGroups(p, hits, &total, &e5);
        check(nBandOk, "fallback nBand=8", "h1PhaseGroups=false");
        // 4.3 int32 越界
        p = makeParams(seed, 2147483000, 0, 2, 1, 15, 41, 1024);
        const bool ovfOk = !gpu.h1PhaseGroups(p, hits, &total, &e5);
        check(ovfOk, "fallback int32 越界", "h1PhaseGroups=false");
        // 4.4 group 数非法
        p = makeParams(seed, 0, 0, 0, 1, 15, 41, 1024);
        const bool groupOk = !gpu.h1PhaseGroups(p, hits, &total, &e5);
        check(groupOk, "fallback group 数非法", "h1PhaseGroups=false");
    }

    // ---------------- 7) 基准 ----------------
    std::printf("\n--- 7) 基准：相位 fill+stage vs 旧 H1 density_stream_h1 ---\n");
    {
        const int groupsX = 8, groupsZ = 8;   // 64 groups => 1920 tiles
        auto p = makeParams(seed, 0, 0, groupsX, groupsZ, 15, 41, 4000000);
        std::vector<GpuSession::WindowCountHit> hits;
        uint32_t total = 0;
        const double phaseTiles = static_cast<double>(groupsX) * groupsZ * 30.0;
        const double phaseAnchors = phaseTiles * 65536.0;
        const double phaseChunks = phaseTiles * static_cast<double>(kBmw) * kBmh;

        // 7.1 相位 e2e（fill+stage，不含 host rare 预计算；rare 由 host 全图预计算摊销）。
        //     计时模式下 host 会为拆分 fill/stage 各插一次 Finish，故 e2e 基准关闭 timing。
        setEnv("SLIME_H1_PHASE_NO_RARE", "1");
        const double phaseMs = timeCall(
            [&] {
                hits.clear();
                total = 0;
                std::string e6;
                return gpu.h1PhaseGroups(p, hits, &total, &e6);
            },
            5);
        setEnv("SLIME_H1_PHASE_NO_RARE", nullptr);
        if (phaseMs >= 0.0) {
            std::printf("[INFO] phase fill+stage    %8.3f ms  tiles=%.0f anchors=%.0f  hits=%u  "
                        "(%.1f M anchor/s)\n",
                        phaseMs, phaseTiles, phaseAnchors, total, phaseAnchors / phaseMs * 1e-3);
        } else {
            std::printf("[FAIL] phase 基准调用失败\n");
            ++gFail;
        }
        // 7.2 host rare 预计算成本（同规模，开启修正；与 7.1 的差值即摊销前成本）
        const double phaseRareMs = timeCall(
            [&] {
                hits.clear();
                total = 0;
                std::string e6;
                return gpu.h1PhaseGroups(p, hits, &total, &e6);
            },
            5);
        if (phaseRareMs >= 0.0) {
            std::printf("[INFO] phase + host rare  %8.3f ms  （rare 预计算 +%.3f ms，生产需全局预计算摊销）\n",
                        phaseRareMs, std::max(0.0, phaseRareMs - phaseMs));
        } else {
            ++gFail;
        }
        // 7.3 fill/stage 拆分（timing 模式，仅诊断；插 Finish 会略拖慢 e2e，不用于 e2e 计时）
        setEnv("SLIME_H1_PHASE_TIMING", "1");
        setEnv("SLIME_H1_PHASE_NO_RARE", "1");
        {
            std::string e6;
            gpu.h1PhaseGroups(p, hits, &total, &e6);
        }
        setEnv("SLIME_H1_PHASE_NO_RARE", nullptr);
        setEnv("SLIME_H1_PHASE_TIMING", nullptr);

        // 7.4 旧 H1 端到端：region 的锚点数 ≈ 相位的 1920 tiles × 65536。
        const int w = 11200, h = 11200;
        const int axMax = w - 15, azMax = h - 15;
        std::atomic<bool> cancel{ false };
        const double oldMs = timeCall(
            [&] {
                hits.clear();
                total = 0;
                std::string e7;
                return gpu.scanWindowCounts(seed, false, 15, 41, w, h, 0, axMax, 0, azMax, 8000000, 0, 0,
                                            cancel, hits, &e7, &total, false, 0, 0, nullptr);
            },
            5);
        if (oldMs >= 0.0) {
            const double oldTiles = 1.0 * ((w - 15 + 240) / 240) * ((h - 15 + 240) / 240);
            const double oldChunks = oldTiles * 65536.0;
            std::printf("[INFO] old H1 e2e         %8.3f ms  region=%dx%d tiles~%.0f chunks~%.0f  hits=%u  "
                        "(%.1f G chunk/s)\n",
                        oldMs, w, h, oldTiles, oldChunks, total, oldChunks / oldMs * 1e-6);
            std::printf("[INFO] e2e speedup（同锚点规模，不含 host rare 摊销） = %.2fx\n",
                        oldMs / phaseMs);
        } else {
            std::printf("[FAIL] 旧 H1 基准调用失败\n");
            ++gFail;
        }
    }

    // ---------------- 8) 生产分派语义门禁（scanWindowCounts 相位路径 vs 旧 H1） ----------------
    std::printf("\n--- 8) 生产分派：scanWindowCounts 相位路径 vs 旧 H1（语义逐项） ---\n");
    {
        const int g = 15;
        // 8.1 高区域：15P 高 × 1024 宽，覆盖效率恰好 0.5（默认门禁允许相位路径）。
        const int regionW = 1024;
        const int regionH = static_cast<int>(15LL * kPhaseStride + g - 1);   // 15P 高的区块尺寸
        const int axMin = 0, azMin = 0;
        const int axMax = axMin + regionW - g;
        const int azMax = azMin + regionH - g;
        const uint32_t maxHits = 500000;
        std::atomic<bool> cancel{ false };
        std::vector<GpuSession::WindowCountHit> oldHits, phaseHits;
        uint32_t oldTotal = 0, phaseTotal = 0;
        std::string e8;
        auto sortedKeys = [](const std::vector<GpuSession::WindowCountHit>& v) {
            std::vector<std::tuple<int, int, int>> k;
            k.reserve(v.size());
            for (const auto& h : v) k.emplace_back(h.x, h.z, static_cast<int>(h.count));
            std::sort(k.begin(), k.end());
            return k;
        };
        setEnv("SLIME_RING_H1_PHASE", nullptr);
        const bool okOld = gpu.scanWindowCounts(seed, false, g, 41, regionW, regionH, axMin, axMax, azMin,
                                                azMax, maxHits, 0, 0, cancel, oldHits, &e8, &oldTotal,
                                                false, 0, 0);
        setEnv("SLIME_RING_H1_PHASE", "1");
        const bool okPhase = gpu.scanWindowCounts(seed, false, g, 41, regionW, regionH, axMin, axMax,
                                                  azMin, azMax, maxHits, 0, 0, cancel, phaseHits, &e8,
                                                  &phaseTotal, false, 0, 0);
        const auto ko = sortedKeys(oldHits);
        const auto kp = sortedKeys(phaseHits);
        {
            char detail[256];
            std::snprintf(detail, sizeof(detail),
                          "region=%dx%d old_ok=%d phase_ok=%d old_total=%u phase_total=%u hits=%zu "
                          "multiset_ok=%d",
                          regionW, regionH, okOld ? 1 : 0, okPhase ? 1 : 0, oldTotal, phaseTotal, kp.size(),
                          (ko == kp) ? 1 : 0);
            check(okOld && okPhase && oldTotal == phaseTotal && !kp.empty() && ko == kp,
                  "8.1 高区域命中多重集/total", detail);
        }
        // 8.1b hist：相位路径 hist 与 mode0 命中重算的 1024 桶直方图逐桶一致。
        {
            GpuSession::H1PhaseScanResult ph;
            std::string e9;
            const bool ok = gpu.h1PhaseScanCounts(seed, axMin, axMax, azMin, azMax, 41, maxHits, 0, 14, 14, 0,
                                                  cancel, ph, &e9);
            bool histOk = ok && ph.total <= maxHits;
            uint32_t expect[1024] = { 0 };
            if (histOk) {
                for (const auto& h : ph.hits) {
                    const int64_t off2x = 2LL * h.x + (g - 1) - 14;
                    const int64_t off2z = 2LL * h.z + (g - 1) - 14;
                    const int64_t d2 = off2x * off2x + off2z * off2z;
                    int64_t b = d2 >> ph.bucketShift;
                    if (b > 1023) b = 1023;
                    ++expect[b];
                }
                for (int i = 0; i < 1024; ++i) {
                    if (expect[i] != ph.hist[i]) {
                        histOk = false;
                        break;
                    }
                }
            }
            char detail[256];
            std::snprintf(detail, sizeof(detail), "ok=%d total=%u bucketShift=%d total_hits=%zu",
                          ok ? 1 : 0, ph.total, ph.bucketShift, ph.hits.size());
            check(histOk, "8.1b hist 直方图一致", detail);
        }
        // 8.2 mode=1（cutoffD2）：命中 = mode0 命中中 d2<=cutoff 的子集，total 一致。
        {
            const int64_t cutoffD2 = 2000000;
            GpuSession::H1PhaseScanResult all;
            GpuSession::H1PhaseScanResult cut;
            std::string e9;
            const bool okAll = gpu.h1PhaseScanCounts(seed, axMin, axMax, azMin, azMax, 41, maxHits, 0, 14, 14,
                                                     0, cancel, all, &e9);
            const bool okCut = gpu.h1PhaseScanCounts(seed, axMin, axMax, azMin, azMax, 41, maxHits, 1, 14, 14,
                                                     cutoffD2, cancel, cut, &e9);
            std::vector<std::tuple<int, int, int>> want, got;
            if (okAll) {
                for (const auto& h : all.hits) {
                    const int64_t off2x = 2LL * h.x + (g - 1) - 14;
                    const int64_t off2z = 2LL * h.z + (g - 1) - 14;
                    const int64_t d2 = off2x * off2x + off2z * off2z;
                    if (d2 <= cutoffD2) want.emplace_back(h.x, h.z, static_cast<int>(h.count));
                }
                std::sort(want.begin(), want.end());
            }
            if (okCut) {
                for (const auto& h : cut.hits) got.emplace_back(h.x, h.z, static_cast<int>(h.count));
                std::sort(got.begin(), got.end());
            }
            char detail[256];
            std::snprintf(detail, sizeof(detail), "cutoffD2=%lld ok=%d total=%u expect=%zu got=%zu eq=%d",
                          static_cast<long long>(cutoffD2), okCut ? 1 : 0, cut.total, want.size(), got.size(),
                          (want == got) ? 1 : 0);
            check(okAll && okCut && cut.total == static_cast<uint32_t>(want.size()) && want == got,
                  "8.2 mode=1 cutoffD2 子集一致", detail);
        }
        // 8.3 keepTop：相位与旧 H1 各取最近 100 个（非零 startX/startZ 距离口径），
        //     序列（(d2,rank) 口径）逐条一致。
        {
            std::vector<GpuSession::WindowCountHit> oldTop, phaseTop;
            uint32_t oldTot = 0, phaseTot = 0;
            setEnv("SLIME_RING_H1_PHASE", nullptr);
            bool ok1 = gpu.scanWindowCounts(seed, false, g, 41, regionW, regionH, axMin, axMax, azMin, azMax,
                                            maxHits, 500, -500, cancel, oldTop, &e8, &oldTot, false, 0, 100);
            setEnv("SLIME_RING_H1_PHASE", "1");
            bool ok2 = gpu.scanWindowCounts(seed, false, g, 41, regionW, regionH, axMin, axMax, azMin, azMax,
                                            maxHits, 500, -500, cancel, phaseTop, &e8, &phaseTot, false, 0, 100);
            bool same = ok1 && ok2 && oldTop.size() == phaseTop.size() && oldTot == phaseTot;
            if (same) {
                for (size_t i = 0; i < oldTop.size(); ++i) {
                    if (oldTop[i].x != phaseTop[i].x || oldTop[i].z != phaseTop[i].z ||
                        oldTop[i].count != phaseTop[i].count) {
                        same = false;
                        break;
                    }
                }
            }
            char detail[256];
            std::snprintf(detail, sizeof(detail), "keepTop=100 old_n=%zu phase_n=%zu totals=%u/%u seq_eq=%d",
                          oldTop.size(), phaseTop.size(), oldTot, phaseTot, same ? 1 : 0);
            check(same, "8.3 keepTop 最近命中序列一致", detail);
        }
        // 8.4 earlyStop：相位路径不接管 early-stop；env 开关结果逐条一致。
        {
            const int w4 = 2048, h4 = 2048;
            std::vector<GpuSession::WindowCountHit> a, b;
            uint32_t ta = 0, tb = 0;
            setEnv("SLIME_RING_H1_PHASE", nullptr);
            bool ok1 = gpu.scanWindowCounts(seed, false, g, 41, w4, h4, 0, w4 - g, 0, h4 - g, maxHits, 0, 0,
                                            cancel, a, &e8, &ta, true, 10);
            setEnv("SLIME_RING_H1_PHASE", "1");
            bool ok2 = gpu.scanWindowCounts(seed, false, g, 41, w4, h4, 0, w4 - g, 0, h4 - g, maxHits, 0, 0,
                                            cancel, b, &e8, &tb, true, 10);
            bool same = ok1 && ok2 && ta == tb && a.size() == b.size();
            if (same) {
                for (size_t i = 0; i < a.size(); ++i) {
                    if (a[i].x != b[i].x || a[i].z != b[i].z || a[i].count != b[i].count) {
                        same = false;
                        break;
                    }
                }
            }
            char detail[256];
            std::snprintf(detail, sizeof(detail), "earlyStop target=10 n=%zu/%zu total=%u/%u eq=%d", a.size(),
                          b.size(), ta, tb, same ? 1 : 0);
            check(same, "8.4 earlyStop 语义一致", detail);
        }
        // 8.5 窄带/小区域：覆盖效率不足 → 显式返回 false（回退旧 H1），env 开关结果多重集一致。
        {
            const int w5 = 65536, h5 = 4096;
            const int a5x = 0, a5z = 0;
            const int b5x = w5 - g, b5z = h5 - g;
            GpuSession::H1PhaseScanResult ph;
            std::string effErr;
            const bool apiOk = gpu.h1PhaseScanCounts(seed, a5x, b5x, a5z, b5z, 41, maxHits, 0, 14, 14, 0, cancel,
                                                     ph, &effErr);
            const double eff = GpuSession::h1PhaseCoverageEfficiency(a5x, b5x, a5z, b5z);
            std::vector<GpuSession::WindowCountHit> a, b;
            uint32_t ta = 0, tb = 0;
            setEnv("SLIME_RING_H1_PHASE", nullptr);
            bool ok1 = gpu.scanWindowCounts(seed, false, g, 41, w5, h5, a5x, b5x, a5z, b5z, maxHits, 0, 0,
                                            cancel, a, &e8, &ta);
            setEnv("SLIME_RING_H1_PHASE", "1");
            bool ok2 = gpu.scanWindowCounts(seed, false, g, 41, w5, h5, a5x, b5x, a5z, b5z, maxHits, 0, 0,
                                            cancel, b, &e8, &tb);
            char detail[300];
            std::snprintf(detail, sizeof(detail),
                          "w=%d h=%d eff=%.4f api_false=%d fallback_ok=%d total=%u/%u multiset_eq=%d err=%s", w5,
                          h5, eff, apiOk ? 0 : 1, (ok1 && ok2) ? 1 : 0, ta, tb,
                          (sortedKeys(a) == sortedKeys(b)) ? 1 : 0,
                          effErr.find("效率不足") != std::string::npos ? "效率不足" : effErr.c_str());
            check(!apiOk && ok1 && ok2 && ta == tb && sortedKeys(a) == sortedKeys(b), "8.5 窄带回退门禁",
                  detail);
        }
        // 8.6 maxHits 截断语义：maxHits 小于总命中数时，旧 H1 与相位路径都应
        //     回传 maxHits 条、outTruncated=true、err 含 "hit cap exceeded"。
        {
            const uint32_t cap = 1000;
            std::vector<GpuSession::WindowCountHit> a, b;
            uint32_t ta = 0, tb = 0;
            bool truncA = false, truncB = false;
            std::string errA, errB;
            setEnv("SLIME_RING_H1_PHASE", nullptr);
            bool ok1 = gpu.scanWindowCounts(seed, false, g, 41, regionW, regionH, axMin, axMax, azMin, azMax, cap,
                                            0, 0, cancel, a, &errA, &ta, false, 0, 0, &truncA);
            setEnv("SLIME_RING_H1_PHASE", "1");
            bool ok2 = gpu.scanWindowCounts(seed, false, g, 41, regionW, regionH, axMin, axMax, azMin, azMax, cap,
                                            0, 0, cancel, b, &errB, &tb, false, 0, 0, &truncB);
            char detail[320];
            std::snprintf(detail, sizeof(detail),
                          "cap=%u old_ok=%d phase_ok=%d old_n=%zu phase_n=%zu total=%u/%u trunc=%d/%d "
                          "errA=%s errB=%s",
                          cap, ok1 ? 1 : 0, ok2 ? 1 : 0, a.size(), b.size(), ta, tb, truncA ? 1 : 0,
                          truncB ? 1 : 0,
                          errA.find("hit cap exceeded") != std::string::npos ? "cap" : "-",
                          errB.find("hit cap exceeded") != std::string::npos ? "cap" : "-");
            check(ok1 && ok2 && ta == tb && a.size() == cap && b.size() == cap && truncA && truncB &&
                      errB.find("hit cap exceeded") != std::string::npos,
                  "8.6 maxHits/outTruncated 语义一致", detail);
        }
        setEnv("SLIME_RING_H1_PHASE", "1");   // 恢复本探针运行的启用状态
    }

    std::printf("\n=== 结果: %s (通过 %d 项, 失败 %d 项) ===\n", gFail == 0 ? "PASS" : "FAIL", gPass, gFail);
    return gFail == 0 ? 0 : 1;
}
