// phase_words_probe.cpp - v3.16.x 原型：X/Z 相位复用打包字扫描（scan_java_words_phase）
// 的独立对拍 + 基准工具。默认不启用；需显式环境变量：
//
//   SLIME_GPU_PHASE_WORDS=1    启用本探针的相位路径测试（否则直接退出 0，不改变任何行为）
//   SLIME_GPU_PHASE_NO_RARE=1  诊断用：跳过 host rare-hit 修正，证明修正必要性
//
// 验证内容：
//   1. 相位覆盖矩形（base tile + 2 x-phases x N z-bands）逐平面与旧 scan_java_words
//      逐字节对拍（小/中规模，含非 64 对齐起点、负坐标、尾 word）；
//   2. rare-rejection：构造 rare-hit 坐标用例，验证 host 修正前后差异；
//      以及已知 seed=42 (x=188386,z=19454) 的 rare 非命中用例（不得出现假阳性）；
//   3. fallback：不满足几何 / 未启用时返回 false，回退旧内核且与 CPU 判定一致；
//   4. 基准：旧路径（逐平面 scan_java_words）vs 新路径（单次相位内核）填充吞吐。
//
// 构建：ninja -C build slime_phase_words_probe
#include "core/JavaRare.h"
#include "core/SlimeEngine.h"
#include "gpu/GpuSession.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using slime::SlimeEngine;
using slimegpu::GpuSession;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int64_t kPhaseStride = 131072; // 2^17

double nowMs()
{
    return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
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

int wprOf(int tileW)
{
    return (tileW + 63) / 64;
}

size_t planeWordsOf(int tileW, int tileH)
{
    return static_cast<size_t>(wprOf(tileW)) * static_cast<size_t>(tileH);
}

// 旧内核逐平面扫描：与 scanJavaWordsPhase 相同的平面优先 packed ulong 布局。
bool fillOldPerPlane(GpuSession& gpu, int64_t seed, int baseX, int baseZ, int tileW, int tileH,
                     int nBand, std::vector<uint64_t>& out, std::string* err)
{
    const size_t pw = planeWordsOf(tileW, tileH);
    out.assign(pw * static_cast<size_t>(2 * nBand), 0ULL);
    for (int k = 0; k < 2; ++k) {
        for (int b = 0; b < nBand; ++b) {
            const int64_t mx = static_cast<int64_t>(baseX) + static_cast<int64_t>(k) * kPhaseStride;
            const int64_t mz = static_cast<int64_t>(baseZ) + static_cast<int64_t>(b) * kPhaseStride;
            std::vector<uint64_t> plane;
            if (!gpu.scanJavaWords(seed, static_cast<int>(mx), static_cast<int>(mz), tileW, tileH,
                                   plane, err)) {
                return false;
            }
            if (plane.size() != pw) return false;
            std::memcpy(out.data() + (static_cast<size_t>(k) * nBand + b) * pw, plane.data(),
                        pw * sizeof(uint64_t));
        }
    }
    return true;
}

// 对比两个平面数组，返回首个不符的 (plane,row,word,bit)；全部一致返回 false。
bool firstMismatch(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b, int tileW,
                   int tileH, int nBand, int* outPlane, int* outRow, int* outWord, int* outBit)
{
    if (a.size() != b.size()) {
        *outPlane = -1;
        return true;
    }
    const size_t pw = planeWordsOf(tileW, tileH);
    const int wpr = wprOf(tileW);
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i] == b[i]) continue;
        const uint64_t diff = a[i] ^ b[i];
        const size_t plane = i / pw;
        const size_t rem = i % pw;
        const int row = static_cast<int>(rem / static_cast<size_t>(wpr));
        const int word = static_cast<int>(rem % static_cast<size_t>(wpr));
        *outPlane = static_cast<int>(plane);
        *outRow = row;
        *outWord = word;
        *outBit = static_cast<int>(std::countr_zero(diff));
        return true;
    }
    return false;
}

int64_t countBits(const std::vector<uint64_t>& v)
{
    int64_t n = 0;
    for (uint64_t w : v) n += std::popcount(w);
    return n;
}

// 旧内核/回退输出 vs CPU 逐区块判定（仅比较请求矩形内的区块；尾 word 的越界位语义
// 未定义，不参与 CPU 对拍）。
int64_t comparePlanesToCpu(int64_t seed, const std::vector<uint64_t>& words, int baseX, int baseZ,
                           int tileW, int tileH, int nBand)
{
    const int wpr = wprOf(tileW);
    const size_t pw = planeWordsOf(tileW, tileH);
    int64_t mism = 0;
    for (int plane = 0; plane < 2 * nBand; ++plane) {
        const int k = plane / nBand;
        const int b = plane % nBand;
        const int mx = static_cast<int>(static_cast<int64_t>(baseX) + k * kPhaseStride);
        const int mz = static_cast<int>(static_cast<int64_t>(baseZ) + b * kPhaseStride);
        for (int row = 0; row < tileH; ++row) {
            for (int word = 0; word < wpr; ++word) {
                const uint64_t wv = words[static_cast<size_t>(plane) * pw +
                                         static_cast<size_t>(row) * wpr + word];
                for (int bit = 0; bit < 64; ++bit) {
                    if (word * 64 + bit >= tileW) break; // 请求矩形外
                    const int x = mx + word * 64 + bit;
                    const int z = mz + row;
                    const bool want = SlimeEngine::isSlimeChunkJava(seed, x, z);
                    const bool got = ((wv >> bit) & 1ULL) != 0;
                    if (want != got) ++mism;
                }
            }
        }
    }
    return mism;
}

bool getBit(const std::vector<uint64_t>& words, int baseX, int baseZ, int tileW, int tileH,
            int nBand, int k, int b, int x, int z)
{
    const int wpr = wprOf(tileW);
    const size_t pw = planeWordsOf(tileW, tileH);
    const int ix = x - (baseX + k * static_cast<int>(kPhaseStride));
    const int iz = z - (baseZ + b * static_cast<int>(kPhaseStride));
    if (ix < 0 || ix >= wpr * 64 || iz < 0 || iz >= tileH) return false;
    const size_t idx = (static_cast<size_t>(k) * nBand + b) * pw +
                       static_cast<size_t>(iz) * wpr + static_cast<size_t>(ix >> 6);
    return ((words[idx] >> (ix & 63)) & 1ULL) != 0;
}

// ---------------------------------------------------------------- 正确性用例
struct AbCase {
    int64_t seed;
    int baseX, baseZ, tileW, tileH, nBand;
    const char* note;
};

int g_fail = 0;

void reportPass(const char* what)
{
    std::printf("[PASS] %s\n", what);
}

void reportFail(const char* what)
{
    std::printf("[FAIL] %s\n", what);
    ++g_fail;
}

// 逐平面与旧内核逐字节对拍（默认 rare 修正开启）。
void caseByteExact(GpuSession& gpu, const AbCase& c)
{
    std::string err;
    std::vector<uint64_t> fast;
    const double t0 = nowMs();
    if (!gpu.scanJavaWordsPhase(c.seed, c.baseX, c.baseZ, c.tileW, c.tileH, c.nBand, fast, &err)) {
        std::printf("[FAIL] 相位对拍 %s: 内核返回 false (%s)\n", c.note, err.c_str());
        ++g_fail;
        return;
    }
    const double t1 = nowMs();
    std::vector<uint64_t> old;
    if (!fillOldPerPlane(gpu, c.seed, c.baseX, c.baseZ, c.tileW, c.tileH, c.nBand, old, &err)) {
        std::printf("[FAIL] 相位对拍 %s: 旧内核失败 (%s)\n", c.note, err.c_str());
        ++g_fail;
        return;
    }
    const double t2 = nowMs();
    int p = -1, r = -1, w = -1, bit = -1;
    const bool diff = firstMismatch(fast, old, c.tileW, c.tileH, c.nBand, &p, &r, &w, &bit);
    const int64_t cpuMism =
        comparePlanesToCpu(c.seed, fast, c.baseX, c.baseZ, c.tileW, c.tileH, c.nBand);
    if (!diff && cpuMism == 0) {
        std::printf(
            "[PASS] 相位对拍 %-28s words=%zu slime=%" PRId64
            " (phase %.2f ms, old %.2f ms, cpu_mism=0)\n",
            c.note, fast.size(), countBits(fast), t1 - t0, t2 - t1);
    } else {
        std::printf("[FAIL] 相位对拍 %s: 首差 plane=%d row=%d word=%d bit=%d cpu_mism=%" PRId64
                    "\n",
                    c.note, p, r, w, bit, cpuMism);
        ++g_fail;
    }
}

// rare 非命中用例（seed=42, x=188386,z=19454：首抽 bits=2147483640，重抽非命中）。
// 相位一乘测试阈值必须把它判为 0，否则会出现假阳性。
void caseRareNonHit(GpuSession& gpu)
{
    const AbCase c{ 42, 188352, 19452, 64, 4, 4, "rare 非命中 seed42" };
    std::string err;
    std::vector<uint64_t> fast;
    if (!gpu.scanJavaWordsPhase(c.seed, c.baseX, c.baseZ, c.tileW, c.tileH, c.nBand, fast, &err)) {
        std::printf("[FAIL] rare 非命中: 内核返回 false (%s)\n", err.c_str());
        ++g_fail;
        return;
    }
    std::vector<uint64_t> old;
    if (!fillOldPerPlane(gpu, c.seed, c.baseX, c.baseZ, c.tileW, c.tileH, c.nBand, old, &err)) {
        reportFail("rare 非命中: 旧内核失败");
        return;
    }
    const bool cpuHit = SlimeEngine::isSlimeChunkJava(42, 188386, 19454);
    const bool fastBit =
        getBit(fast, c.baseX, c.baseZ, c.tileW, c.tileH, c.nBand, 0, 0, 188386, 19454);
    const bool oldBit =
        getBit(old, c.baseX, c.baseZ, c.tileW, c.tileH, c.nBand, 0, 0, 188386, 19454);
    int p = -1, r = -1, w = -1, bit = -1;
    const bool diff = firstMismatch(fast, old, c.tileW, c.tileH, c.nBand, &p, &r, &w, &bit);
    const int64_t phaseCpuMism =
        comparePlanesToCpu(c.seed, fast, c.baseX, c.baseZ, c.tileW, c.tileH, c.nBand);
    std::printf("[INFO] rare 非命中 (188386,19454): cpu_hit=%d old_bit=%d phase_bit=%d\n",
                cpuHit ? 1 : 0, oldBit ? 1 : 0, fastBit ? 1 : 0);
    if (!cpuHit && !oldBit && !fastBit && !diff && phaseCpuMism == 0) {
        reportPass("rare 非命中（无假阳性，与旧内核/CPU 一致）");
    } else {
        reportFail("rare 非命中（出现假阳性或与旧内核/CPU 不一致）");
    }
}

// rare 命中用例：用 findJavaRareHits 找坐标，构造 base tile 把它放进指定平面。
// 注意：这里暴露了主干旧内核（scan_java_words / H1 fill 共用 java_hit_incr）的一个
// 疑似生产 bug——其 rare 重抽路径把 `a & 0xFFFFFFFFFFFF` 当作重抽后的 48 位状态，
// 但 next48 还缺少 cross<<32 项，导致 rare hit 被旧内核判成 0。本用例因此以
// CPU isSlimeChunkJava 为真值：修正后的相位输出必须 0 差异；旧内核在 rare 坐标上差异=1。
// 验证：修正后与 CPU 一致；SLIME_GPU_PHASE_NO_RARE=1 时 rare hit 位丢失（修正必要性）。
void caseRareHit(GpuSession& gpu)
{
    const auto rareHits = slime::findJavaRareHits(42, -131072, 131071, 0, 50000);
    if (rareHits.empty()) {
        reportFail("rare 命中: findJavaRareHits 无候选");
        return;
    }
    std::printf("[INFO] rare 命中候选数=%zu，首个候选=(%d,%d)\n", rareHits.size(), rareHits[0].x,
                rareHits[0].z);
    // 两个坐标分别映射到平面 (0,0) 与 (1,3)，覆盖不同相位/带的修正映射。
    struct Map {
        const slime::JavaRareHit* hit;
        int k;
        int b;
    } maps[2] = { { &rareHits[0], 0, 0 },
                  { &rareHits[rareHits.size() > 1 ? 1 : 0], 1, 3 } };
    for (const Map& m : maps) {
        const int x = m.hit->x;
        const int z = m.hit->z;
        const int baseX = x - m.k * static_cast<int>(kPhaseStride);
        const int baseZ = z - m.b * static_cast<int>(kPhaseStride);
        const int tileW = 64, tileH = 1, nBand = 4;
        std::string err;
        std::vector<uint64_t> fast;
        setEnv("SLIME_GPU_PHASE_NO_RARE", nullptr);
        if (!gpu.scanJavaWordsPhase(42, baseX, baseZ, tileW, tileH, nBand, fast, &err)) {
            std::printf("[FAIL] rare 命中: 相位内核失败 (%s)\n", err.c_str());
            ++g_fail;
            continue;
        }
        std::vector<uint64_t> old;
        if (!fillOldPerPlane(gpu, 42, baseX, baseZ, tileW, tileH, nBand, old, &err)) {
            reportFail("rare 命中: 旧内核失败");
            continue;
        }
        const bool cpuHit = SlimeEngine::isSlimeChunkJava(42, x, z);
        const bool fastBit = getBit(fast, baseX, baseZ, tileW, tileH, nBand, m.k, m.b, x, z);
        const bool oldBit = getBit(old, baseX, baseZ, tileW, tileH, nBand, m.k, m.b, x, z);
        int p = -1, r = -1, w = -1, bit = -1;
        const bool correctedDiff = firstMismatch(fast, old, tileW, tileH, nBand, &p, &r, &w, &bit);
        const int64_t phaseCpuMism =
            comparePlanesToCpu(42, fast, baseX, baseZ, tileW, tileH, nBand);
        const int64_t oldCpuMism = comparePlanesToCpu(42, old, baseX, baseZ, tileW, tileH, nBand);
        // 再跑一次，关闭 rare 修正，必须在该坐标上出现 1 bit 丢失。
        std::vector<uint64_t> raw;
        setEnv("SLIME_GPU_PHASE_NO_RARE", "1");
        const bool rawOk = gpu.scanJavaWordsPhase(42, baseX, baseZ, tileW, tileH, nBand, raw, &err);
        setEnv("SLIME_GPU_PHASE_NO_RARE", nullptr);
        const bool rawBit =
            rawOk && getBit(raw, baseX, baseZ, tileW, tileH, nBand, m.k, m.b, x, z);
        const int64_t rawCpuMism =
            rawOk ? comparePlanesToCpu(42, raw, baseX, baseZ, tileW, tileH, nBand) : -1;
        std::printf(
            "[INFO] rare 命中 (%d,%d)->plane(%d,%d): cpu_hit=%d old_bit=%d corrected_bit=%d "
            "no_rare_bit=%d diff_vs_old=%d cpu_mism(corrected=%" PRId64 ",old=%" PRId64
            ",no_rare=%" PRId64 ")\n",
            x, z, m.k, m.b, cpuHit ? 1 : 0, oldBit ? 1 : 0, fastBit ? 1 : 0, rawBit ? 1 : 0,
            correctedDiff ? 1 : 0, phaseCpuMism, oldCpuMism, rawCpuMism);
        const bool ok = cpuHit && fastBit && phaseCpuMism == 0 && rawOk && !rawBit &&
                        rawCpuMism >= 1;
        if (oldBit == false && cpuHit) {
            // 主干旧内核的 rare 重抽状态有误（见本文件顶部注释）——不是本原型的失败，
            // 而是对生产路径的重要发现：旧内核在此坐标漏判 rare hit。
            std::printf(
                "[FINDING] 旧 scan_java_words/H1 fill 内核在 rare hit (%d,%d) 上返回 0（CPU=1，"
                "疑似生产 bug：java_hit_incr 的 rare 重抽状态缺少 cross<<32）\n",
                x, z);
        }
        if (ok) {
            reportPass("rare 命中（修正后与 CPU 一致；关闭修正会丢失该位）");
        } else {
            reportFail("rare 命中（修正逻辑或修正必要性验证失败）");
        }
    }
}

// fallback：几何不受支持 / 未启用 → 相位 API 返回 false；回退旧内核结果与 CPU 一致。
void caseFallback(GpuSession& gpu)
{
    std::string err;
    std::vector<uint64_t> out;
    // a) 不满足几何：nBand=5（只支持 4/8/15）
    {
        err.clear();
        const bool ok = gpu.scanJavaWordsPhase(42, 0, 0, 64, 2, 5, out, &err);
        if (ok) {
            reportFail("fallback(nBand=5): 相位 API 不应成功");
        } else {
            std::printf("[INFO] fallback(nBand=5) 返回 false: %s\n", err.c_str());
            const AbCase c{ 42, 0, 0, 64, 2, 5, "fallback nBand=5" };
            std::vector<uint64_t> old;
            std::string e2;
            if (!fillOldPerPlane(gpu, c.seed, c.baseX, c.baseZ, c.tileW, c.tileH, c.nBand, old,
                                 &e2)) {
                reportFail("fallback(nBand=5): 旧内核回退失败");
            } else if (comparePlanesToCpu(c.seed, old, c.baseX, c.baseZ, c.tileW, c.tileH,
                                          c.nBand) == 0) {
                reportPass("fallback(nBand=5)：回退旧内核且与 CPU 逐位一致");
            } else {
                reportFail("fallback(nBand=5): 回退旧内核与 CPU 不一致");
            }
        }
    }
    // b) 未启用（环境变量关闭）
    {
        setEnv("SLIME_GPU_PHASE_WORDS", "0");
        err.clear();
        const bool ok = gpu.scanJavaWordsPhase(7, 128, -64, 64, 2, 4, out, &err);
        setEnv("SLIME_GPU_PHASE_WORDS", "1");
        if (ok) {
            reportFail("fallback(未启用): 相位 API 不应成功");
        } else {
            std::printf("[INFO] fallback(未启用) 返回 false: %s\n", err.c_str());
            const AbCase c{ 7, 128, -64, 64, 2, 4, "fallback disabled" };
            std::vector<uint64_t> old;
            std::string e2;
            if (!fillOldPerPlane(gpu, c.seed, c.baseX, c.baseZ, c.tileW, c.tileH, c.nBand, old,
                                 &e2)) {
                reportFail("fallback(未启用): 旧内核回退失败");
            } else if (comparePlanesToCpu(c.seed, old, c.baseX, c.baseZ, c.tileW, c.tileH,
                                          c.nBand) == 0) {
                reportPass("fallback(未启用)：回退旧内核且与 CPU 逐位一致");
            } else {
                reportFail("fallback(未启用): 回退旧内核与 CPU 不一致");
            }
        }
    }
    // c) int32 越界：baseX 靠近 INT32_MAX，加 2^17 相位后溢出 → 应拒绝
    {
        err.clear();
        const bool ok = gpu.scanJavaWordsPhase(1, 2147483647 - 1000, 0, 64, 2, 4, out, &err);
        if (!ok) {
            std::printf("[INFO] fallback(坐标越界) 返回 false: %s\n", err.c_str());
            reportPass("fallback(坐标越界)：几何检查拒绝");
        } else {
            reportFail("fallback(坐标越界): 相位 API 不应成功");
        }
    }
}

// ---------------------------------------------------------------- 基准
void benchOne(GpuSession& gpu, int64_t seed, int baseX, int baseZ, int tileW, int tileH,
              int nBand, const char* label, int reps, double* outOldMs, double* outNewMs)
{
    // 填充吞吐只比较「判定 + 输出」本身：关闭 host rare 修正（其成本单独在 main 里计时），
    // 否则 rare 坐标扫描会混进「新路径」耗时，A/B 不公平。
    setEnv("SLIME_GPU_PHASE_NO_RARE", "1");
    const size_t pw = planeWordsOf(tileW, tileH);
    const size_t words = pw * static_cast<size_t>(2 * nBand);
    const double chunks = static_cast<double>(tileW) * tileH * 2.0 * nBand;
    std::vector<uint64_t> out;
    std::string err;
    // 预热（含 GPU 缓冲分配）
    if (!gpu.scanJavaWordsPhase(seed, baseX, baseZ, tileW, tileH, nBand, out, &err)) {
        setEnv("SLIME_GPU_PHASE_NO_RARE", nullptr);
        std::printf("[FAIL] bench %s: 相位内核失败 (%s)\n", label, err.c_str());
        ++g_fail;
        *outOldMs = *outNewMs = 0.0;
        return;
    }
    std::vector<uint64_t> old;
    if (!fillOldPerPlane(gpu, seed, baseX, baseZ, tileW, tileH, nBand, old, &err)) {
        setEnv("SLIME_GPU_PHASE_NO_RARE", nullptr);
        std::printf("[FAIL] bench %s: 旧内核失败 (%s)\n", label, err.c_str());
        ++g_fail;
        *outOldMs = *outNewMs = 0.0;
        return;
    }
    double bestNew = 1e9, bestOld = 1e9;
    for (int rep = 0; rep < reps; ++rep) {
        // 交替顺序，降低热/时钟状态偏差
        if ((rep & 1) == 0) {
            double t0 = nowMs();
            gpu.scanJavaWordsPhase(seed, baseX, baseZ, tileW, tileH, nBand, out, &err);
            bestNew = (std::min)(bestNew, nowMs() - t0);
            t0 = nowMs();
            fillOldPerPlane(gpu, seed, baseX, baseZ, tileW, tileH, nBand, old, &err);
            bestOld = (std::min)(bestOld, nowMs() - t0);
        } else {
            double t0 = nowMs();
            fillOldPerPlane(gpu, seed, baseX, baseZ, tileW, tileH, nBand, old, &err);
            bestOld = (std::min)(bestOld, nowMs() - t0);
            t0 = nowMs();
            gpu.scanJavaWordsPhase(seed, baseX, baseZ, tileW, tileH, nBand, out, &err);
            bestNew = (std::min)(bestNew, nowMs() - t0);
        }
    }
    *outOldMs = bestOld;
    *outNewMs = bestNew;
    std::printf(
        "[PHASE-BENCH] %-22s base=(%d,%d) tile=%dx%d bands=%d chunks=%.0f words=%zu "
        "old=%.2f ms (%.1f Mchunk/s) new=%.2f ms (%.1f Mchunk/s) speedup=%.2fx\n",
        label, baseX, baseZ, tileW, tileH, nBand, chunks, words, bestOld,
        chunks / bestOld / 1000.0, bestNew, chunks / bestNew / 1000.0, bestOld / bestNew);
}

} // namespace

int main(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== SlimeFinder phase-words probe (v3.16.x prototype) ===\n");
    if (!envIsOne("SLIME_GPU_PHASE_WORDS")) {
        std::printf("[PHASE] disabled: 设置 SLIME_GPU_PHASE_WORDS=1 后运行本探针（默认行为不变）\n");
        return 0;
    }

    GpuSession gpu;
    std::string err;
    if (!gpu.init(&err)) {
        std::printf("[FAIL] GPU 会话初始化失败: %s\n", err.c_str());
        return 1;
    }
    std::printf("%s\n", gpu.describe().c_str());

    // ---------- 1) 逐字节对拍（小/中规模，rare 修正在线） ----------
    std::printf("\n--- 1) 相位覆盖矩形 vs 旧 scan_java_words 逐字节对拍 ---\n");
    {
        // 预热：首次调用含驱动侧 kernel 首次执行/JIT 开销，不计入对拍耗时。
        std::vector<uint64_t> warm;
        std::string werr;
        if (!gpu.scanJavaWordsPhase(42, 0, 0, 64, 1, 4, warm, &werr)) {
            std::printf("[FAIL] 相位预热失败: %s\n", werr.c_str());
            return 1;
        }
        const AbCase cases[] = {
            { 42, 0, 0, 256, 8, 4, "seed42 原点 256x8 4bands" },
            { 12345, -743, 998, 192, 64, 8, "seed12345 非对齐/尾word 192x64" },
            { -987654321098765LL, 1000000, -2000000, 64, 256, 15, "seed大负 64x256 15bands" },
            { 0, -131072 - 64, 131072 * 3, 128, 4, 15, "seed0 相位边界附近 128x4" },
            { 4815162342LL, 131072 * 7 - 100, -131072 * 5 + 37, 320, 1, 8, "seed正 320x1 尾word" },
            { 777, 131071, -131071, 65, 3, 4, "奇数宽度 65x3 4bands" },
        };
        for (const auto& c : cases) caseByteExact(gpu, c);
        // 确定性随机中规模扫描：旧内核逐字节 + CPU 真值双重对拍。
        std::mt19937_64 rng(20261208ULL);
        for (int i = 0; i < 4; ++i) {
            const int64_t seed = static_cast<int64_t>(rng());
            const int baseX = static_cast<int>(rng() % 2000001ULL) - 1000000;
            const int baseZ = static_cast<int>(rng() % 2000001ULL) - 1000000;
            const int tileW = 64 * (1 + static_cast<int>(rng() % 4)); // 64/128/192/256
            const int tileH = 1 + static_cast<int>(rng() % 12);
            const int nBand = (rng() % 3 == 0) ? 4 : ((rng() % 2 == 0) ? 8 : 15);
            const std::string label = "random#" + std::to_string(i) + " " +
                                      std::to_string(tileW) + "x" + std::to_string(tileH) +
                                      "/" + std::to_string(nBand) + "bands";
            caseByteExact(gpu, AbCase{ seed, baseX, baseZ, tileW, tileH, nBand, label.c_str() });
        }
    }

    // ---------- 2) rare-rejection ----------
    std::printf("\n--- 2) rare-rejection 修正 ---\n");
    caseRareNonHit(gpu);
    caseRareHit(gpu);

    // ---------- 3) fallback ----------
    std::printf("\n--- 3) fallback（不满足几何/未启用 → 旧内核） ---\n");
    caseFallback(gpu);

    // ---------- 4) 填充吞吐基准 ----------
    std::printf("\n--- 4) 填充吞吐基准（旧路径=逐平面 scanJavaWords；新路径=单次相位内核） ---\n");
    {
        struct BenchCase {
            int64_t seed;
            int baseX, baseZ, tileW, tileH, nBand;
            const char* label;
        };
        const BenchCase benches[] = {
            { 42, 0, 0, 1024, 1024, 15, "1024x1024 x30planes" },
            { 123456789LL, -131072, 131072 * 3, 4096, 1024, 15, "4096x1024 x30planes" },
            { 42, 131072 * 2, -131072 * 4, 2048, 2048, 8, "2048x2048 x16planes" },
            { 42, 0, 0, 4096, 4096, 15, "4096x4096 x30planes" },
        };
        for (const auto& b : benches) {
            double oldMs = 0, newMs = 0;
            benchOne(gpu, b.seed, b.baseX, b.baseZ, b.tileW, b.tileH, b.nBand, b.label, 6, &oldMs,
                     &newMs);
        }
        // rare 修正成本（大 tile 的 host 侧 findJavaRareHits 逐平面扫描）单独计时。
        {
            const int tileW = 4096, tileH = 1024, nBand = 15;
            const double t0 = nowMs();
            int64_t rareHits = 0;
            for (int k = 0; k < 2; ++k) {
                for (int b = 0; b < nBand; ++b) {
                    const int mx = static_cast<int>(0 + static_cast<int64_t>(k) * kPhaseStride);
                    const int mz = static_cast<int>(0 + static_cast<int64_t>(b) * kPhaseStride);
                    const auto hits = slime::findJavaRareHits(42, mx, mx + tileW - 1, mz,
                                                              mz + tileH - 1);
                    rareHits += static_cast<int64_t>(hits.size());
                }
            }
            const double ms = nowMs() - t0;
            std::printf(
                "[PHASE-BENCH] rare 修正成本（4096x1024, 30 平面）= %.2f ms, hits=%" PRId64 "\n",
                ms, rareHits);
        }
    }

    std::printf("\n=== 结果: %s (失败 %d 项) ===\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
