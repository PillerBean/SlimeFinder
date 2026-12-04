// FastMatch.cpp - v3.3.0 AVX2 加速内核实现（严格图案匹配）
//
// 本文件是唯一启用 AVX2 指令集的编译单元（CMake 对本文件单独加 /arch:AVX2 或 -mavx2）。
// 所有入口在运行期由调用方先检查 cpuHasAvx2()；不支持的 CPU 永不调用本文件函数，
// 从而保证整体程序仍可在仅 SSE2 的 CPU 上运行（引擎侧标量回退）。
// v3.15.0：方形密度搜索删除后，本文件只保留严格图案匹配内核（strictRowAvx2）。
#include "core/FastMatch.h"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <immintrin.h>
#include <intrin.h>

namespace slime {

bool cpuHasAvx2() noexcept
{
    static const bool ok = []() -> bool {
        int regs[4] = { 0, 0, 0, 0 };
        __cpuid(regs, 0);
        if (regs[0] < 7) return false; // 不支持 CPUID.7
        __cpuid(regs, 1);
        const bool osxsave = (regs[2] & (1 << 27)) != 0;
        const bool avx = (regs[2] & (1 << 28)) != 0;
        if (!osxsave || !avx) return false;
        const unsigned long long xcr0 = _xgetbv(0);
        if ((xcr0 & 0x6) != 0x6) return false; // XMM+YMM 状态未启用
        __cpuidex(regs, 7, 0);
        return (regs[1] & (1 << 5)) != 0; // EBX.AVX2
    }();
    return ok;
}

void strictRowAvx2(const uint64_t* const* rows, const uint64_t* enf, const uint64_t* grn,
                   int rowCount, int wpr, int x0, int axMin, int axMax, uint64_t colMask,
                   unsigned char* outFlags) noexcept
{
    if (axMax < axMin) return;
    if (rowCount <= 0) {
        const int64_t n = static_cast<int64_t>(axMax) - axMin + 1;
        for (int64_t i = 0; i < n; ++i) outFlags[i] = 1;
        return;
    }
    const __m256i maskVec = _mm256_set1_epi64x(static_cast<long long>(colMask));
    const __m256i sixtyThree = _mm256_set1_epi64x(63);
    const __m256i allOnes = _mm256_set1_epi64x(-1);

    int64_t xa = axMin;
    int64_t out = 0;
    for (; xa + 3 <= axMax; xa += 4, out += 4) {
        const int rx = static_cast<int>(xa - x0);
        const int w = rx >> 6;
        const int s = rx & 63;
        const __m256i sh = _mm256_set_epi64x(s + 3, s + 2, s + 1, s);
        const __m256i shLow = _mm256_and_si256(sh, sixtyThree);
        const __m256i needB = _mm256_cmpgt_epi64(sh, sixtyThree);
        const __m256i hiShB = _mm256_sub_epi64(_mm256_set1_epi64x(64), sh);
        const __m256i hiShC = _mm256_sub_epi64(_mm256_set1_epi64x(128), sh);
        __m256i acc = allOnes;
        for (int rr = 0; rr < rowCount; ++rr) {
            const uint64_t* row = rows[rr];
            const uint64_t a = row[w];
            const uint64_t b = (w + 1 < wpr) ? row[w + 1] : 0;
            const uint64_t c = (w + 2 < wpr) ? row[w + 2] : 0;
            const __m256i A = _mm256_set1_epi64x(static_cast<long long>(a));
            const __m256i B = _mm256_set1_epi64x(static_cast<long long>(b));
            const __m256i C = _mm256_set1_epi64x(static_cast<long long>(c));
            const __m256i low = _mm256_blendv_epi8(_mm256_srlv_epi64(A, shLow),
                                                   _mm256_srlv_epi64(B, shLow), needB);
            const __m256i hi = _mm256_blendv_epi8(_mm256_sllv_epi64(B, hiShB),
                                                  _mm256_sllv_epi64(C, hiShC), needB);
            __m256i seg = _mm256_or_si256(low, hi);
            if (colMask != ~0ULL) seg = _mm256_and_si256(seg, maskVec);
            const __m256i e = _mm256_set1_epi64x(static_cast<long long>(enf[rr]));
            const __m256i g = _mm256_set1_epi64x(static_cast<long long>(grn[rr]));
            acc = _mm256_and_si256(acc, _mm256_cmpeq_epi64(_mm256_and_si256(seg, e), g));
        }
        const int m = _mm256_movemask_epi8(acc);
        for (int i = 0; i < 4; ++i) {
            outFlags[out + i] = (((m >> (8 * i)) & 0xFF) == 0xFF) ? 1 : 0;
        }
    }
    // 尾部（不足 4 个窗口）：标量等价实现
    for (; xa <= axMax; ++xa, ++out) {
        unsigned char ok = 1;
        for (int rr = 0; rr < rowCount; ++rr) {
            const uint64_t* row = rows[rr];
            const int rxx = static_cast<int>(xa - x0);
            const int ww = rxx >> 6;
            const int sh = rxx & 63;
            uint64_t seg = row[ww] >> sh;
            if (sh != 0 && ww + 1 < wpr) seg |= row[ww + 1] << (64 - sh);
            if (colMask != ~0ULL) seg &= colMask;
            if ((seg & enf[rr]) != grn[rr]) {
                ok = 0;
                break;
            }
        }
        outFlags[out] = ok;
    }
}
} // namespace slime
